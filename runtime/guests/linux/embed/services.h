#include "core/embed/heap.h"
#include "bytes.h"
#include "guest_strings.h"
#include "widefmt.h"
#include "scalar.h"
#include "thread.h"
#include "locale.h"
#include <stdio.h>

static int sysv_image_addr(rl_ctx *c, uint8_t *mem, uint64_t addr, uint64_t out)
{
    embed_image *im = c->thread->image;
    for (size_t i = 0; i < im->count; ++i) {
        if (addr < ELF_BASE || addr < im->regions[i].lo || addr >= im->regions[i].hi)
            continue;
        if (!embed_access(c, out, 32, 1, 1))
            return 0;
        if (!im->module_name) {
            im->module_name = heap_alloc(im, sizeof elf_names);
            if (!im->module_name) {
                embed_fault(c, RESOURCE);
                return 0;
            }
            memcpy(mem + im->module_name, elf_names, sizeof elf_names);
        }
        rl_st64(mem, out, im->module_name);
        rl_st64(mem, out + 8, ELF_BASE);
        uint64_t name = 0, start = 0;
        for (size_t j = 0; elf_symbols[j].offset; ++j) {
            uint64_t pc = elf_symbols[j].addr, size = elf_symbols[j].size;
            if (pc > start && pc <= addr && (size ? addr - pc < size : addr == pc)) {
                name = im->module_name + elf_symbols[j].offset;
                start = pc;
            }
        }
        rl_st64(mem, out + 16, name);
        rl_st64(mem, out + 24, start);
        return 1;
    }
    return 0;
}

/* External callers enter through a synthetic return address. Name that
 * caller in the same virtual directory without exposing host addresses. */
static void sysv_dladdr(rl_ctx *c, uint8_t *mem)
{
    uint64_t addr = c->r[7], out = c->r[6];
    embed_image *im = c->thread->image;
    c->r[0] = 0;
    if (addr == COOKIE) {
        if (!embed_access(c, out, 32, 1, 1))
            return;
        static const char caller[] = "./relift";
        if (!im->caller_name) {
            im->caller_name = heap_alloc(im, sizeof caller);
            if (!im->caller_name) {
                embed_fault(c, RESOURCE);
                return;
            }
            memcpy(mem + im->caller_name, caller, sizeof caller);
        }
        memset(mem + out, 0, 32);
        rl_st64(mem, out, im->caller_name);
        c->r[0] = 1;
        return;
    }
    c->r[0] = sysv_image_addr(c, mem, addr, out);
}

/* ELF64 dl_phdr_info through dlpi_tls_data. The callback sees the original
 * program headers in guest storage, not those of the host process. */
static void sysv_dl_iterate_phdr(rl_ctx *c, uint8_t *mem)
{
    uint64_t pc = c->r[7], user = c->r[6], info = (c->r[4] - 256) & ~UINT64_C(15);
    if (!embed_access(c, ELF_BASE, 64, 0, 1) || !embed_access(c, info, 64, 1, 8))
        return;
    uint64_t off = rl_ld64(mem, ELF_BASE + 32);
    unsigned count = rl_ld16(mem, ELF_BASE + 56);
    if (off > UINT64_MAX - ELF_BASE || !count || rl_ld16(mem, ELF_BASE + 54) != 56) {
        embed_fault(c, IMPORT);
        return;
    }
    if (!embed_access(c, ELF_BASE + off, 56u * count, 0, 1))
        return;
    c->r[7] = ELF_BASE;
    c->r[6] = info + 32;
    sysv_dladdr(c, mem);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    uint64_t name = rl_ld64(mem, info + 32);
    memset(mem + info, 0, 64);
    rl_st64(mem, info, ELF_BASE);
    rl_st64(mem, info + 8, name);
    rl_st64(mem, info + 16, ELF_BASE + off);
    rl_st16(mem, info + 24, count);
    rl_st64(mem, info + 32, 1);
    if (c->thread->tls_size) {
        rl_st64(mem, info + 48, 1);
        rl_st64(mem, info + 56, c->thread->tp);
    }
    c->r[6] = 64;
    c->r[2] = user;
    sysv_call(c, mem, pc, info);
}

static void sysv_fflush(rl_ctx *c, uint8_t *mem)
{
    uint64_t token = c->r[7];
    if (token && token != 0x801 && token != 0x802) {
        embed_fault(c, IMPORT);
        return;
    }
    int a = token == 0x802 ? 0 : fflush(stdout);
    int b = token == 0x801 ? 0 : fflush(stderr);
    c->r[0] = (uint32_t)(a ? a : b);
}

static void sysv_syscall(rl_ctx *c, uint8_t *mem)
{
    /* x86-64 SYS_clock_gettime; do not forward arbitrary guest system calls. */
    if (c->r[7] != 228 || c->r[6] > 1) {
        embed_fault(c, IMPORT);
        return;
    }
    uint64_t p = c->r[2];
    if (!embed_access(c, p, 16, 1, 1))
        return;
    struct timespec t;
    if (clock_gettime(c->r[6] ? CLOCK_MONOTONIC : CLOCK_REALTIME, &t)) {
        rl_st32(mem, c->thread->tp + TLS_STRIDE - 4, errno);
        c->r[0] = UINT64_MAX;
        return;
    }
    rl_st64(mem, p, t.tv_sec);
    rl_st64(mem, p + 8, t.tv_nsec);
    c->r[0] = 0;
}

static void sysv_calloc(rl_ctx *c, uint8_t *mem)
{
    uint64_t n = c->r[7], size = c->r[6];
    uint64_t p = size && n > SIZE_MAX / size ? 0 : heap_alloc(c->thread->image, n * size);
    if (p)
        memset(mem + p, 0, n * size);
    else
        rl_st32(mem, c->thread->tp + TLS_STRIDE - 4, 12); /* Linux ENOMEM */
    c->r[0] = p;
}

static void sysv_posix_memalign(rl_ctx *c, uint8_t *mem)
{
    uint64_t dst = c->r[7], alignment = c->r[6];
    if (alignment < 8 || (alignment & (alignment - 1))) {
        c->r[0] = 22;
        return;
    }
    if (!embed_access(c, dst, 8, 1, 1))
        return;
    uint64_t p = heap_aligned(c->thread->image, c->r[2], alignment);
    if (p)
        rl_st64(mem, dst, p);
    c->r[0] = p ? 0 : 12;
}

static void sysv_malloc(rl_ctx *c, uint8_t *mem)
{
    c->r[0] = heap_alloc(c->thread->image, c->r[7]);
}

static void sysv_free(rl_ctx *c, uint8_t *mem)
{
    heap_free(c, c->r[7]);
}

static void sysv_realloc(rl_ctx *c, uint8_t *mem)
{
    uint64_t p = c->r[7], n = c->r[6];
    unsigned b;
    if (!p) {
        c->r[0] = heap_alloc(c->thread->image, n);
        return;
    }
    if (!heap_block(c, p, &b))
        return;
    if (!n) {
        heap_free(c, p);
        c->r[0] = 0;
        return;
    }
    uint64_t capacity = (UINT64_C(1) << b) - 16;
    if (n <= capacity) {
        c->r[0] = p;
        return;
    }
    c->r[0] = heap_alloc(c->thread->image, n);
    if (c->r[0]) {
        memcpy(mem + c->r[0], mem + p, capacity);
        heap_free(c, p);
    }
}

/* Finalizers belong to this guest image, never the host's exit list. */
struct sysv_exit {
    uint64_t pc, arg, dso;
    struct sysv_exit *next;
};

static struct sysv_exit sysv_pop(struct sysv_exit **slot)
{
    struct sysv_exit *node = *slot, entry = *node;
    *slot = entry.next;
    free(node);
    return entry;
}

static void sysv_atexit(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    struct sysv_exit *node = malloc(sizeof(*node));
    if (!node) {
        embed_fault(c, RESOURCE);
        return;
    }
    *node = (struct sysv_exit){c->r[7], c->r[6], c->r[2], im->exits};
    im->exits = node;
    c->r[0] = 0;
}

static void sysv_finalize(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    for (;;) {
        struct sysv_exit **slot = &im->exits;
        while (*slot && c->r[7] && (*slot)->dso != c->r[7])
            slot = &(*slot)->next;
        if (!*slot)
            return;
        struct sysv_exit e = sysv_pop(slot);
        if (sysv_call(c, mem, e.pc, e.arg))
            return;
    }
}
