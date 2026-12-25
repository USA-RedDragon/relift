/**
 * @file mem.c
 * @brief The guest address space of a loaded program and its allocator.
 *
 * One rl_vm of 2^bits bytes (at least 2^34) at the console's 16 KiB page.
 * Below 1 GiB sit the program's segments (relift-orbis loads at 0x400000),
 * [1 GiB, 1.25 GiB) is the kernel zone (thread blocks, argument blocks),
 * [4 GiB, 7/8 of the space) is the zone sceKernelMmap, thread stacks and
 * file mappings come from, and the last eighth holds addresses with no
 * memory behind them: the import stubs and the thread return stub.
 * A block's rl_vm tag says what it is (RL_ORBIS_TAG_*): a tag of zero is
 * free space, so the allocator needs no table of its own.
 */
#include "orbis_int.h"
#include <relift/finish.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static const rl_guest_desc g_guest = {
    .name = "orbis",
    .page_size = RL_ORBIS_PAGE,
    .address_bits = 40,
    .tick_hz = 1000000000,
};

static rl_vm g_vm;
static unsigned g_bits;
static unsigned g_want_bits = 40;
static bool g_ready;
static uint64_t g_mmap_lo, g_mmap_hi, g_stub_base;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void (*g_stop_hook)(const char *kind, const char *text);

enum { KERNEL_LO = 0x40000000ull, KERNEL_HI = 0x50000000ull, MMAP_LO = 0x100000000ull };

void rl_orbis_set_bits(unsigned bits) { g_want_bits = bits; }

void rl_orbis_set_stop_hook(void (*hook)(const char *kind, const char *text)) { g_stop_hook = hook; }

_Noreturn void rl_orbis_stop(const char *kind, const char *fmt, ...)
{
    char text[900];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (g_stop_hook)
        g_stop_hook(kind, text);
    rl_stop(kind, "%s", text);
}

rl_vm *rl_orbis_vm(void) { return &g_vm; }
uint8_t *rl_orbis_mem(void) { return g_vm.base; }
unsigned rl_orbis_bits(void) { return g_bits; }
uint64_t rl_orbis_stub_base(void) { return g_stub_base; }
uint64_t rl_orbis_mmap_lo(void) { return g_mmap_lo; }
uint64_t rl_orbis_mmap_hi(void) { return g_mmap_hi; }

static uint64_t page_up(uint64_t v) { return (v + RL_ORBIS_PAGE - 1) & ~(RL_ORBIS_PAGE - 1); }

static uint32_t perm_of(uint32_t prot)
{
    uint32_t p = RL_VM_NONE;
    if (prot & RL_ORBIS_PROT_READ)
        p |= RL_VM_R;
    if (prot & RL_ORBIS_PROT_WRITE)
        p |= RL_VM_RW;
    if (prot & RL_ORBIS_PROT_EXEC)
        p |= RL_VM_X | RL_VM_R;
    return p;
}

int rl_orbis_init(const char *app0)
{
    if (g_ready)
        return rl_orbis_fs_init(app0);
    if (rl_core_init(&g_guest, rl_x64_cpu()) != 0)
        return -1;
    unsigned bits = g_want_bits < 34 ? 34 : g_want_bits > g_guest.address_bits ? g_guest.address_bits : g_want_bits;
    for (; bits >= 34; bits -= 2)
        if (rl_vm_init(&g_vm, bits, 0) == 0)
            break;
    if (bits < 34)
        return -1;
    g_bits = bits;
    uint64_t size = 1ull << bits;
    g_mmap_lo = MMAP_LO;
    g_mmap_hi = size / 8 * 7;
    g_stub_base = g_mmap_hi;
    rl_x64_set_address_bits(bits);
    rl_set_mem_base(g_vm.base);
    rl_fault_install(&g_vm);
    g_ready = true;
    return rl_orbis_fs_init(app0);
}

bool rl_orbis_mapped(uint64_t addr, uint64_t n)
{
    if (n == 0)
        return true;
    if (addr + n < addr || addr + n > g_vm.size)
        return false;
    for (uint64_t p = addr; p < addr + n;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (b.tag == 0)
            return false;
        p = b.addr + b.size;
    }
    return true;
}

bool rl_orbis_read(uint64_t addr, void *dst, size_t n)
{
    if (!rl_orbis_mapped(addr, n))
        return false;
    return rl_vm_kernel_read_checked(&g_vm, dst, addr, n) == 0;
}

bool rl_orbis_write(uint64_t addr, const void *src, size_t n)
{
    if (!rl_orbis_mapped(addr, n))
        return false;
    return rl_vm_kernel_write_checked(&g_vm, addr, src, n) == 0;
}

bool rl_orbis_read_cstr(uint64_t addr, char *dst, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!rl_orbis_read(addr + i, dst + i, 1))
            return false;
        if (dst[i] == 0)
            return true;
    }
    return false;
}

uint64_t rl_orbis_ld64(uint64_t addr)
{
    uint64_t v = 0;
    return rl_orbis_read(addr, &v, 8) ? v : 0;
}

static bool range_free(uint64_t a, uint64_t len, uint64_t *next)
{
    for (uint64_t p = a; p < a + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (b.tag != 0) {
            *next = b.addr + b.size;
            return false;
        }
        p = b.addr + b.size;
    }
    return true;
}

static uint64_t find_gap(uint64_t lo, uint64_t hi, uint64_t len, uint64_t align)
{
    if (align < RL_ORBIS_PAGE)
        align = RL_ORBIS_PAGE;
    uint64_t a = lo;
    for (;;) {
        a = (a + align - 1) & ~(align - 1);
        if (a + len > hi || a + len < a)
            return 0;
        uint64_t next = 0;
        if (range_free(a, len, &next))
            return a;
        a = next;
    }
}

uint64_t rl_orbis_alloc(uint64_t len, uint64_t align, uint64_t lo, uint64_t hi, uint32_t tag, uint32_t prot)
{
    len = page_up(len);
    if (len == 0)
        return 0;
    pthread_mutex_lock(&g_lock);
    uint64_t a = find_gap(lo, hi, len, align);
    if (a && rl_vm_set(&g_vm, a, len, perm_of(prot), tag, RL_VM_FRESH) != 0)
        a = 0;
    pthread_mutex_unlock(&g_lock);
    return a;
}

uint64_t rl_orbis_kernel_alloc(uint64_t len) { return rl_orbis_alloc(len, RL_ORBIS_PAGE, KERNEL_LO, KERNEL_HI, RL_ORBIS_TAG_KERNEL, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE); }

void rl_orbis_release(uint64_t addr, uint64_t len)
{
    pthread_mutex_lock(&g_lock);
    (void)rl_vm_set(&g_vm, addr, page_up(len), RL_VM_NONE, 0, RL_VM_DISCARD);
    pthread_mutex_unlock(&g_lock);
}

uint64_t rl_orbis_stack_alloc(uint64_t size)
{
    size = page_up(size);
    uint64_t a = rl_orbis_alloc(size + RL_ORBIS_PAGE, RL_ORBIS_PAGE, g_mmap_lo, g_mmap_hi, RL_ORBIS_TAG_STACK, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE);
    if (!a)
        return 0;
    pthread_mutex_lock(&g_lock);
    (void)rl_vm_set(&g_vm, a, RL_ORBIS_PAGE, RL_VM_NONE, RL_ORBIS_TAG_GUARD, RL_VM_KEEP);
    pthread_mutex_unlock(&g_lock);
    return a + RL_ORBIS_PAGE;
}

void rl_orbis_stack_free(uint64_t base, uint64_t size) { rl_orbis_release(base - RL_ORBIS_PAGE, page_up(size) + RL_ORBIS_PAGE); }

int rl_orbis_map_fixed(uint64_t addr, uint64_t len, uint32_t prot)
{
    len = page_up(len);
    if (addr % RL_ORBIS_PAGE || len == 0 || addr + len < addr || addr + len > g_mmap_hi)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    uint64_t next = 0;
    int rc = 0;
    if (!range_free(addr, len, &next))
        rc = RL_ORBIS_EEXIST;
    else if (rl_vm_set(&g_vm, addr, len, perm_of(prot), RL_ORBIS_TAG_IMAGE, RL_VM_FRESH) != 0)
        rc = RL_ORBIS_ENOMEM;
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_protect(uint64_t addr, uint64_t len, uint32_t prot)
{
    len = page_up(len);
    if (addr % RL_ORBIS_PAGE || !rl_orbis_mapped(addr, len))
        return RL_ORBIS_ENOMEM;
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    for (uint64_t p = addr; p < addr + len && rc == 0;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        uint64_t end = b.addr + b.size < addr + len ? b.addr + b.size : addr + len;
        if (rl_vm_set(&g_vm, p, end - p, perm_of(prot), b.tag, RL_VM_KEEP) != 0)
            rc = RL_ORBIS_ENOMEM;
        p = end;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

/** @brief Whether [addr, addr + len) holds only memory mmap may replace (nothing, or mappings it made). */
static bool replaceable(uint64_t addr, uint64_t len)
{
    for (uint64_t p = addr; p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (b.tag != 0 && b.tag != RL_ORBIS_TAG_MMAP && b.tag != RL_ORBIS_TAG_FILE)
            return false;
        p = b.addr + b.size;
    }
    return true;
}

int rl_orbis_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, int64_t off, uint64_t *out)
{
    enum { KNOWN_PROT = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_EXEC | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE };
    if (len == 0 || (prot & ~KNOWN_PROT))
        return RL_ORBIS_EINVAL;
    bool anon = flags & RL_ORBIS_MAP_ANON;
    bool shared = flags & RL_ORBIS_MAP_SHARED, priv = flags & RL_ORBIS_MAP_PRIVATE;
    if (shared == priv && !anon)
        return RL_ORBIS_EINVAL;
    if (anon ? fd != -1 : (fd < 0 || off < 0 || (uint64_t)off % RL_ORBIS_PAGE))
        return RL_ORBIS_EINVAL;
    if (!anon && shared && (prot & RL_ORBIS_PROT_WRITE))
        return RL_ORBIS_ENODEV;
    uint64_t size = page_up(len);
    if (size < len)
        return RL_ORBIS_ENOMEM;
    unsigned shift = ((unsigned)flags >> RL_ORBIS_MAP_ALIGN_SHIFT) & 0x3f;
    uint64_t align = shift >= 14 && shift < 40 ? 1ull << shift : RL_ORBIS_PAGE;
    uint32_t tag = anon ? RL_ORBIS_TAG_MMAP : RL_ORBIS_TAG_FILE;
    pthread_mutex_lock(&g_lock);
    uint64_t a = 0;
    int rc = 0;
    if (flags & RL_ORBIS_MAP_FIXED) {
        if (addr % RL_ORBIS_PAGE || addr < g_mmap_lo || addr + size > g_mmap_hi || addr + size < addr)
            rc = RL_ORBIS_EINVAL;
        else if (!replaceable(addr, size))
            rc = RL_ORBIS_ENOMEM;
        else
            a = addr;
    } else {
        uint64_t next = 0;
        if (addr && addr % RL_ORBIS_PAGE == 0 && addr % align == 0 && addr >= g_mmap_lo && addr + size <= g_mmap_hi &&
            range_free(addr, size, &next))
            a = addr;
        else
            a = find_gap(g_mmap_lo, g_mmap_hi, size, align);
        if (!a)
            rc = RL_ORBIS_ENOMEM;
    }
    if (rc == 0) {
        if (rl_vm_set(&g_vm, a, size, RL_VM_RW, tag, RL_VM_FRESH) != 0)
            rc = RL_ORBIS_ENOMEM;
    }
    pthread_mutex_unlock(&g_lock);
    if (rc)
        return rc;
    if (!anon) {
        uint8_t *buf = malloc(size);
        if (!buf) {
            rl_orbis_munmap(a, size);
            return RL_ORBIS_ENOMEM;
        }
        int64_t n = rl_orbis_fd_pread(fd, buf, size, (uint64_t)off);
        if (n < 0) {
            free(buf);
            rl_orbis_munmap(a, size);
            return (int)-n;
        }
        rl_vm_kernel_write(&g_vm, a, buf, (uint64_t)n);
        free(buf);
    }
    rc = rl_vm_set(&g_vm, a, size, perm_of((uint32_t)prot), tag, RL_VM_KEEP) != 0 ? RL_ORBIS_ENOMEM : 0;
    if (rc) {
        rl_orbis_munmap(a, size);
        return rc;
    }
    *out = a;
    return 0;
}

int rl_orbis_munmap(uint64_t addr, uint64_t len)
{
    if (addr % RL_ORBIS_PAGE || len == 0)
        return RL_ORBIS_EINVAL;
    len = page_up(len);
    if (addr < g_mmap_lo || addr + len > g_mmap_hi || addr + len < addr)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    if (!replaceable(addr, len))
        rc = RL_ORBIS_EINVAL;
    else if (rl_vm_set(&g_vm, addr, len, RL_VM_NONE, 0, RL_VM_DISCARD) != 0)
        rc = RL_ORBIS_ENOMEM;
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_madvise(uint64_t addr, uint64_t len, int advice)
{
    if (addr % RL_ORBIS_PAGE || advice < 0 || advice > 9)
        return RL_ORBIS_EINVAL;
    if (len == 0)
        return 0;
    return rl_orbis_mapped(addr, page_up(len)) ? 0 : RL_ORBIS_ENOMEM;
}
