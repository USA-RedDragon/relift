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

#include <inttypes.h>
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
static uint64_t g_flex_id;

typedef struct flex_name {
    struct flex_name *next;
    uint64_t start, end, tag;
    char text[RL_ORBIS_FLEX_NAME_SIZE];
} flex_name;

static flex_name *g_flex_names;

enum { KERNEL_LO = 0x40000000ull, KERNEL_HI = 0x50000000ull, MMAP_LO = 0x100000000ull };
enum { FLEX_TAG = 7, FLEX_TAG_SHIFT = 8, FLEX_TAG_MASK = (1 << FLEX_TAG_SHIFT) - 1 };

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
    rl_orbis_time_reset();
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

static bool is_flex(uint64_t tag) { return (tag & FLEX_TAG_MASK) == FLEX_TAG; }

/** @brief Whether [addr, addr + len) holds only memory mmap may replace (nothing, or mappings it made). */
static bool replaceable(uint64_t addr, uint64_t len, bool unmap)
{
    for (uint64_t p = addr; p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (b.tag != 0 && b.tag != RL_ORBIS_TAG_MMAP && b.tag != RL_ORBIS_TAG_FILE && !(unmap && is_flex(b.tag)))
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
        else if (!replaceable(addr, size, false))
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

static const char *flex_name_find(uint64_t tag)
{
    for (flex_name *n = g_flex_names; n; n = n->next)
        if (n->tag == tag)
            return n->text;
    return NULL;
}

void rl_orbis_flex_names_reset(void)
{
    pthread_mutex_lock(&g_lock);
    while (g_flex_names) {
        flex_name *n = g_flex_names;
        g_flex_names = n->next;
        free(n);
    }
    pthread_mutex_unlock(&g_lock);
}

static void flex_names_prune(uint64_t addr, uint64_t end)
{
    for (flex_name **p = &g_flex_names; *p;) {
        flex_name *n = *p;
        bool live = addr >= n->end || end <= n->start;
        for (uint64_t a = n->start; !live && a < n->end;) {
            rl_vm_block b = rl_vm_query(&g_vm, a);
            live = b.tag == n->tag;
            a = b.addr + b.size;
        }
        if (live) {
            p = &n->next;
        } else {
            *p = n->next;
            free(n);
        }
    }
}

int rl_orbis_munmap(uint64_t addr, uint64_t len)
{
    if (addr % RL_ORBIS_PAGE || len == 0)
        return RL_ORBIS_EINVAL;
    uint64_t size = page_up(len);
    if (size < len || addr < g_mmap_lo || addr > g_mmap_hi || size > g_mmap_hi - addr)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    if (!replaceable(addr, size, true))
        rc = RL_ORBIS_EINVAL;
    else if (rl_vm_set(&g_vm, addr, size, RL_VM_NONE, 0, RL_VM_DISCARD) != 0)
        rc = RL_ORBIS_ENOMEM;
    else
        flex_names_prune(addr, addr + size);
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

static bool user_access(uint64_t addr, size_t size, uint32_t perm)
{
    return addr && rl_orbis_guest_accessible(addr, size, perm);
}

static int flex_range(uint64_t addr, uint64_t len, bool allow_free)
{
    for (uint64_t p = addr; p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        if (!b.tag) {
            if (!allow_free)
                return RL_ORBIS_ENOMEM;
        } else if (!is_flex(b.tag)) {
            return RL_ORBIS_EOPNOTSUPP;
        }
        p = b.addr + b.size;
    }
    return 0;
}

int rl_orbis_flex_map(uint64_t out, uint64_t len, uint32_t prot, bool fixed, bool no_overwrite, const char *name)
{
    if (!len || len % RL_ORBIS_PAGE)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    int rc = 0, content = RL_VM_FRESH;
    uint64_t addr = 0, next = 0;
    if (!user_access(out, sizeof addr, RL_VM_RW) || !rl_orbis_read(out, &addr, sizeof addr)) {
        rc = RL_ORBIS_EFAULT;
    } else if (fixed) {
        if (addr % RL_ORBIS_PAGE || addr < g_mmap_lo || addr >= g_mmap_hi || len > g_mmap_hi - addr)
            rc = RL_ORBIS_EINVAL;
        else {
            bool occupied = !range_free(addr, len, &next);
            if (occupied && no_overwrite)
                rc = RL_ORBIS_ENOMEM;
            else if (out < addr + len && addr < out + sizeof addr)
                rc = RL_ORBIS_EOPNOTSUPP;
            else
                rc = flex_range(addr, len, true);
            if (occupied)
                content = RL_VM_DISCARD;
        }
    } else {
        if (addr >= g_mmap_lo && addr < g_mmap_hi)
            addr = find_gap(addr, g_mmap_hi, len, RL_ORBIS_PAGE);
        else
            addr = 0;
        if (!addr)
            addr = find_gap(g_mmap_lo, g_mmap_hi, len, RL_ORBIS_PAGE);
        if (!addr)
            rc = RL_ORBIS_ENOMEM;
    }
    flex_name *entry = !rc && name ? calloc(1, sizeof *entry) : NULL;
    if (!rc && ((name && !entry) || g_flex_id == (UINT64_MAX >> FLEX_TAG_SHIFT)))
        rc = RL_ORBIS_ENOMEM;
    uint64_t tag = ((g_flex_id + 1) << FLEX_TAG_SHIFT) | FLEX_TAG;
    if (!rc && rl_vm_set(&g_vm, addr, len, perm_of(prot), tag, content) != 0)
        rc = RL_ORBIS_ENOMEM;
    if (!rc) {
        g_flex_id++;
        if (content == RL_VM_DISCARD)
            flex_names_prune(addr, addr + len);
        if (entry) {
            entry->start = addr;
            entry->end = addr + len;
            entry->tag = tag;
            memcpy(entry->text, name, sizeof entry->text);
            entry->next = g_flex_names;
            g_flex_names = entry;
        }
        if (!rl_orbis_write(out, &addr, sizeof addr))
            rc = RL_ORBIS_EIO;
    } else {
        free(entry);
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_flex_protect(uint64_t addr, uint64_t len, uint32_t prot)
{
    if (!len || (addr | len) % RL_ORBIS_PAGE || addr > g_vm.size || len > g_vm.size - addr)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    int rc = flex_range(addr, len, false);
    for (uint64_t p = addr; !rc && p < addr + len;) {
        rl_vm_block b = rl_vm_query(&g_vm, p);
        uint64_t end = b.addr + b.size < addr + len ? b.addr + b.size : addr + len;
        if (rl_vm_set(&g_vm, p, end - p, perm_of(prot), b.tag, RL_VM_KEEP) != 0)
            rc = RL_ORBIS_ENOMEM;
        p = end;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

typedef struct flex_info {
    uint64_t start, end, offset;
    uint32_t protection, memory_type;
    uint8_t attributes;
    char name[RL_ORBIS_FLEX_NAME_SIZE];
    uint8_t reserved[7];
} flex_info;

_Static_assert(sizeof(flex_info) == RL_ORBIS_VQUERY_SIZE, "VirtualQuery record size");

static int query_flex(uint64_t addr, flex_info *info)
{
    if (addr >= g_vm.size)
        return RL_ORBIS_EACCES;
    rl_vm_block b = rl_vm_query(&g_vm, addr);
    if (!b.tag)
        return RL_ORBIS_EACCES;
    if (!is_flex(b.tag))
        return RL_ORBIS_EOPNOTSUPP;
    *info = (flex_info){ .start = b.addr, .end = b.addr + b.size, .attributes = 1 };
    if (b.perm & RL_VM_R)
        info->protection |= RL_ORBIS_PROT_READ;
    if (b.perm & RL_VM_W)
        info->protection |= RL_ORBIS_PROT_WRITE;
    const char *name = flex_name_find(b.tag);
    if (name)
        memcpy(info->name, name, sizeof info->name);
    else
        snprintf(info->name, sizeof info->name, "anon:%012" PRIx64, b.tag >> FLEX_TAG_SHIFT);
    return 0;
}

int rl_orbis_flex_vquery(uint64_t addr, uint64_t out)
{
    pthread_mutex_lock(&g_lock);
    flex_info info;
    int rc = query_flex(addr, &info);
    if (!rc && (!user_access(out, sizeof info, RL_VM_W) || !rl_orbis_write(out, &info, sizeof info)))
        rc = RL_ORBIS_EFAULT;
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rl_orbis_flex_query_protection(uint64_t addr, uint64_t start, uint64_t end, uint64_t prot)
{
    pthread_mutex_lock(&g_lock);
    flex_info info;
    int rc = query_flex(addr, &info);
    if (!rc && (!user_access(start, sizeof info.start, RL_VM_W) || !user_access(end, sizeof info.end, RL_VM_W) ||
                !user_access(prot, sizeof info.protection, RL_VM_W) || !rl_orbis_write(start, &info.start, sizeof info.start) ||
                !rl_orbis_write(end, &info.end, sizeof info.end) || !rl_orbis_write(prot, &info.protection, sizeof info.protection)))
        rc = RL_ORBIS_EFAULT;
    pthread_mutex_unlock(&g_lock);
    return rc;
}
