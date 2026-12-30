/**
 * @file vm.c
 * @brief Guest address space: reservation, the exact map at the guest page
 * size and the host protection policy of docs/abi.md section 2.
 *
 * Invariant: a guest page that is not mapped reads as zero. Unmapping
 * (RL_VM_DISCARD) releases whole host pages and zeroes the guest pages of
 * partly covered host pages, so mapping needs no work.
 */
#include "vm_init.h"

#include <relift/finish.h>

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ANDROID__) && __ANDROID_API__ < 30
#error "relift needs Android API level 30 or newer (memfd_create): build for API level 30 or later (for example with the NDK clang named <arch>-linux-android30-clang)"
#endif

#if defined(_WIN32)
#include <relift/finish.h>
#include <io.h>
#include <windows.h>

#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/falloc.h>
#endif

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

#if defined(_WIN32)
#include "vm_win.h"
#else
static void *os_reserve(uint64_t len)
{
    void *p = mmap(NULL, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

#if defined(RL_NATIVE_EXEC)
/** @brief Reserves [p, p + len) at that address, or returns NULL when any of it is taken. */
static void *os_reserve_at(void *p, uint64_t len)
{
    void *r = mmap(p, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (r == MAP_FAILED)
        return NULL;
    if (r != p) {
        munmap(r, len);
        return NULL;
    }
    return r;
}
#else
static void *os_reserve_at(void *p, uint64_t len)
{
    (void)p;
    (void)len;
    return NULL;
}
#endif

static void os_release(void *p, uint64_t len)
{
    munmap(p, len);
}

static int os_protect(void *p, uint64_t len, int prot, uint64_t granule)
{
    (void)granule;
    return mprotect(p, len, prot);
}

static int os_decommit(void *p, uint64_t len)
{
    return mmap(p, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED ? -1 : 0;
}
#endif

static const char *os_error(void)
{
#if defined(_WIN32)
    static _Thread_local char b[32];
    snprintf(b, sizeof b, "error %lu", (unsigned long)GetLastError());
    return b;
#else
    return strerror(errno);
#endif
}

static int vm_set_c(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content);
static rl_vm_block vm_query_c(const rl_vm *vm, uint64_t addr);
static int vm_host_prot_c(const rl_vm *vm, uint64_t addr);
static bool vm_changed_since_at_c(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size, uint64_t *at);

/** @brief True when compact range [addr, addr+size) is inside the space (the internal functions take compact addresses). */
static bool c_contains(const rl_vm *vm, uint64_t addr, uint64_t size) { return addr < vm->size && size <= vm->size - addr; }

/** @brief A compact address as the guest sees it, for the hooks the guest layer gave (they take guest addresses). */
static uint64_t g_of(const rl_vm *vm, uint64_t c)
{
    bool guard;
    return rl_vm_out(vm, c, &guard);
}

#if defined(RL_NATIVE_EXEC) && defined(__linux__)
static void vm_lock(const rl_vm *vm);
static void vm_unlock(const rl_vm *vm);
static int reserve(rl_vm *vm, uint32_t extra);
static uint32_t split(rl_vm *vm, uint64_t at);
#endif

static uint64_t align_down(uint64_t v, uint64_t a) { return v & ~(a - 1); }
static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

#if defined(RL_NATIVE_EXEC)
/** @brief The host protection of a page guest code runs on natively: readable and executable, never writable. */
static int exec_prot(void) { return PROT_READ | PROT_EXEC; }

/** @brief Makes the host CPU fetch [p, e) afresh after the runtime wrote guest code there. */
static void code_written(char *p, char *e) { __builtin___clear_cache(p, e); }
#else
/** @brief No host page is executable where native execution is not built in (RL_NATIVE_EXEC, core.h). */
static int exec_prot(void) { return 0; }

static void code_written(char *p, char *e)
{
    (void)p;
    (void)e;
}
#endif

static int prot_of(const rl_vm *vm, uint32_t perm)
{
    int p = PROT_NONE;
    if (perm & RL_VM_R)
        p |= PROT_READ;
    if (vm->native_exec && !vm->linked_only && (perm & RL_VM_X))
        return p | exec_prot();
    if (perm & RL_VM_W)
        p |= PROT_READ | PROT_WRITE;
    return p;
}

/** @brief Makes vm's region stamps when RELIFT_VM_REGION_CHANGES is set (see g_regions). */
static void regions_make(const rl_vm *vm);
/** @brief Frees vm's region stamps. */
static void regions_free(const rl_vm *vm);

int rl_vm_init(rl_vm *vm, unsigned bits, uint64_t host_page)
{
    const rl_guest_desc *g = rl_core_guest();
    if (!g || bits > g->address_bits || bits >= 64) {
        memset(vm, 0, sizeof *vm);
        return -1;
    }
    return rl_vm_init_size(vm, 1ull << bits, host_page);
}

static uint64_t vm_host_page(uint64_t host_page, uint64_t real, uint64_t guest_page)
{
    static atomic_flag warned = ATOMIC_FLAG_INIT;
    bool configured = host_page == 0 && rl_cfg()->host_page != 0;
    if (host_page == 0)
        host_page = rl_cfg()->host_page;
    if (host_page < real)
        host_page = real;
    if (host_page < guest_page) {
        if (configured && !atomic_flag_test_and_set_explicit(&warned, memory_order_relaxed))
            fprintf(stderr, "relift: RELIFT_HOST_PAGE raised from %llu to %llu for guest page size\n",
                    (unsigned long long)host_page, (unsigned long long)guest_page);
        host_page = guest_page;
    }
    return host_page;
}

int rl_vm_init_alloc(rl_vm *vm, uint64_t lo, uint64_t size, uint64_t host_page, void *(*allocate)(size_t, size_t))
{
    uint64_t real = rl_os_page_size();
    const rl_guest_desc *g = rl_core_guest();
    memset(vm, 0, sizeof *vm);
    if (!g || size <= lo || (g->address_bits < 64 && size > 1ull << g->address_bits))
        return -1;
    host_page = vm_host_page(host_page, real, g->page_size);
    if ((host_page & (host_page - 1)) || ((lo | size) & (host_page - 1)) || (lo && lo < RL_VM_GUARD_LO))
        return -1;
    uint64_t marks = !lo && g->write_marks ? size >> RL_DIRTY_SHIFT : 0;
    uint64_t below = marks ? RL_DIRTY_OFF : RL_VM_GUARD_LO;
    uint64_t overhead = below + RL_VM_GUARD_HI + (lo ? 0 : host_page);
    if (marks > RL_DIRTY_CAP || size - lo > UINT64_MAX - overhead)
        return -1;
    uint64_t len = size - lo + overhead;
    void *p = lo ? os_reserve_at((void *)(uintptr_t)(lo - below), len) : os_reserve(len);
    if (!p)
        return -1;
    vm->host_page = host_page;
    vm->guest_page = g->page_size;
    vm->size = size;
    vm->map_start = p;
    vm->map_len = len;
    vm->native_exec = lo != 0;
    vm->first = lo;
    if (!lo)
        vm->base = (uint8_t *)(uintptr_t)align_up((uintptr_t)p + below, host_page);
    if (marks) {
        vm->dirty = vm->base - RL_DIRTY_OFF;
        if (os_protect(vm->dirty, align_up(marks, host_page), PROT_READ | PROT_WRITE, 0) != 0)
            goto fail;
    }
    vm->cap = 64;
    vm->blocks = allocate(vm->cap, sizeof *vm->blocks);
    pthread_mutexattr_t a;
    if (!vm->blocks || pthread_mutexattr_init(&a))
        goto fail;
    int rc = pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    if (!rc)
        rc = pthread_mutex_init(&vm->lock, &a);
    pthread_mutexattr_destroy(&a);
    if (rc)
        goto fail;
    vm->blocks[0] = (rl_vm_block){ 0, vm->size, 0, RL_VM_NONE, 0 };
    vm->count = 1;
    if (marks)
        rl_dirty_attach(vm->dirty, marks);
    regions_make(vm);
    return 0;
fail:
    free(vm->blocks);
    os_release(p, len);
    memset(vm, 0, sizeof *vm);
    return -1;
}

int rl_vm_init_size(rl_vm *vm, uint64_t size, uint64_t host_page)
{
    return rl_vm_init_alloc(vm, 0, size, host_page, calloc);
}

int rl_vm_init_identity(rl_vm *vm, uint64_t lo, uint64_t size, uint64_t host_page)
{
    if (!lo) {
        memset(vm, 0, sizeof *vm);
        return -1;
    }
    return rl_vm_init_alloc(vm, lo, size, host_page, calloc);
}

int rl_vm_init_direct(rl_vm *vm, uint64_t lo, uint64_t size)
{
    const rl_guest_desc *guest = rl_core_guest();
    if (!guest || guest->write_marks) {
        memset(vm, 0, sizeof *vm);
        return -1;
    }
    if (rl_vm_init_identity(vm, lo, size, 0))
        return -1;
    if (vm->host_page != vm->guest_page) {
        rl_vm_destroy(vm);
        return -1;
    }
    vm->linked_only = true;
    return 0;
}

uint8_t *rl_addr_tbl[RL_SLOT_COUNT];

int rl_vm_slots_init(rl_vm *vm, const uint16_t *used, uint32_t count)
{
    const uint64_t span = 1ull << RL_SLOT_SHIFT;
    if (!vm->base || vm->dirty || count == 0 || count + 1 > RL_SLOT_COUNT || vm->size != (uint64_t)(count + 1) * span)
        return -1;
    uint16_t *slot = calloc(RL_SLOT_COUNT, sizeof *slot), *slot_of = calloc(count + 1, sizeof *slot_of);
    if (!slot || !slot_of) {
        free(slot);
        free(slot_of);
        return -1;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (used[i] >= RL_SLOT_COUNT || slot[used[i]]) {
            free(slot);
            free(slot_of);
            return -1;
        }
        slot[used[i]] = (uint16_t)(i + 1);
        slot_of[i + 1] = used[i];
    }
    for (uint32_t g = 0; g < RL_SLOT_COUNT; g++) {
        uint64_t guest = (g < RL_SLOT_COUNT / 2 ? (uint64_t)g : (0xffff000ull | g)) << RL_SLOT_SHIFT;
        uint64_t compact = (uint64_t)slot[g] << RL_SLOT_SHIFT;
        rl_addr_tbl[g] = vm->base + compact - guest;
    }
    vm->slot = slot;
    vm->slot_of = slot_of;
    vm->slot_count = count + 1;
    return 0;
}

#if defined(__linux__)
/** @brief One line of /proc/self/maps. */
typedef struct maps_line {
    uintptr_t lo, hi;
    uint64_t off;
    unsigned long inode;
    char perm[5];
    char path[512];
} maps_line;

static bool maps_parse(const char *line, maps_line *m)
{
    int at = 0;
    m->path[0] = 0;
    if (sscanf(line, "%lx-%lx %4s %llx %*s %lu %n", (unsigned long *)&m->lo, (unsigned long *)&m->hi, m->perm,
               (unsigned long long *)&m->off, &m->inode, &at) < 5)
        return false;
    snprintf(m->path, sizeof m->path, "%s", line + at);
    m->path[strcspn(m->path, "\n")] = 0;
    return true;
}
#endif

#if defined(RL_NATIVE_EXEC) && defined(__linux__)
int rl_vm_map_host_file(rl_vm *vm, uint64_t addr, const void *src, uint64_t size, char *path, size_t n)
{
    uintptr_t s = (uintptr_t)src;
    uint64_t len = align_up(size, vm->host_page);
    if (!vm->native_exec || !size || len < size || (s & (vm->host_page - 1)) || (addr & (vm->host_page - 1)) ||
        !rl_vm_contains(vm, addr, len) || len > UINTPTR_MAX - s)
        return -1;
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f)
        return -1;
    char line[1024];
    maps_line m, hit = { 0 };
    bool found = false;
    while (!found && fgets(line, sizeof line, f))
        if (maps_parse(line, &m) && s >= m.lo && s < m.hi) {
            hit = m;
            found = true;
        }
    fclose(f);
    if (!found || !hit.inode || hit.path[0] != '/' || s + len > hit.hi)
        return -1;
    uint64_t off = hit.off + (s - hit.lo);
    int fd = open(hit.path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    void *view = mmap(NULL, len, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, (off_t)off);
    close(fd);
    if (view == MAP_FAILED)
        return -1;
    if (memcmp(view, src, size) != 0) {
        rl_log(RL_LOG_ERROR, "vm", "mapping %s at 0x%llx from offset 0x%llx failed: the bytes differ", hit.path,
               (unsigned long long)addr, (unsigned long long)off);
        munmap(view, len);
        return -1;
    }
    vm_lock(vm);
    if (vm->linked_only && reserve(vm, 2)) {
        vm_unlock(vm);
        munmap(view, len);
        return -1;
    }
    if (mremap(view, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)(uintptr_t)addr) == MAP_FAILED) {
        int error = errno;
        vm_unlock(vm);
        munmap(view, len);
        rl_stop("vm-linked-map", "cannot place %s at 0x%llx: %s", hit.path, (unsigned long long)addr, strerror(error));
    }
    if (vm->linked_only) {
        uint32_t first = split(vm, addr), end = split(vm, addr + len);
        for (uint32_t i = first; i < end; i++)
            vm->blocks[i].linked_exec = 1;
    }
    vm_unlock(vm);
    if (path && n)
        snprintf(path, n, "%s", hit.path);
    return 0;
}
#else
int rl_vm_map_host_file(rl_vm *vm, uint64_t addr, const void *src, uint64_t size, char *path, size_t n)
{
    (void)vm;
    (void)addr;
    (void)src;
    (void)size;
    (void)path;
    (void)n;
    return -1;
}
#endif

int rl_vm_exec_audit(const rl_vm *vm, uint32_t *writable, uint32_t *anonymous)
{
    *writable = *anonymous = 0;
#if defined(__linux__)
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f)
        return -1;
    uintptr_t lo = (uintptr_t)vm->map_start, hi = lo + vm->map_len;
    char line[1024];
    maps_line m;
    while (fgets(line, sizeof line, f))
        if (maps_parse(line, &m) && m.lo < hi && m.hi > lo && m.perm[2] == 'x') {
            *writable += m.perm[1] == 'w';
            *anonymous += !m.inode;
            rl_log(RL_LOG_INFO, "vm", "executable guest mapping 0x%llx-0x%llx %s offset 0x%llx %s",
                   (unsigned long long)m.lo, (unsigned long long)m.hi, m.perm, (unsigned long long)m.off,
                   m.inode ? m.path : "(anonymous)");
        }
    fclose(f);
    return 0;
#else
    (void)vm;
    return -1;
#endif
}

void rl_vm_destroy(rl_vm *vm)
{
    regions_free(vm);
    if (vm->dirty)
        rl_dirty_detach(vm->dirty);
    if (vm->map_start) {
        os_release(vm->map_start, vm->map_len);
        pthread_mutex_destroy(&vm->lock);
    }
    free(vm->blocks);
    free((void *)vm->slot);
    free(vm->slot_of);
    memset(vm, 0, sizeof *vm);
}

/** @brief Takes the space's lock; the map is const to readers, the lock is not. */
static void vm_lock(const rl_vm *vm) { pthread_mutex_lock((pthread_mutex_t *)&vm->lock); }

static void vm_unlock(const rl_vm *vm) { pthread_mutex_unlock((pthread_mutex_t *)&vm->lock); }

void rl_vm_fork(rl_vm *vm, int step)
{
    switch (step) {
    case RL_FORK_PREPARE:
        vm_lock(vm);
        break;
    case RL_FORK_PARENT:
        vm_unlock(vm);
        break;
    default: {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&vm->lock, &a);
        pthread_mutexattr_destroy(&a);
        break;
    }
    }
}

static uint32_t find(const rl_vm *vm, uint64_t addr)
{
    uint32_t lo = 0, hi = vm->count;
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (vm->blocks[mid].addr <= addr)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

static int reserve(rl_vm *vm, uint32_t extra)
{
    if (vm->count + extra <= vm->cap)
        return 0;
    uint32_t cap = vm->cap * 2 + extra;
    rl_vm_block *b = realloc(vm->blocks, cap * sizeof *b);
    if (!b)
        return -1;
    vm->blocks = b;
    vm->cap = cap;
    return 0;
}

static uint32_t split(rl_vm *vm, uint64_t at)
{
    if (at >= vm->size)
        return vm->count;
    uint32_t i = find(vm, at);
    rl_vm_block *b = &vm->blocks[i];
    if (b->addr == at)
        return i;
    memmove(&vm->blocks[i + 2], &vm->blocks[i + 1], (vm->count - i - 1) * sizeof *b);
    vm->blocks[i + 1] = *b;
    vm->blocks[i + 1].addr = at;
    vm->blocks[i + 1].size = b->addr + b->size - at;
    b->size = at - b->addr;
    vm->count++;
    return i + 1;
}

static bool same(const rl_vm_block *a, const rl_vm_block *b)
{
    return a->perm == b->perm && a->tag == b->tag && a->linked_exec == b->linked_exec;
}

static void merge_around(rl_vm *vm, uint32_t i)
{
    if (i + 1 < vm->count && same(&vm->blocks[i], &vm->blocks[i + 1])) {
        vm->blocks[i].size += vm->blocks[i + 1].size;
        memmove(&vm->blocks[i + 1], &vm->blocks[i + 2], (vm->count - i - 2) * sizeof(rl_vm_block));
        vm->count--;
    }
    if (i > 0 && same(&vm->blocks[i - 1], &vm->blocks[i])) {
        vm->blocks[i - 1].size += vm->blocks[i].size;
        memmove(&vm->blocks[i], &vm->blocks[i + 1], (vm->count - i - 1) * sizeof(rl_vm_block));
        vm->count--;
    }
}

static uint32_t range_perm(const rl_vm *vm, uint64_t hp_start, uint64_t hp_end)
{
    uint32_t perm = 0;
    if (hp_end > vm->size)
        hp_end = vm->size;
    for (uint32_t i = find(vm, hp_start); i < vm->count && vm->blocks[i].addr < hp_end; i++)
        perm |= vm->blocks[i].perm;
    return perm;
}

static int union_guest(const rl_vm *vm, uint64_t start, uint64_t end)
{
    return prot_of(vm, range_perm(vm, start, end));
}

static int replacement_prot(const rl_vm *vm, uint64_t page, uint64_t addr, uint64_t end, uint32_t perm)
{
    uint64_t next = page + vm->host_page;
    if (page < addr)
        perm |= range_perm(vm, page, addr);
    if (end < next)
        perm |= range_perm(vm, end, next);
    return prot_of(vm, perm);
}

/** @brief prot without write access when a code page in [s, e) is watched (codewatch.c). */
static int code_mask(const rl_vm *vm, uint64_t s, uint64_t e, int prot)
{
    if ((prot & PROT_WRITE) && rl_cw_host_masked(vm, s, e - s))
        return prot & ~PROT_WRITE;
    return prot;
}

static int union_perm(const rl_vm *vm, uint64_t hp_start, uint64_t hp_end)
{
    return code_mask(vm, hp_start, hp_end, union_guest(vm, hp_start, hp_end));
}

static bool vm_host_writable_c(const rl_vm *vm, uint64_t addr) { return (vm_host_prot_c(vm, addr) & PROT_WRITE) != 0; }

/** @brief rl_vm_host_prot with the lock held. */
static int page_prot(const rl_vm *vm, uint64_t addr)
{
    uint64_t s = align_down(addr, vm->host_page);
    if (vm->linked_only) {
        const rl_vm_block *b = &vm->blocks[find(vm, s)];
        if (b->linked_exec && (b->perm & RL_VM_X))
            return exec_prot();
    }
    return union_perm(vm, s, s + vm->host_page);
}

static int vm_host_prot_c(const rl_vm *vm, uint64_t addr)
{
    vm_lock(vm);
    int prot = page_prot(vm, addr);
    vm_unlock(vm);
    return prot;
}

/** @brief Whether a live host-pointer import covers a page of [addr, addr + len) (rl_vm.host_import_hook). */
static bool imported(const rl_vm *vm, uint64_t addr, uint64_t len)
{
    bool (*hook)(uint64_t, uint64_t) = __atomic_load_n(&vm->host_import_hook, __ATOMIC_ACQUIRE);
    return hook && hook(g_of(vm, addr), len);
}

static int os_protect_one(rl_vm *vm, uint64_t addr, uint64_t len, int prot)
{
    if (os_protect(vm->base + addr, len, prot, vm->host_page) != 0) {
        rl_log(RL_LOG_ERROR, "vm", "protect(0x%llx, 0x%llx, %d) failed: %s", (unsigned long long)addr,
               (unsigned long long)len, prot, os_error());
        return -1;
    }
    return 0;
}

/** @brief Sets the host protection of [addr, addr + len), but pages a live import covers stay readable and writable. */
static int host_protect(rl_vm *vm, uint64_t addr, uint64_t len, int prot)
{
    vm->protect_calls++;
    const int rw = PROT_READ | PROT_WRITE;
    if ((prot & rw) == rw || !imported(vm, addr, len))
        return os_protect_one(vm, addr, len, prot);
    int rc = 0;
    for (uint64_t p = addr, hp = vm->host_page; p < addr + len; p += hp)
        if (os_protect_one(vm, p, hp, imported(vm, p, hp) ? rw : prot))
            rc = -1;
    return rc;
}

static bool vm_guest_writes_c(const rl_vm *vm, uint64_t addr)
{
    vm_lock(vm);
    uint64_t s = align_down(addr, vm->host_page);
    bool w = (union_guest(vm, s, s + vm->host_page) & PROT_WRITE) != 0;
    vm_unlock(vm);
    return w;
}

/** @brief Runs the change hook's begin over [addr, addr+size) (rl_vm_change_hook); returns the hook for change_end. */
static const rl_vm_change_hook *change_begin(const rl_vm *vm, uint64_t addr, uint64_t size, int content)
{
    const rl_vm_change_hook *h = __atomic_load_n(&vm->change_hook, __ATOMIC_ACQUIRE);
    if (h)
        h->begin(g_of(vm, addr), size, content);
    return h;
}

/** @brief Runs the end of the hook change_begin returned. */
static void change_end(const rl_vm_change_hook *h)
{
    if (h)
        h->end();
}

static void vm_resolve_c(rl_vm *vm, uint64_t addr, uint64_t size) { change_end(change_begin(vm, addr, size, RL_VM_KEEP)); }

static int vm_host_reapply_c(rl_vm *vm, uint64_t addr, uint64_t size)
{
    uint64_t hp = vm->host_page;
    if ((addr | size) & (hp - 1) || !c_contains(vm, addr, size))
        return -1;
    int rc = 0;
    const rl_vm_change_hook *h = change_begin(vm, addr, size, RL_VM_KEEP);
    vm_lock(vm);
    for (uint64_t p = addr; p < addr + size; p += hp) {
        int prot = page_prot(vm, p);
        if ((prot & (PROT_READ | PROT_WRITE)) != (PROT_READ | PROT_WRITE) && imported(vm, p, hp))
            prot = PROT_READ | PROT_WRITE;
        if (os_protect(vm->base + p, hp, prot, hp) != 0)
            rc = -1;
    }
    vm_unlock(vm);
    change_end(h);
    return rc;
}

static int vm_host_access_c(rl_vm *vm, uint64_t addr, uint64_t size, bool access)
{
    if ((addr | size) & (vm->host_page - 1) || !c_contains(vm, addr, size))
        return -1;
    return os_protect(vm->base + addr, size, access ? PROT_READ | PROT_WRITE : PROT_NONE, vm->host_page);
}

static int vm_host_watch_c(rl_vm *vm, uint64_t addr, uint64_t size, bool watch)
{
    if ((addr | size) & (vm->host_page - 1) || !c_contains(vm, addr, size))
        return -1;
    return os_protect(vm->base + addr, size, watch ? PROT_READ : PROT_READ | PROT_WRITE, vm->host_page);
}

static int apply_range(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, bool keep_linked)
{
    uint64_t hp = vm->host_page, end = addr + size;
    uint64_t s = align_down(addr, hp), e = align_up(end, hp);
    int prot = prot_of(vm, perm);
    bool watched = (prot & PROT_WRITE) && rl_cw_host_masked(vm, s, e - s);
    for (uint64_t p = s; p < e;) {
        uint64_t next = p + hp;
        int access;
        if (keep_linked && (perm & RL_VM_X)) {
            const rl_vm_block *b = &vm->blocks[find(vm, p)];
            next = b->addr + b->size < end ? b->addr + b->size : end;
            access = b->linked_exec ? exec_prot() : prot;
        } else if (p < addr || next > end) {
            access = code_mask(vm, p, next, replacement_prot(vm, p, addr, end, perm));
        } else if (watched) {
            access = code_mask(vm, p, next, prot);
        } else {
            next = align_down(end, hp);
            access = prot;
        }
        if (host_protect(vm, p, next - p, access)) {
            for (uint64_t q = s; q < next; q += hp)
                host_protect(vm, q, hp, page_prot(vm, q));
            return -1;
        }
        p = next;
    }
    return 0;
}

static int discard(rl_vm *vm, uint64_t addr, uint64_t size)
{
    uint64_t hp = vm->host_page;
    uint64_t in_s = align_up(addr, hp), in_e = align_down(addr + size, hp);
    if (in_s < in_e) {
        if (os_decommit(vm->base + in_s, in_e - in_s) != 0) {
            rl_log(RL_LOG_ERROR, "vm", "release 0x%llx failed: %s", (unsigned long long)in_s, os_error());
            return -1;
        }
    }
    uint64_t edges[2][2] = { { addr, in_s < in_e ? in_s : addr + size }, { in_e > in_s ? in_e : addr + size, addr + size } };
    for (int k = 0; k < 2; k++) {
        uint64_t a = edges[k][0], b = edges[k][1];
        if (a >= b)
            continue;
        for (uint64_t p = align_down(a, hp); p < b; p += hp) {
            uint64_t zs = p > a ? p : a, ze = p + hp < b ? p + hp : b;
            int prot = page_prot(vm, p);
            if (!(prot & PROT_WRITE) && host_protect(vm, p, hp, PROT_READ | PROT_WRITE))
                return -1;
            memset(vm->base + zs, 0, ze - zs);
            if (!(prot & PROT_WRITE) && host_protect(vm, p, hp, prot))
                return -1;
        }
    }
    return 0;
}

/** @brief Guards every vm's changes ring; held only for a few stores or a scan of the ring. */
static pthread_mutex_t g_changes_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief Bytes of one region of the map-change stamps (RELIFT_VM_REGION_CHANGES). */
#define REGION_SHIFT 21
/**
 * @brief RELIFT_VM_REGION_CHANGES=1 (read when a space is made): each space also keeps, per 2 MiB region, the map_gen
 * of the last change that touched it, so a range asked about past the changes ring is changed only when a change
 * touched one of its regions, not always. Kept beside rl_vm, by its address, so the struct lifted code sees is the
 * same; at most REGION_SPACES spaces at once have them.
 */
#define REGION_SPACES 8
static struct {
    const rl_vm *vm;
    uint64_t *gen;
    uint64_t n;
    /** @brief map_gen when the stamps were made: they cannot tell of a change before it. */
    uint64_t since;
} g_regions[REGION_SPACES];

/**
 * @brief The region stamps of vm that can tell of changes after gen (UINT64_MAX: any, to write them), or NULL
 * (g_changes_lock held).
 */
static uint64_t *regions_of(const rl_vm *vm, uint64_t gen, uint64_t *n)
{
    for (uint32_t i = 0; i < REGION_SPACES; i++)
        if (g_regions[i].vm == vm) {
            *n = g_regions[i].n;
            return gen >= g_regions[i].since ? g_regions[i].gen : NULL;
        }
    return NULL;
}

/** @brief Makes vm's region stamps, from now on (none when made already or memory is out). */
static void regions_start(const rl_vm *vm)
{
    uint64_t n = (vm->size + (1ull << REGION_SHIFT) - 1) >> REGION_SHIFT;
    uint64_t *gen = calloc(n, sizeof *gen);
    if (!gen)
        return;
    pthread_mutex_lock(&g_changes_lock);
    bool have = false;
    for (uint32_t i = 0; i < REGION_SPACES && !have; i++)
        have = g_regions[i].vm == vm;
    for (uint32_t i = 0; i < REGION_SPACES && !have; i++)
        if (!g_regions[i].vm) {
            g_regions[i].vm = vm;
            g_regions[i].gen = gen;
            g_regions[i].n = n;
            g_regions[i].since = __atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE);
            gen = NULL;
            break;
        }
    pthread_mutex_unlock(&g_changes_lock);
    free(gen);
}

static void regions_make(const rl_vm *vm)
{
    const char *e = getenv("RELIFT_VM_REGION_CHANGES");
    if (!e || !*e || !strcmp(e, "0"))
        return;
    regions_start(vm);
}

void rl_vm_region_changes_on(rl_vm *vm) { regions_start(vm); }

static void regions_free(const rl_vm *vm)
{
    uint64_t *gen = NULL;
    pthread_mutex_lock(&g_changes_lock);
    for (uint32_t i = 0; i < REGION_SPACES; i++)
        if (g_regions[i].vm == vm) {
            gen = g_regions[i].gen;
            memset(&g_regions[i], 0, sizeof g_regions[i]);
        }
    pthread_mutex_unlock(&g_changes_lock);
    free(gen);
}

/** @brief Counts a map change (map_gen) and keeps its range in the changes ring and the region stamps. */
static void note_change(rl_vm *vm, uint64_t addr, uint64_t size)
{
    pthread_mutex_lock(&g_changes_lock);
    uint64_t gen = __atomic_load_n(&vm->map_gen, __ATOMIC_RELAXED) + 1;
    vm->changes[gen % RL_VM_CHANGES] = (rl_vm_change){ gen, addr, size };
    uint64_t n;
    uint64_t *r = regions_of(vm, UINT64_MAX, &n);
    if (r && size)
        for (uint64_t k = addr >> REGION_SHIFT; k < n && k <= (addr + size - 1) >> REGION_SHIFT; k++)
            r[k] = gen;
    __atomic_store_n(&vm->map_gen, gen, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_changes_lock);
}

static bool vm_changed_since_c(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size)
{
    uint64_t now;
    return vm_changed_since_at_c(vm, gen, addr, size, &now);
}

static bool vm_changed_since_at_c(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size, uint64_t *at)
{
    vm_lock(vm);
    pthread_mutex_lock(&g_changes_lock);
    uint64_t now = __atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE);
    *at = now;
    bool hit = now - gen > RL_VM_CHANGES;
    uint64_t n;
    uint64_t *r = hit ? regions_of(vm, gen, &n) : NULL;
    if (r) {
        hit = false;
        for (uint64_t k = addr >> REGION_SHIFT; !hit && size && k <= (addr + size - 1) >> REGION_SHIFT; k++)
            hit = k >= n || r[k] > gen;
        pthread_mutex_unlock(&g_changes_lock);
        vm_unlock(vm);
        return hit;
    }
    for (uint64_t g = gen + 1; !hit && g <= now; g++) {
        const rl_vm_change *k = &vm->changes[g % RL_VM_CHANGES];
        hit = k->gen != g || (k->addr < addr + size && addr < k->addr + k->size);
    }
    pthread_mutex_unlock(&g_changes_lock);
    vm_unlock(vm);
    return hit;
}

static bool vm_changes_since_c(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size, uint64_t *at,
                         void (*each)(void *user, uint64_t addr, uint64_t size), void *user)
{
    vm_lock(vm);
    pthread_mutex_lock(&g_changes_lock);
    uint64_t now = __atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE), end = addr + size;
    *at = now;
    bool told = true;
    if (now - gen > RL_VM_CHANGES) {
        uint64_t n;
        uint64_t *r = regions_of(vm, gen, &n);
        told = r != NULL;
        for (uint64_t k = addr >> REGION_SHIFT; r && size && k <= (end - 1) >> REGION_SHIFT; k++) {
            if (k < n && r[k] <= gen)
                continue;
            uint64_t a = k << REGION_SHIFT, b = a + (1ull << REGION_SHIFT);
            each(user, a > addr ? a : addr, (b < end ? b : end) - (a > addr ? a : addr));
        }
        pthread_mutex_unlock(&g_changes_lock);
        vm_unlock(vm);
        return told;
    }
    for (uint64_t g = gen + 1; g <= now; g++) {
        const rl_vm_change *k = &vm->changes[g % RL_VM_CHANGES];
        if (k->gen != g) {
            told = false;
            break;
        }
        uint64_t a = k->addr > addr ? k->addr : addr, b = k->addr + k->size < end ? k->addr + k->size : end;
        if (a < b)
            each(user, a, b - a);
    }
    pthread_mutex_unlock(&g_changes_lock);
    vm_unlock(vm);
    return told;
}

static bool linked_write_forbidden(const rl_vm *vm, uint64_t dst, uint64_t size);

/** @brief rl_vm_set with the lock held. */
static int set_locked(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content)
{
    if (reserve(vm, 2))
        return -1;
    bool linked = linked_write_forbidden(vm, addr, size);
    bool keep_linked = linked && content == RL_VM_KEEP;
    if (keep_linked && (perm & RL_VM_W))
        return -1;
    if (content != RL_VM_KEEP)
        rl_cw_written(addr, size);
    if (content == RL_VM_DISCARD || (linked && content == RL_VM_FRESH)) {
        if (discard(vm, addr, size))
            return -1;
        if (linked) {
            uint32_t first = split(vm, addr), end = split(vm, addr + size);
            for (uint32_t i = first; i < end; i++)
                vm->blocks[i].linked_exec = 0;
        }
    }
    if (apply_range(vm, addr, size, perm, keep_linked))
        return -1;
    if (content == RL_VM_DISCARD)
        rl_dirty_mark_vm(vm, addr, size);
    uint32_t first = split(vm, addr), end = split(vm, addr + size);
    uint32_t out = first;
    if (!keep_linked) {
        vm->blocks[out++] = (rl_vm_block){ addr, size, tag, perm, 0 };
    } else {
        for (uint32_t i = first; i < end; i++) {
            rl_vm_block b = vm->blocks[i];
            b.tag = tag;
            b.perm = perm;
            if (out > first && same(&vm->blocks[out - 1], &b))
                vm->blocks[out - 1].size += b.size;
            else
                vm->blocks[out++] = b;
        }
    }
    if (out < end) {
        memmove(&vm->blocks[out], &vm->blocks[end], (vm->count - end) * sizeof(rl_vm_block));
        vm->count -= end - out;
    }
    if (out > first + 1)
        merge_around(vm, out - 1);
    merge_around(vm, first);
    return 0;
}

static int vm_set_c(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content)
{
    if ((addr | size) & (vm->guest_page - 1) || size == 0 || !c_contains(vm, addr, size))
        return -1;
    void (*hook)(uint64_t, uint64_t, bool) = __atomic_load_n(&vm->release_hook, __ATOMIC_ACQUIRE);
    if (hook && (content == RL_VM_DISCARD || (content == RL_VM_KEEP && !(perm & RL_VM_W))))
        hook(g_of(vm, addr), size, content == RL_VM_KEEP);
    const rl_vm_change_hook *h = change_begin(vm, addr, size, content);
    vm_lock(vm);
    int rc = set_locked(vm, addr, size, perm, tag, content);
    if (!rc)
        note_change(vm, addr, size);
    vm_unlock(vm);
    change_end(h);
    return rc;
}

static rl_vm_block vm_query_c(const rl_vm *vm, uint64_t addr)
{
    vm_lock(vm);
    rl_vm_block b = vm->blocks[find(vm, addr)];
    vm_unlock(vm);
    return b;
}

static bool vm_uniform_c(const rl_vm *vm, uint64_t addr, uint64_t size, rl_vm_block *out)
{
    if (!c_contains(vm, addr, size) || size == 0)
        return false;
    rl_vm_block b = vm_query_c(vm, addr);
    if (out)
        *out = b;
    return addr + size <= b.addr + b.size;
}

/** @brief Keeps writable pages and native code reads at their current host protection. */
static bool keep_page(int prot, int need)
{
    const int rw = PROT_READ | PROT_WRITE, rx = exec_prot();
    return (prot & rw) == rw || (rx && (prot & rx) == rx && !(need & PROT_WRITE));
}

static int unlock_range(rl_vm *vm, uint64_t addr, uint64_t size, int need)
{
    int rc = 0;
    uint64_t hp = vm->host_page;
    for (uint64_t p = align_down(addr, hp); p < addr + size; p += hp) {
        int prot = page_prot(vm, p);
        if (!keep_page(prot, need) &&
            host_protect(vm, p, hp, PROT_READ | PROT_WRITE))
            rc = -1;
    }
    return rc;
}

static int relock_range(rl_vm *vm, uint64_t addr, uint64_t size, int need)
{
    int rc = 0;
    uint64_t hp = vm->host_page;
    for (uint64_t p = align_down(addr, hp); p < addr + size; p += hp) {
        int prot = page_prot(vm, p);
        if (!keep_page(prot, need)) {
            if (host_protect(vm, p, hp, prot))
                rc = -1;
            if (exec_prot() && (prot & exec_prot()) == exec_prot())
                code_written((char *)vm->base + p, (char *)vm->base + p + hp);
        }
    }
    return rc;
}

static bool linked_write_forbidden(const rl_vm *vm, uint64_t dst, uint64_t size)
{
    if (vm->linked_only)
        for (uint32_t i = find(vm, dst); i < vm->count && vm->blocks[i].addr < dst + size; i++)
            if (vm->blocks[i].linked_exec)
                return true;
    return false;
}

static int unlock_write_range(rl_vm *vm, uint64_t addr, uint64_t size)
{
    int rc = 0;
    const uint64_t hp = vm->host_page;
    rl_cw_written(addr, size);
    for (uint64_t page = align_down(addr, hp); page < addr + size; page += hp) {
        const int rw = PROT_READ | PROT_WRITE;
        if ((rl_cw_host_code_guarded(vm, page, hp) || !keep_page(page_prot(vm, page), rw)) &&
            host_protect(vm, page, hp, rw))
            rc = -1;
    }
    return rc;
}

static void vm_kernel_copy_c(rl_vm *vm, uint64_t dst, uint64_t src, uint64_t size)
{
    if (!size)
        return;
    const rl_vm_change_hook *hs = change_begin(vm, src, size, RL_VM_KEEP);
    const rl_vm_change_hook *hd = change_begin(vm, dst, size, RL_VM_KEEP);
    rl_cw_guard();
    vm_lock(vm);
    if (linked_write_forbidden(vm, dst, size)) {
        vm_unlock(vm);
        rl_cw_unguard();
        change_end(hd);
        change_end(hs);
        rl_stop("vm-linked-write", "kernel copy into linked text at 0x%llx", (unsigned long long)g_of(vm, dst));
    }
    if (!unlock_range(vm, src, size, PROT_READ) && !unlock_write_range(vm, dst, size)) {
        memmove(vm->base + dst, vm->base + src, size);
        rl_dirty_mark_vm(vm, dst, size);
    }
    relock_range(vm, src, size, PROT_READ);
    relock_range(vm, dst, size, PROT_READ | PROT_WRITE);
    vm_unlock(vm);
    rl_cw_unguard();
    change_end(hd);
    change_end(hs);
}

static int vm_kernel_write_c(rl_vm *vm, uint64_t dst, const void *src, uint64_t size, bool checked)
{
    if (!size)
        return 0;
    const rl_vm_change_hook *h = change_begin(vm, dst, size, RL_VM_KEEP);
    rl_cw_guard();
    vm_lock(vm);
    if (linked_write_forbidden(vm, dst, size)) {
        vm_unlock(vm);
        rl_cw_unguard();
        change_end(h);
        unsigned long long addr = g_of(vm, dst);
        if (!checked)
            rl_stop("vm-linked-write", "kernel write into linked text at 0x%llx", addr);
        rl_log(RL_LOG_ERROR, "vm-linked-write", "refused kernel write into linked text at 0x%llx", addr);
        return -1;
    }
    int rc = unlock_write_range(vm, dst, size);
    if (!rc) {
        memcpy(vm->base + dst, src, size);
        rl_dirty_mark_vm(vm, dst, size);
    }
    if (relock_range(vm, dst, size, PROT_READ | PROT_WRITE))
        rc = -1;
    vm_unlock(vm);
    rl_cw_unguard();
    change_end(h);
    return rc;
}

typedef struct vm_delta_page {
    size_t offset, size;
    const rl_vm_change_hook *hook;
} vm_delta_page;

#define DELTA_CAS(T)                                                                                                  \
    do {                                                                                                              \
        T old, next, mask;                                                                                            \
        memcpy(&old, before, sizeof old);                                                                             \
        memcpy(&next, after, sizeof next);                                                                             \
        if (old == next)                                                                                              \
            return true;                                                                                              \
        uint8_t bytes[sizeof(T)];                                                                                     \
        for (size_t i = 0; i < sizeof bytes; ++i)                                                                      \
            bytes[i] = before[i] != after[i] ? UINT8_MAX : 0;                                                          \
        memcpy(&mask, bytes, sizeof mask);                                                                           \
        T *word = (T *)dst;                                                                                           \
        T current = __atomic_load_n(word, __ATOMIC_RELAXED);                                                          \
        for (unsigned retry = 0; retry < 64; ++retry) {                                                                \
            T merged = (T)((current & ~mask) | (next & mask));                                                        \
            if (__atomic_compare_exchange_n(word, &current, merged, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED))        \
                return true;                                                                                          \
        }                                                                                                             \
        return false;                                                                                                 \
    } while (0)

static bool delta_store(uint8_t *dst, const uint8_t *before, const uint8_t *after, size_t size)
{
    if (size == 8)
        DELTA_CAS(uint64_t);
    if (size == 4)
        DELTA_CAS(uint32_t);
    if (size == 2)
        DELTA_CAS(uint16_t);
    DELTA_CAS(uint8_t);
}

#undef DELTA_CAS

static const char *delta_check(const rl_vm *vm, uint64_t addr)
{
    const uint64_t hp = vm->host_page, page = align_down(addr, hp);
    if (linked_write_forbidden(vm, page, hp))
        return "vm-delta-linked-write";
    if (rl_cw_host_code_guarded(vm, page, hp))
        return "vm-delta-code-watch";
    const rl_vm_block *block = &vm->blocks[find(vm, addr)];
    if ((block->perm & RL_VM_RW) != RL_VM_RW ||
        !keep_page(page_prot(vm, page), PROT_READ | PROT_WRITE))
        return "vm-delta-not-writable";
    return NULL;
}

static const char *vm_kernel_delta_c(rl_vm *vm, uint64_t dst, const uint8_t *before, const uint8_t *after, size_t size,
                                     rl_vm_delta_store store)
{
    vm_delta_page local[16], *pages = local;
    const char *error = NULL;
    size_t count = 0;
    uint64_t step = vm->guest_page < vm->host_page ? vm->guest_page : vm->host_page;
    if (vm->dirty && step > (1u << RL_DIRTY_SHIFT))
        step = 1u << RL_DIRTY_SHIFT;
    for (size_t off = 0; off < size;) {
        size_t len = step - ((dst + off) & (step - 1));
        if (len > size - off)
            len = size - off;
        if (memcmp(before + off, after + off, len)) {
            if (count == sizeof local / sizeof *local && pages == local) {
                size_t cap = (size - 1) / step + 2;
                pages = cap <= SIZE_MAX / sizeof *pages ? malloc(cap * sizeof *pages) : NULL;
                if (!pages)
                    return "vm-delta-allocation";
                memcpy(pages, local, sizeof local);
            }
            pages[count++] = (vm_delta_page){ off, len, NULL };
        }
        off += len;
    }
    if (!count)
        return NULL;
    for (size_t i = 0; i < count; ++i)
        pages[i].hook = change_begin(vm, dst + pages[i].offset, pages[i].size, RL_VM_KEEP);
    rl_cw_guard();
    vm_lock(vm);
    for (size_t i = 0; i < count; ++i) {
        error = delta_check(vm, dst + pages[i].offset);
        if (error)
            goto done;
    }
    for (size_t i = 0; i < count; ++i) {
        const size_t begin = pages[i].offset, end = begin + pages[i].size;
        if (store) {
            store(vm->base + dst + begin, before + begin, after + begin, pages[i].size);
            rl_dirty_mark_vm(vm, dst + begin, pages[i].size);
            continue;
        }
        bool stored = false;
        for (size_t off = begin; off < end;) {
            size_t n = 8;
            while (((dst + off) & (n - 1)) || n > end - off)
                n /= 2;
            if (memcmp(before + off, after + off, n)) {
                if (!delta_store(vm->base + dst + off, before + off, after + off, n)) {
                    error = "vm-delta-contention";
                    break;
                }
                stored = true;
            }
            off += n;
        }
        if (stored)
            rl_dirty_mark_vm(vm, dst + begin, pages[i].size);
        if (error)
            break;
    }
done:
    vm_unlock(vm);
    rl_cw_unguard();
    for (size_t i = count; i > 0; --i)
        change_end(pages[i - 1].hook);
    if (pages != local)
        free(pages);
    return error;
}

static int vm_kernel_read_c(rl_vm *vm, void *dst, uint64_t src, uint64_t size)
{
    if (!size)
        return 0;
    const rl_vm_change_hook *h = change_begin(vm, src, size, RL_VM_KEEP);
    vm_lock(vm);
    int rc = unlock_range(vm, src, size, PROT_READ);
    if (!rc)
        memcpy(dst, vm->base + src, size);
    if (relock_range(vm, src, size, PROT_READ))
        rc = -1;
    vm_unlock(vm);
    change_end(h);
    return rc;
}

#if defined(_WIN32)
int rl_shm_create(rl_shm *s, uint64_t size)
{
    uint64_t page = rl_os_page_size();
    memset(s, 0, sizeof *s);
    s->fd = -1;
    size = align_up(size ? size : 1, page < 0x4000 ? 0x4000 : page);
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, (DWORD)(size >> 32), (DWORD)size, NULL);
    if (!h)
        return -1;
    void *p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!p) {
        CloseHandle(h);
        return -1;
    }
    s->handle = h;
    s->host = p;
    s->size = size;
    return 0;
}

void rl_shm_destroy(rl_shm *s)
{
    if (s->host)
        UnmapViewOfFile(s->host);
    if (s->handle)
        CloseHandle((HANDLE)s->handle);
    memset(s, 0, sizeof *s);
    s->fd = -1;
}

static int vm_map_shm_c(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s, uint64_t off)
{
    if (!size || ((addr | size | off) & (vm->host_page - 1)) || !s || !s->handle ||
        off > s->size || size > s->size - off || !c_contains(vm, addr, size))
        return -1;
    const rl_vm_change_hook *h = change_begin(vm, addr, size, RL_VM_DISCARD);
    vm_lock(vm);
    int rc = os_map_shm(vm, addr, size, s, off);
    if (!rc) {
        rl_dirty_mark_vm(vm, addr, size);
        note_change(vm, addr, size);
    }
    vm_unlock(vm);
    change_end(h);
    if (rc == VM_SHM_ROLLBACK_FAILED) {
        rl_log(RL_LOG_ERROR, "vm", "cannot restore guest mapping after shared remap at 0x%llx (%llu bytes)",
               (unsigned long long)addr, (unsigned long long)size);
        rl_stop("vm", "cannot restore guest mapping after shared remap at 0x%llx (%llu bytes)",
                (unsigned long long)addr, (unsigned long long)size);
    }
    return rc;
}
#elif defined(__APPLE__)
int rl_shm_create(rl_shm *s, uint64_t size)
{
    uint64_t page = rl_os_page_size();
    memset(s, 0, sizeof *s);
    s->fd = -1;
    size = align_up(size ? size : 1, page < 0x4000 ? 0x4000 : page);
    vm_address_t at = 0;
    if (vm_allocate(mach_task_self(), &at, (vm_size_t)size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
        return -1;
    memory_object_size_t got = size;
    mach_port_t entry = MACH_PORT_NULL;
    kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &got, (memory_object_offset_t)at,
                                                 VM_PROT_READ | VM_PROT_WRITE | MAP_MEM_VM_SHARE, &entry, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS || got < size) {
        if (kr == KERN_SUCCESS)
            mach_port_deallocate(mach_task_self(), entry);
        vm_deallocate(mach_task_self(), at, (vm_size_t)size);
        return -1;
    }
    s->handle = (void *)(uintptr_t)entry;
    s->host = (uint8_t *)(uintptr_t)at;
    s->size = size;
    return 0;
}

void rl_shm_destroy(rl_shm *s)
{
    if (s->host)
        vm_deallocate(mach_task_self(), (vm_address_t)(uintptr_t)s->host, (vm_size_t)s->size);
    if (s->handle)
        mach_port_deallocate(mach_task_self(), (mach_port_t)(uintptr_t)s->handle);
    memset(s, 0, sizeof *s);
    s->fd = -1;
}

static int os_map_shm(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s, uint64_t off)
{
    vm_address_t at = (vm_address_t)(uintptr_t)(vm->base + addr);
    kern_return_t kr = vm_map(mach_task_self(), &at, (vm_size_t)size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                              (mach_port_t)(uintptr_t)s->handle, (vm_offset_t)off, FALSE, VM_PROT_NONE, VM_PROT_READ | VM_PROT_WRITE,
                              VM_INHERIT_NONE);
    return kr == KERN_SUCCESS ? 0 : -1;
}
#else
#if defined(__linux__)
int rl_shm_sparse_extend(rl_shm *s, uint64_t size)
{
    if (s->host || size > INT64_MAX || (uint64_t)(off_t)size != size)
        return -1;
    if (s->fd < 0) {
        s->fd = memfd_create("relift-shm-sparse", MFD_CLOEXEC);
        if (s->fd < 0)
            return -1;
    }
    if (size <= s->size)
        return 0;
    if (ftruncate(s->fd, (off_t)size))
        return -1;
    s->size = size;
    return 0;
}

int rl_shm_sparse_discard(rl_shm *s, uint64_t off, uint64_t size)
{
    if (s->fd < 0 || s->host || off > s->size || size > s->size - off ||
        ((off | size) & (rl_os_page_size() - 1)))
        return -1;
    int rc;
    do {
        rc = fallocate(s->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)off, (off_t)size);
    } while (rc && errno == EINTR);
    return rc;
}
#endif

int rl_shm_create(rl_shm *s, uint64_t size)
{
    static unsigned serial;
    uint64_t page = rl_os_page_size();
    memset(s, 0, sizeof *s);
    s->fd = -1;
    size = align_up(size ? size : 1, page < 0x4000 ? 0x4000 : page);
#if defined(__linux__) || defined(__ANDROID__)
    s->fd = memfd_create("relift-shm", MFD_CLOEXEC);
#else
    for (int tries = 0; tries < 16 && s->fd < 0; tries++) {
        char name[64];
        snprintf(name, sizeof name, "/relift-%d-%u", (int)getpid(), __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED));
        s->fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (s->fd >= 0)
            shm_unlink(name);
    }
#endif
    (void)serial;
    if (s->fd < 0)
        return -1;
    if (ftruncate(s->fd, (off_t)size) != 0) {
        close(s->fd);
        s->fd = -1;
        return -1;
    }
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0);
    if (p == MAP_FAILED) {
        close(s->fd);
        s->fd = -1;
        return -1;
    }
    s->host = p;
    s->size = size;
    return 0;
}

void rl_shm_destroy(rl_shm *s)
{
    if (s->host)
        munmap(s->host, s->size);
    if (s->fd >= 0)
        close(s->fd);
    memset(s, 0, sizeof *s);
    s->fd = -1;
}

static int os_map_shm(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s, uint64_t off)
{
    void *p = mmap(vm->base + addr, size, PROT_NONE, MAP_SHARED | MAP_FIXED, s->fd, (off_t)off);
    return p == MAP_FAILED ? -1 : 0;
}
#endif

#if !defined(_WIN32)
static int vm_map_shm_c(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s, uint64_t off)
{
    if (!size || ((addr | size | off) & (vm->host_page - 1)) || !s ||
        off > s->size || size > s->size - off || !c_contains(vm, addr, size))
        return -1;
    const rl_vm_change_hook *h = change_begin(vm, addr, size, RL_VM_DISCARD);
    vm_lock(vm);
    int rc = os_map_shm(vm, addr, size, s, off);
    if (!rc) {
        rl_dirty_mark_vm(vm, addr, size);
        note_change(vm, addr, size);
    }
    vm_unlock(vm);
    change_end(h);
    return rc;
}

#endif

#if defined(_WIN32)
static int vm_map_file_c(rl_vm *vm, uint64_t addr, uint64_t size, int fd, uint64_t off, bool shared)
{
    if (!size || ((addr | size | off) & (vm->host_page - 1)) || !c_contains(vm, addr, size))
        return -1;
    const rl_vm_change_hook *h = change_begin(vm, addr, size, RL_VM_DISCARD);
    vm_lock(vm);
    int rc = os_map_file(vm, addr, size, fd, off, shared);
    if (!rc)
        note_change(vm, addr, size);
    vm_unlock(vm);
    change_end(h);
    if (rc == VM_SHM_ROLLBACK_FAILED) {
        rl_log(RL_LOG_ERROR, "vm", "cannot restore guest mapping after file remap at 0x%llx (%llu bytes)",
               (unsigned long long)addr, (unsigned long long)size);
        rl_stop("vm", "cannot restore guest mapping after file remap at 0x%llx (%llu bytes)", (unsigned long long)addr,
                (unsigned long long)size);
    }
    return rc ? -1 : 0;
}
#else
static int vm_map_file_c(rl_vm *vm, uint64_t addr, uint64_t size, int fd, uint64_t off, bool shared)
{
    if (!size || ((addr | size | off) & (vm->host_page - 1)) || !c_contains(vm, addr, size))
        return -1;
    const rl_vm_change_hook *h = change_begin(vm, addr, size, RL_VM_DISCARD);
    vm_lock(vm);
    int flags = (shared ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED;
    void *p = mmap(vm->base + addr, size, PROT_NONE, flags, fd, (off_t)off);
    if (p != MAP_FAILED)
        note_change(vm, addr, size);
    vm_unlock(vm);
    change_end(h);
    return p == MAP_FAILED ? -1 : 0;
}
#endif

/** @brief rl_vm_in for the wrappers below: a range outside the space (or a slot never mapped) is refused. */
#define SLOT_IN(addr, size, c, fail)                                                                                        \
    uint64_t c;                                                                                                        \
    if (!rl_vm_in(vm, addr, size, &c))                                                                                 \
        return fail

/** @brief A block's guest address from its compact one, clipped to the slot that holds addr. */
static rl_vm_block block_out(const rl_vm *vm, rl_vm_block b, uint64_t c)
{
    if (!vm->slot)
        return b;
    const uint64_t span = 1ull << RL_SLOT_SHIFT, lo = c & ~(span - 1), hi = lo + span;
    uint64_t s = b.addr < lo ? lo : b.addr, e = b.addr + b.size > hi ? hi : b.addr + b.size;
    bool guard;
    b.addr = rl_vm_out(vm, s, &guard);
    b.size = e - s;
    return b;
}

int rl_vm_set(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content)
{
    SLOT_IN(addr, size, c, -1);
    return vm_set_c(vm, c, size, perm, tag, content);
}

bool rl_vm_changed_since(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size)
{
    SLOT_IN(addr, size, c, true);
    return vm_changed_since_c(vm, gen, c, size);
}

bool rl_vm_changed_since_at(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size, uint64_t *at)
{
    SLOT_IN(addr, size, c, (*at = __atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE), true));
    return vm_changed_since_at_c(vm, gen, c, size, at);
}

/** @brief Hands a change range back to the caller of rl_vm_changes_since in guest addresses. */
typedef struct out_each {
    const rl_vm *vm;
    void (*each)(void *user, uint64_t addr, uint64_t size);
    void *user;
} out_each;

static void each_out(void *user, uint64_t addr, uint64_t size)
{
    const out_each *o = user;
    bool guard;
    o->each(o->user, rl_vm_out(o->vm, addr, &guard), size);
}

bool rl_vm_changes_since(rl_vm *vm, uint64_t gen, uint64_t addr, uint64_t size, uint64_t *at,
                         void (*each)(void *user, uint64_t addr, uint64_t size), void *user)
{
    SLOT_IN(addr, size, c, (*at = __atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE), false));
    if (!vm->slot)
        return vm_changes_since_c(vm, gen, c, size, at, each, user);
    out_each o = { vm, each, user };
    return vm_changes_since_c(vm, gen, c, size, at, each_out, &o);
}

rl_vm_block rl_vm_query(const rl_vm *vm, uint64_t addr)
{
    uint64_t c;
    if (!rl_vm_in(vm, addr, 1, &c))
        return (rl_vm_block){ addr & ~(vm->guest_page - 1), vm->guest_page, 0, RL_VM_NONE, 0 };
    return block_out(vm, vm_query_c(vm, c), c);
}

bool rl_vm_uniform(const rl_vm *vm, uint64_t addr, uint64_t size, rl_vm_block *out)
{
    SLOT_IN(addr, size, c, false);
    bool u = vm_uniform_c(vm, c, size, out);
    if (u && out)
        *out = block_out(vm, *out, c);
    return u;
}

bool rl_vm_host_writable(const rl_vm *vm, uint64_t addr)
{
    SLOT_IN(addr, 1, c, false);
    return vm_host_writable_c(vm, c);
}

int rl_vm_host_prot(const rl_vm *vm, uint64_t addr)
{
    SLOT_IN(addr, 1, c, PROT_NONE);
    return vm_host_prot_c(vm, c);
}

int rl_vm_host_access(rl_vm *vm, uint64_t addr, uint64_t size, bool access)
{
    SLOT_IN(addr, size, c, -1);
    return vm_host_access_c(vm, c, size, access);
}

int rl_vm_host_watch(rl_vm *vm, uint64_t addr, uint64_t size, bool watch)
{
    SLOT_IN(addr, size, c, -1);
    return vm_host_watch_c(vm, c, size, watch);
}

bool rl_vm_guest_writes(const rl_vm *vm, uint64_t addr)
{
    SLOT_IN(addr, 1, c, false);
    return vm_guest_writes_c(vm, c);
}

int rl_vm_host_reapply(rl_vm *vm, uint64_t addr, uint64_t size)
{
    SLOT_IN(addr, size, c, -1);
    return vm_host_reapply_c(vm, c, size);
}

void rl_vm_resolve(rl_vm *vm, uint64_t addr, uint64_t size)
{
    SLOT_IN(addr, size, c, );
    vm_resolve_c(vm, c, size);
}

void rl_vm_kernel_copy(rl_vm *vm, uint64_t dst, uint64_t src, uint64_t size)
{
    SLOT_IN(dst, size, d, );
    SLOT_IN(src, size, s, );
    vm_kernel_copy_c(vm, d, s, size);
}

void rl_vm_kernel_write(rl_vm *vm, uint64_t dst, const void *src, uint64_t size)
{
    SLOT_IN(dst, size, d, );
    (void)vm_kernel_write_c(vm, d, src, size, false);
}

int rl_vm_kernel_write_checked(rl_vm *vm, uint64_t dst, const void *src, uint64_t size)
{
    SLOT_IN(dst, size, d, -1);
    return vm_kernel_write_c(vm, d, src, size, true);
}

const char *rl_vm_kernel_delta_checked(rl_vm *vm, uint64_t dst, const void *before, const void *after, size_t size)
{
    return rl_vm_kernel_delta_apply_checked(vm, dst, before, after, size, NULL);
}

const char *rl_vm_kernel_delta_apply_checked(rl_vm *vm, uint64_t dst, const void *before, const void *after, size_t size,
                                             rl_vm_delta_store store)
{
    if (!size)
        return NULL;
    SLOT_IN(dst, size, d, "vm-delta-outside-space");
    return vm_kernel_delta_c(vm, d, before, after, size, store);
}

void rl_vm_kernel_read(rl_vm *vm, void *dst, uint64_t src, uint64_t size)
{
    (void)rl_vm_kernel_read_checked(vm, dst, src, size);
}

int rl_vm_kernel_read_checked(rl_vm *vm, void *dst, uint64_t src, uint64_t size)
{
    SLOT_IN(src, size, s, -1);
    return vm_kernel_read_c(vm, dst, s, size);
}

int rl_vm_map_shm(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *sh)
{
    return rl_vm_map_shm_range(vm, addr, size, sh, 0);
}

int rl_vm_map_shm_range(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *sh, uint64_t off)
{
    SLOT_IN(addr, size, c, -1);
    return vm_map_shm_c(vm, c, size, sh, off);
}

int rl_vm_map_fd(rl_vm *vm, uint64_t addr, uint64_t size, int fd, uint64_t off)
{
    SLOT_IN(addr, size, c, -1);
    return vm_map_file_c(vm, c, size, fd, off, true);
}

int rl_vm_map_file(rl_vm *vm, uint64_t addr, uint64_t size, int fd, uint64_t off)
{
    SLOT_IN(addr, size, c, -1);
    return vm_map_file_c(vm, c, size, fd, off, false);
}