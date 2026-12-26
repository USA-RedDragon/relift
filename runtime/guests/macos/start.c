/**
 * @file start.c
 * @brief Process start, the kernel's half of it: the guest address space, the
 * dyld shared cache mapped at its addresses with its slide info applied (plain
 * pointers rebased, authenticated ones signed with the process's keys; a data
 * mapping gets its maximum protection, because dyld writes the read-only const
 * and TPRO data through the Apple TPRO register, which this layer does not
 * model: the pages stay open to it), the
 * program's segments and those of /usr/lib/dyld, the commpage, the main stack the
 * kernel builds (the program's header, argc, argv, envp and the apple strings),
 * the lifted units, and the run of that dyld from its entry. As on the Mac, the
 * file's dyld finds the newer dyld inside the cache and restarts in it
 * (handleDyldInCache), handing it its state; entering the cache's dyld directly
 * would skip that hand-over.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"

#if !defined(RL_MAC_X64)
#include <relift/arm64/pac.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

mac_state mac;

#if defined(_WIN32)
#define host_environ _environ
#else
extern char **environ;
#define host_environ environ
#endif

#if defined(RL_MAC_X64)
static const rl_guest_desc g_guest = {
    .name = "macos",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};
#else
static const rl_guest_desc g_guest = {
    .name = "macos",
    .page_size = MAC_PAGE,
    .address_bits = MAC_RESERVE_BITS,
    .tick_hz = 24000000,
};
#endif

static int fail(const char *fmt, const char *what)
{
    rl_log(RL_LOG_ERROR, "macos", fmt, what);
    return 1;
}

static uint32_t rd32(const uint8_t *b, size_t o)
{
    uint32_t v;
    memcpy(&v, b + o, 4);
    return v;
}

static uint64_t rd64(const uint8_t *b, size_t o)
{
    uint64_t v;
    memcpy(&v, b + o, 8);
    return v;
}

uint32_t mac_vm_perm(uint32_t prot)
{
    uint32_t p = 0;
    if (prot & 1)
        p |= RL_VM_R;
    if (prot & 2)
        p |= RL_VM_W;
    if (prot & 4)
        p |= RL_VM_X | RL_VM_R;
    return p;
}

bool mac_beyond_window(uint64_t at, uint64_t size)
{
#if defined(RL_MAC_X64)
    if (size && at + size > at && rl_vm_contains(&mac.vm, at, size))
        return false;
    rl_report_unknown(0x5749444500000000ull ^ (at >> RL_SLOT_SHIFT), "macos",
                      "a fixed mapping at 0x%llx (0x%llx bytes) lies outside the 64 GiB slots relift holds (0x%x, 0x%x, 0x%x); "
                      "it is refused, not placed elsewhere (GAPS.md: fixed mappings above the window)",
                      (unsigned long long)at, (unsigned long long)size, MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI);
    return true;
#else
    const uint64_t top = 1ull << MAC_RESERVE_BITS;
    if (at < top && size <= top - at)
        return false;
    rl_report_unknown(0x5749444500000000ull ^ (at >> MAC_RESERVE_BITS), "macos",
                      "a fixed mapping at 0x%llx (0x%llx bytes) lies above relift's 2^%u guest window; it is refused, "
                      "not placed elsewhere (GAPS.md: fixed mappings above the window)",
                      (unsigned long long)at, (unsigned long long)size, MAC_RESERVE_BITS);
    return true;
#endif
}

uint64_t mac_map_anon(uint64_t at, uint64_t size, uint64_t mask, int anywhere, uint32_t prot)
{
    size = (size + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
    if (size == 0)
        return 0;
    if (!anywhere) {
        if (at & (MAC_PAGE - 1) || mac_beyond_window(at, size) || rl_vm_set(&mac.vm, at, size, mac_vm_perm(prot), 1, RL_VM_FRESH) != 0)
            return 0;
        return at;
    }
    uint64_t align = (mask | (MAC_PAGE - 1)) + 1;
    uint64_t a = (mac.heap_next + align - 1) & ~(align - 1);
    if (a + size > MAC_HEAP_HI || rl_vm_set(&mac.vm, a, size, mac_vm_perm(prot), 1, RL_VM_FRESH) != 0)
        return 0;
    mac.heap_next = a + size + MAC_PAGE;
    return a;
}

uint64_t mac_alloc(uint64_t size, uint32_t prot)
{
    size = (size + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
    uint64_t at = mac.heap_next;
    if (size == 0 || at + size > MAC_HEAP_HI)
        return 0;
    if (rl_vm_set(&mac.vm, at, size, mac_vm_perm(prot), 1, RL_VM_FRESH) != 0)
        return 0;
    mac.heap_next = at + size + MAC_PAGE;
    return at;
}

/**
 * @brief AddPAC with PAuth2 on the macOS layout (47 address bits, top-byte ignore for data only), as the lifted PAC
 * templates compute it (cpus/arm64 `_va47d`, sail-arm's AddPAC): key 0 and 1 (IA, IB) put the code in bits 63:56 and
 * 54:47, key 2 and 3 (DA, DB) in bits 54:47 only and keep the top byte; bit 55 keeps the sign. Tested against the
 * templates' golden values (tests/test_macos.c, cpus/arm64/tests/pac_macos.rs).
 */
#if !defined(RL_MAC_X64)
uint64_t mac_pac_sign(uint64_t ptr, uint64_t modifier, unsigned key)
{
    const uint64_t low = (1ull << MAC_VA_BITS) - 1, top8 = 0xffull << 56;
    const uint64_t field = ((1ull << 55) - 1) & ~low;
    int data = key >= 2;
    uint64_t sel = data ? ptr >> 55 & 1 : ptr >> 63;
    uint64_t ext = data ? (ptr & top8) | (sel ? field | (1ull << 55) : 0) | (ptr & low) : (sel ? ptr | ~low : ptr & low);
    uint64_t pac = rl_pac(ext, modifier, rl_pac_keys[2 * key], rl_pac_keys[2 * key + 1]);
    uint64_t mask = data ? field : field | top8;
    return ((ptr ^ pac) & mask) | (sel << 55) | (data ? ptr & top8 : 0) | (ptr & low);
}
#endif

#if defined(RL_MAC_X64)
/**
 * @brief Applies a version 2 slide info (the x86_64 cache's, dyld_cache_slide_info2 of dyld's DyldSharedCache.h) to the
 * mapping [addr, addr + size), with no slide: each page's chain of pointers (delta in the bits of delta_mask, in 4-byte
 * units) gets value_add added to every nonzero value, with the delta bits cleared. A page whose start has
 * DYLD_CACHE_SLIDE_PAGE_ATTR_EXTRA walks the chains its extras list.
 */
static int slide_v2(const uint8_t *hdr, uint64_t info_size, uint64_t addr, uint64_t size)
{
    uint64_t page = rd32(hdr, 4), starts_off = rd32(hdr, 8), starts_n = rd32(hdr, 12), extras_off = rd32(hdr, 16),
             extras_n = rd32(hdr, 20), mask = rd64(hdr, 24), add = rd64(hdr, 32);
    if (starts_off + 2 * starts_n > info_size || extras_off + 2 * extras_n > info_size || !mask)
        return fail("%s", "the cache's version 2 slide info is malformed");
    unsigned shift = (unsigned)__builtin_ctzll(mask) - 2;
    uint64_t n = 0;
    for (uint64_t p = 0; p < starts_n && p * page < size; p++) {
        uint16_t start;
        memcpy(&start, hdr + starts_off + 2 * p, 2);
        if (start == 0x4000) /* DYLD_CACHE_SLIDE_PAGE_ATTR_NO_REBASE */
            continue;
        uint64_t chains[64], nc = 0;
        if (start & 0x8000) { /* DYLD_CACHE_SLIDE_PAGE_ATTR_EXTRA */
            for (uint64_t e = start & 0x3fff; e < extras_n && nc < 64; e++) {
                uint16_t x;
                memcpy(&x, hdr + extras_off + 2 * e, 2);
                chains[nc++] = (uint64_t)(x & 0x3fff) * 4;
                if (x & 0x8000) /* DYLD_CACHE_SLIDE_PAGE_ATTR_END */
                    break;
            }
        } else {
            chains[nc++] = (uint64_t)start * 4;
        }
        for (uint64_t k = 0; k < nc; k++) {
            uint64_t off = chains[k];
            for (;;) {
                if (off + 8 > page)
                    return fail("%s", "a slide chain leaves its page");
                uint64_t at = addr + p * page + off, w;
                memcpy(&w, mac_host(at), 8);
                uint64_t delta = (w & mask) >> shift, v = w & ~mask;
                if (v)
                    v += add;
                memcpy(mac_host(at), &v, 8);
                n++;
                if (!delta)
                    break;
                off += delta;
            }
        }
    }
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "slid %llu pointers in 0x%llx..0x%llx", (unsigned long long)n, (unsigned long long)addr,
               (unsigned long long)(addr + size));
    return 0;
}
#endif

/** @brief Applies the slide info at file offset info of fd (version 5 on arm64e, 2 on x86_64) to [addr, addr + size). */
static int apply_slide(int fd, uint64_t info, uint64_t info_size, uint64_t addr, uint64_t size)
{
    uint8_t *hdr = malloc(info_size);
    if (!hdr || mh_pread(fd, hdr, info_size, info) != (int64_t)info_size)
        return free(hdr), fail("%s", "cannot read the cache's slide info");
#if defined(RL_MAC_X64)
    if (rd32(hdr, 0) != 2) {
        free(hdr);
        return fail("%s", "the x86_64 cache's slide info is not version 2");
    }
    int rc = slide_v2(hdr, info_size, addr, size);
    free(hdr);
    return rc;
#else
    if (rd32(hdr, 0) != 5) {
        free(hdr);
        return fail("%s", "the cache's slide info is not version 5");
    }
    uint64_t page = rd32(hdr, 4), count = rd32(hdr, 8), add = rd64(hdr, 16);
    uint64_t n = 0;
    for (uint64_t p = 0; p < count && p * page < size; p++) {
        uint16_t start;
        memcpy(&start, hdr + 24 + 2 * p, 2);
        if (start == 0xffff)
            continue;
        uint64_t off = start;
        for (;;) {
            uint64_t at = addr + p * page + off;
            uint64_t w;
            memcpy(&w, mac_host(at), 8);
            uint64_t target = add + (w & ((1ull << 34) - 1));
            uint64_t v;
            if (w >> 63) {
                uint64_t div = (w >> 34) & 0xffff;
                uint64_t mod = ((w >> 50) & 1) ? ((at & 0x0000ffffffffffffull) | (div << 48)) : div;
                v = mac_pac_sign(target, mod, ((w >> 51) & 1) ? 2 : 0);
            } else {
                v = target | (((w >> 34) & 0xff) << 56);
            }
            memcpy(mac_host(at), &v, 8);
            n++;
            uint64_t next = (w >> 52) & 0x7ff;
            if (!next)
                break;
            off += next * 8;
            if (off + 8 > page) {
                free(hdr);
                return fail("%s", "a slide chain leaves its page");
            }
        }
    }
    free(hdr);
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "slid %llu pointers in 0x%llx..0x%llx", (unsigned long long)n, (unsigned long long)addr,
               (unsigned long long)(addr + size));
    return 0;
#endif
}

/** @brief Maps every mapping of one cache file and applies its slide info. */
static int map_cache_file(const char *path)
{
    int64_t h = mh_open(MH_CWD, path, 0, 0);
    if (h < 0)
        return fail("cannot open %s", path);
    int fd = (int)h;
    uint8_t hb[0x200];
    if (mh_pread(fd, hb, sizeof hb, 0) != (int64_t)sizeof hb) {
        mh_close(fd);
        return fail("cannot read %s", path);
    }
    uint32_t off = rd32(hb, 0x138), count = rd32(hb, 0x13C);
    uint8_t *m = malloc((size_t)count * 56);
    if (!m || mh_pread(fd, m, (size_t)count * 56, off) != (int64_t)(count * 56)) {
        free(m);
        mh_close(fd);
        return fail("cannot read the mappings of %s", path);
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = m + i * 56;
        uint64_t addr = rd64(e, 0), size = rd64(e, 8), foff = rd64(e, 16), sinfo = rd64(e, 24), ssize = rd64(e, 32);
        uint32_t prot = rd32(e, 52), maxprot = rd32(e, 48);
        if (!(prot & 4) && (maxprot & 2))
            prot = maxprot;
        if (rl_vm_map_file(&mac.vm, addr, size, fd, foff) != 0) {
            free(m);
            mh_close(fd);
            return fail("cannot map a mapping of %s", path);
        }
        if (ssize) {
            rl_vm_set(&mac.vm, addr, size, RL_VM_RW, 1, RL_VM_KEEP);
            if (apply_slide(fd, sinfo, ssize, addr, size) != 0) {
                free(m);
                mh_close(fd);
                return 1;
            }
        }
        rl_vm_set(&mac.vm, addr, size, mac_vm_perm(prot), 1, RL_VM_KEEP);
    }
    free(m);
    mh_close(fd);
    return 0;
}

/**
 * @brief The dynamic data region's header as the Mac's kernel holds it for the system cache (DynamicRegion v3 of
 * dyld's DyldSharedCache.h): magic, the cache file's fsid and inode, the cryptex and cache path offsets (0 and 80),
 * padding, the system-wide and the processor function-variant flags. Read on Mac14,3, macOS 26.4.1 with
 * runtime/tools/macos/dynregion.c; the cache path follows at offset 80.
 */
#if defined(RL_MAC_X64)
/* The same for the x86_64 cache, as an x86_64 process reads it (dynregion.c built for x86_64, same Mac). */
static const uint8_t g_dyld_data[80] = {
    'd', 'y', 'l', 'd', '_', 'd', 'a', 't', 'a', ' ', ' ', ' ', ' ', 'v', '3', 0,
    0x12, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xa6, 0x41, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
#else
static const uint8_t g_dyld_data[80] = {
    'd', 'y', 'l', 'd', '_', 'd', 'a', 't', 'a', ' ', ' ', ' ', ' ', 'v', '3', 0,
    0x12, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x88, 0x41, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xff, 0xdf, 0xff, 0xa7, 0x3f, 0x00, 0xc0, 0x07, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
#endif

/**
 * @brief Maps the cache: the main file, then each subcache named in its header, then the cache's dynamic data region
 * after it (the header's dynamicDataOffset and dynamicDataMaxSize), filled as the Mac's kernel fills it (g_dyld_data).
 */
static int map_cache(const rl_macos_program *p)
{
    int64_t hd = mh_open(MH_CWD, p->cache_path, 0, 0);
    if (hd < 0)
        return fail("cannot open the shared cache %s", p->cache_path);
    int fd = (int)hd;
    uint8_t h[0x200];
    int64_t got = mh_pread(fd, h, sizeof h, 0);
    if (got != (int64_t)sizeof h || memcmp(h, "dyld_v1", 7) != 0) {
        mh_close(fd);
        return fail("%s is not a dyld shared cache", p->cache_path);
    }
    if (memcmp(h + 0x58, p->cache_uuid, 16) != 0) {
        mh_close(fd);
        return fail("%s is another shared cache than the one the program was built with; build it again", p->cache_path);
    }
    mac.cache_base = rd64(h, 0xE0);
    mac.cache_size = rd64(h, 0xE8);
    uint32_t soff = rd32(h, 0x188), scount = rd32(h, 0x18C);
    uint8_t *subs = malloc((size_t)scount * 56 + 1);
    if (!subs || mh_pread(fd, subs, (size_t)scount * 56, soff) != (int64_t)(scount * 56)) {
        free(subs);
        mh_close(fd);
        return fail("cannot read the subcache list of %s", p->cache_path);
    }
    mh_close(fd);
    if (map_cache_file(p->cache_path) != 0) {
        free(subs);
        return 1;
    }
    for (uint32_t i = 0; i < scount; i++) {
        char path[1024], suffix[33];
        memcpy(suffix, subs + i * 56 + 24, 32);
        suffix[32] = 0;
        snprintf(path, sizeof path, "%s%s", p->cache_path, suffix);
        if (map_cache_file(path) != 0) {
            free(subs);
            return 1;
        }
    }
    free(subs);
    uint64_t dyn = rd64(h, 0x1F0), dyn_size = rd64(h, 0x1F8);
    if (dyn && dyn_size) {
        uint64_t at = mac.cache_base + dyn, size = (dyn_size + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
        if (rl_vm_set(&mac.vm, at, size, RL_VM_RW, 1, RL_VM_FRESH) != 0)
            return fail("%s", "cannot map the cache's dynamic data region");
        rl_vm_kernel_write(&mac.vm, at, g_dyld_data, sizeof g_dyld_data);
        rl_vm_kernel_write(&mac.vm, at + sizeof g_dyld_data, MAC_CACHE_GUEST_PATH, sizeof MAC_CACHE_GUEST_PATH);
        rl_vm_set(&mac.vm, at, size, RL_VM_R, 1, RL_VM_KEEP);
    }
    return 0;
}

/** @brief Maps the segments of a Mach-O file held in memory, as the kernel's loader does. */
static int map_file(const uint8_t *file, uint64_t file_size, const rl_macos_segment *segs, uint32_t n, const char *what)
{
    for (uint32_t i = 0; i < n; i++) {
        const rl_macos_segment *s = &segs[i];
        uint64_t size = (s->mem_size + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
        if (s->file_offset + s->file_size > file_size)
            return fail("a segment's bytes lie outside %s", what);
        if (rl_vm_set(&mac.vm, s->addr, size, RL_VM_RW, 1, RL_VM_FRESH) != 0)
            return fail("cannot map %s", what);
        rl_vm_kernel_write(&mac.vm, s->addr, file + s->file_offset, s->file_size);
        rl_vm_set(&mac.vm, s->addr, size, mac_vm_perm(s->prot), 1, RL_VM_KEEP);
    }
    return 0;
}

static int map_program(const rl_macos_program *p)
{
    if (map_file(p->file, p->file_size, p->segments, p->segment_count, "the program") != 0)
        return 1;
    return map_file(p->dyld, p->dyld_size, p->dyld_segments, p->dyld_segment_count, "dyld");
}

static uint64_t push_bytes(uint64_t *sp, const void *b, uint64_t n)
{
    *sp -= n;
    rl_vm_kernel_write(&mac.vm, *sp, b, n);
    return *sp;
}

static uint64_t push_str(uint64_t *sp, const char *s) { return push_bytes(sp, s, strlen(s) + 1); }

static uint64_t rand64(void)
{
    uint64_t v = 0;
    if (!rl_host_random(&v, sizeof v))
        v = 0x5a5a5a5a5a5a5a5aull;
    return v;
}

/** @brief The stack the kernel leaves for dyld: sp at the program's header address, then argc, argv, envp and apple. */
static int build_stack(rl_ctx *c, const rl_macos_program *p, int argc, char **argv)
{
    uint64_t lo = MAC_STACK_TOP - MAC_STACK_SIZE;
    if (rl_vm_set(&mac.vm, lo, MAC_STACK_SIZE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return fail("%s", "cannot map the stack");
    uint64_t sp = MAC_STACK_TOP;
    char apple[8][160];
    int an = 0;
    snprintf(apple[an++], sizeof apple[0], "executable_path=%s", p->exec_path);
    snprintf(apple[an++], sizeof apple[0], "stack_guard=0x%llx", (unsigned long long)(rand64() & ~0xffull));
    snprintf(apple[an++], sizeof apple[0], "malloc_entropy=0x%llx,0x%llx", (unsigned long long)rand64(), (unsigned long long)rand64());
    snprintf(apple[an++], sizeof apple[0], "ptr_munge=0x%llx", (unsigned long long)rand64());
    snprintf(apple[an++], sizeof apple[0], "main_stack=0x%llx,0x%llx,0x%llx,0x%llx", (unsigned long long)MAC_STACK_TOP,
             (unsigned long long)MAC_STACK_SIZE, (unsigned long long)lo, (unsigned long long)0);
    snprintf(apple[an++], sizeof apple[0], "arm64e_abi=os");
    snprintf(apple[an++], sizeof apple[0], "th_port=0x%x", 0x103u);
    snprintf(apple[an++], sizeof apple[0], "security_config=0x0");
    uint64_t apple_at[8];
    for (int i = an - 1; i >= 0; i--)
        apple_at[i] = push_str(&sp, apple[i]);
    int envn = 0;
    while (host_environ && host_environ[envn])
        envn++;
    uint64_t *envp = calloc((size_t)envn + 1, 8), *argp = calloc((size_t)argc + 1, 8);
    if (!envp || !argp) {
        free(envp);
        free(argp);
        return fail("%s", "out of memory");
    }
    for (int i = envn - 1; i >= 0; i--)
        envp[i] = push_str(&sp, host_environ[i]);
    for (int i = argc - 1; i >= 0; i--)
        argp[i] = push_str(&sp, argv[i]);
    sp &= ~15ull;
    uint64_t words = 2 + (uint64_t)argc + 1 + (uint64_t)envn + 1 + (uint64_t)an + 1;
    sp -= words * 8;
    sp &= ~15ull;
    uint64_t at = sp, zero = 0, n = (uint64_t)argc;
    rl_vm_kernel_write(&mac.vm, at, &p->header, 8);
    rl_vm_kernel_write(&mac.vm, at + 8, &n, 8);
    at += 16;
    rl_vm_kernel_write(&mac.vm, at, argp, (uint64_t)argc * 8);
    at += (uint64_t)argc * 8;
    rl_vm_kernel_write(&mac.vm, at, &zero, 8);
    at += 8;
    rl_vm_kernel_write(&mac.vm, at, envp, (uint64_t)envn * 8);
    at += (uint64_t)envn * 8;
    rl_vm_kernel_write(&mac.vm, at, &zero, 8);
    at += 8;
    rl_vm_kernel_write(&mac.vm, at, apple_at, (uint64_t)an * 8);
    at += (uint64_t)an * 8;
    rl_vm_kernel_write(&mac.vm, at, &zero, 8);
    free(envp);
    free(argp);
#if defined(RL_MAC_X64)
    c->r[RL_X64_RSP] = sp;
#else
    c->sp = sp;
    c->stack_lo = lo;
    c->stack_hi = MAC_STACK_TOP - 1;
#endif
    return 0;
}

/** @brief The main thread's first run, from dyld's entry. */
static int run_main(rl_ctx *c, uint64_t pc) { return rl_call_guest(c, mac.vm.base, pc); }

static int finish(rl_ctx *c, int rc)
{
    if (rc != RL_PENDING)
        return 0;
    switch (rl_common(c)->pend.kind) {
    case RL_PEND_EXIT_PROCESS:
        return (int)rl_common(c)->pend.code;
    case RL_PEND_EXIT_THREAD:
        return mac_thread_main_wait();
    case RL_PEND_UNWIND:
        return (int)rl_stop_code(c, "macos", "guest unwind to pc 0x%llx left the thread entry: no host frame holds the pad "
                                 "and the build has no pad entry there (emit.cold off)",
                                 (unsigned long long)rl_common(c)->pend.pc);
    default:
        return 0;
    }
}

int rl_macos_main(const rl_macos_program *p, int argc, char **argv)
{
    memset(&mac, 0, sizeof mac);
    mac.prog = p;
    mac.heap_next = MAC_HEAP_LO;
    mac_ipc_reset();
    mac_thread_b_reset();
    if (!rl_cfg()->loaded)
        rl_config_load();
#if defined(RL_MAC_X64)
    if (rl_core_init(&g_guest, rl_x64_cpu()) != 0)
        return fail("%s", "cannot start the runtime core");
    /* Three 64 GiB slots (the program's, nano malloc's and the cache's) plus the guard, behind the address table. */
    static const uint16_t used[3] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    if (rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0) != 0 || rl_vm_slots_init(&mac.vm, used, 3) != 0)
        return fail("%s", "cannot reserve the guest address space (three 64 GiB slots)");
    rl_x64_set_address_bits(MAC_VA_BITS);
    rl_set_mem_base(mac.vm.base);
    rl_fault_install(&mac.vm);
    if (map_cache(p) != 0 || map_program(p) != 0)
        return 1;
    mac_commpage();
    mac_x64_install();
    mac_exc_install();
#else
    if (rl_core_init(&g_guest, rl_arm64_cpu()) != 0)
        return fail("%s", "cannot start the runtime core");
    if (rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0)
        return fail("%s", "cannot reserve the 39-bit guest address space");
    rl_arm64_set_va_bits(MAC_VA_BITS);
    rl_set_mem_base(mac.vm.base);
    rl_fault_install(&mac.vm);
    rl_pac_seed(rand64());
    if (map_cache(p) != 0 || map_program(p) != 0)
        return 1;
    mac_commpage();
    rl_arm64_set_brk_hook(mac_brk);
    mac_exc_install();
#endif
    for (int i = 0; i < 3; i++) {
        mac.fds[i].used = true;
        mac.fds[i].host = i;
    }
    bool windowed = p->code_range_count != 0;
    rl_startup *tx = rl_startup_begin();
    int registered = windowed ? rl_startup_windows(tx, p->code_ranges, p->code_range_count, p->units, p->unit_count,
                                                          p->image_id)
                              : rl_startup_flat(tx, p->code_lo, p->code_hi, p->units, p->unit_count, p->image_id);
    if (registered != 0) {
        rl_startup_abort(tx);
        rl_set_mem_base(NULL);
        rl_vm_destroy(&mac.vm);
        return fail("%s", windowed ? "cannot register lifted units in the program's code windows"
                                  : "cannot register lifted units in the dispatch table");
    }
    rl_report_info("guest", "macos");
    rl_report_info("program", p->name);
    struct rl_thread *t = rl_thread_alloc();
    if (!t) {
        fail("%s", "cannot create the main thread");
        goto failed;
    }
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    char *self[1] = { (char *)p->exec_path };
    if (argc < 1) {
        argc = 1;
        argv = self;
    }
    if (build_stack(c, p, argc, argv) != 0)
        goto failed;
    if (rl_startup_commit(tx) != 0) {
        tx = NULL;
        goto failed;
    }
    mac_signal_install();
    uint64_t entry = p->dyld_entry;
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "entering dyld at 0x%llx, sp 0x%llx", (unsigned long long)entry,
#if defined(RL_MAC_X64)
               (unsigned long long)c->r[RL_X64_RSP]);
#else
               (unsigned long long)c->sp);
#endif
    int rc = mac_exc_run(c, entry, run_main);
    int status = finish(c, rc);
    mac_signal_reset();
    fflush(stdout);
    rl_process_exit((uint32_t)status);
    return status;

failed:
    if (t) {
        rl_thread_bind(NULL);
        rl_thread_free(t);
    }
    rl_startup_abort(tx);
    rl_set_mem_base(NULL);
    rl_vm_destroy(&mac.vm);
    return 1;
}