/**
 * @file codewatch.c
 * @brief Code written at run time (docs/abi.md section 6.1): the code page
 * table, write detection on executable guest pages and invalidation.
 *
 * One entry per guest page in chunks of CHUNK_PAGES pages, allocated the first
 * time a page of the chunk is registered, so the fault hook only reads memory
 * that already exists and takes no lock. A page is FILE (bytes the build
 * lifted, pristine until written) or RUN (any other executable page). A
 * watched page has no host write access whatever the guest map says (vm.c asks
 * rl_cw_host_masked); the first write to it faults into the hook here, which
 * bumps the page's generation, clears pristine, empties the dispatch slots of a
 * FILE page and gives the host page its write access back, so the store retries.
 *
 * Host protection is only ever set from the policy under the space's lock
 * (rl_vm_host_reapply), never to a fixed value, so a watch that races the
 * hook's unwatch leaves the host page as the flags say after the last of them.
 * rl_vm_host_watch and rl_vm_host_access set fixed values and must not be used
 * on code pages.
 */
#include "core.h"
#include "crash.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#define CHUNK_PAGES 1024u

/** @brief Entry flag: the page holds code the build lifted. */
#define E_FILE 1u
/** @brief Entry flag: the page is executable code that was not lifted. */
#define E_RUN 2u
/** @brief Entry flag: a FILE page whose bytes are still the lifted ones. */
#define E_PRISTINE 4u
/** @brief Entry flag: the host page has no write access because of this page. */
#define E_WATCHED 8u
/** @brief Entry flag: a FILE page whose lifted code ended because a function across it was written elsewhere. */
#define E_SPILL 16u

typedef struct cw_chunk {
    uint32_t gen[CHUNK_PAGES];
    uint8_t flags[CHUNK_PAGES];
    uint16_t faults[CHUNK_PAGES];
    /** @brief One more than the generation at the last compare that found other bytes; 0 when none. */
    uint32_t tried[CHUNK_PAGES];
} cw_chunk;

static rl_vm *g_vm;
static uint8_t *g_base;
static cw_chunk **g_chunks;
static uint64_t g_nchunks;
static uint64_t g_page_shift;
static uint64_t g_watched;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_cw_stats g_stats;
static rl_cw_verify_fn *g_verify;
uint32_t rl_code_rewritten;
#if !defined(_WIN32)
/** @brief RELIFT_SELF_WRITE_LOG, open for appending, or -1. */
static int g_self_log = -1;
#endif
/** @brief The last lifted function found writing its own code: its guest entry, and the store's guest address. */
static uint64_t g_self_fn, g_self_at;

static unsigned log2u(uint64_t v)
{
    unsigned s = 0;
    while ((1ull << s) < v)
        s++;
    return s;
}

static int install_watch(void)
{
#if !defined(_WIN32)
    const char *log = getenv("RELIFT_SELF_WRITE_LOG");
    if (log && *log && g_self_log < 0)
        g_self_log = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
#endif
    return rl_fault_installed() && !rl_fault_add_hook(rl_cw_fault) ? -1 : 0;
}

int rl_cw_init(rl_vm *vm)
{
    if (vm && vm->slot) {
        rl_log(RL_LOG_ERROR, "codewatch", "the code watch works on a flat guest space; this one has an address table");
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    if (g_vm != vm || g_base != vm->base) {
        for (uint64_t i = 0; i < g_nchunks; i++)
            free(g_chunks[i]);
        free(g_chunks);
        g_page_shift = log2u(vm->guest_page);
        g_nchunks = (vm->size >> g_page_shift) / CHUNK_PAGES + 1;
        g_chunks = calloc(g_nchunks, sizeof *g_chunks);
        __atomic_store_n(&g_watched, 0, __ATOMIC_RELAXED);
        memset(&g_stats, 0, sizeof g_stats);
        if (!g_chunks) {
            g_nchunks = 0;
            g_vm = NULL;
            rc = -1;
        } else {
            g_base = vm->base;
            __atomic_store_n(&g_vm, vm, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return rc == 0 ? install_watch() : rc;
}

/** @brief The chunk of guest page p, allocating it when make is set (normal context, g_lock held). */
static cw_chunk *chunk_in(cw_chunk **chunks, uint64_t count, uint64_t p, bool make)
{
    uint64_t c = p / CHUNK_PAGES;
    if (c >= count)
        return NULL;
    cw_chunk *ck = __atomic_load_n(&chunks[c], __ATOMIC_ACQUIRE);
    if (!ck && make) {
        ck = calloc(1, sizeof *ck);
        if (ck)
            __atomic_store_n(&chunks[c], ck, __ATOMIC_RELEASE);
    }
    return ck;
}

static cw_chunk *chunk_of(uint64_t p, bool make) { return chunk_in(g_chunks, g_nchunks, p, make); }

struct rl_startup_watch {
    rl_startup *tx;
    rl_vm *vm;
    rl_cw_verify_fn *verify;
    uint64_t shift, count, watched;
    cw_chunk **chunks;
};

static _Thread_local rl_startup_watch *applying;

static void release_watch(void *data)
{
    rl_startup_watch *w = data;
    for (uint64_t i = 0; i < w->count; i++)
        free(w->chunks[i]);
    free(w->chunks);
    free(w);
}

static void publish_watch(void *data)
{
    rl_startup_watch *w = data;
    pthread_mutex_lock(&g_lock);
    cw_chunk **old = g_chunks;
    uint64_t count = g_nchunks;
    g_chunks = w->chunks;
    g_nchunks = w->count;
    g_page_shift = w->shift;
    g_base = w->vm->base;
    memset(&g_stats, 0, sizeof g_stats);
    __atomic_store_n(&g_watched, w->watched, __ATOMIC_RELEASE);
    rl_cw_set_verify(w->verify);
    __atomic_store_n(&g_vm, w->vm, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    w->chunks = old;
    w->count = count;
    release_watch(w);
}

rl_startup_watch *rl_startup_watch_begin(rl_startup *tx, rl_vm *vm, rl_cw_verify_fn *verify)
{
    if (!tx || tx != rl_startup_current() || !vm || vm->slot || install_watch() != 0)
        goto failed;
    rl_startup_watch *w = calloc(1, sizeof *w);
    if (!w)
        goto failed;
    w->tx = tx;
    w->vm = vm;
    w->verify = verify;
    w->shift = log2u(vm->guest_page);
    w->count = (vm->size >> w->shift) / CHUNK_PAGES + 1;
    w->chunks = calloc(w->count, sizeof *w->chunks);
    if (!w->chunks || rl_startup_defer(tx, publish_watch, release_watch, w) != 0) {
        free(w->chunks);
        free(w);
        goto failed;
    }
    return w;
failed:
    rl_startup_reject(tx);
    return NULL;
}

int rl_startup_watch_file(rl_startup_watch *w, uint64_t addr, uint64_t size)
{
    if (!w || w->tx != rl_startup_current())
        return -1;
    if (!size || ((addr | size) & (w->vm->guest_page - 1)) || !rl_vm_contains(w->vm, addr, size) ||
        rl_dispatch_keep_range(addr, size) != 0)
        return rl_startup_reject(w->tx);
    for (uint64_t p = addr >> w->shift; p < (addr + size) >> w->shift; p++) {
        cw_chunk *ck = chunk_in(w->chunks, w->count, p, true);
        if (!ck)
            return rl_startup_reject(w->tx);
        uint8_t *flags = &ck->flags[p % CHUNK_PAGES];
        if (!*flags)
            w->watched++;
        *flags = E_FILE | E_PRISTINE | E_WATCHED;
    }
    uint64_t mask = w->vm->host_page - 1;
    uint64_t first = addr & ~mask, end = (addr + size + mask) & ~mask;
    applying = w;
    int rc = rl_vm_host_reapply(w->vm, first, end - first);
    applying = NULL;
    return rc == 0 ? 0 : rl_startup_reject(w->tx);
}

/** @brief Resets the host protection of the host pages over guest [addr, addr+size) to the policy (vm.c). */
static void reprotect(uint64_t addr, uint64_t size)
{
    rl_vm *vm = g_vm;
    uint64_t hp = vm->host_page;
    uint64_t s = addr & ~(hp - 1), e = (addr + size + hp - 1) & ~(hp - 1);
    rl_vm_host_reapply(vm, s, e - s);
}

/** @brief Ends the code of page p (lock-free): new generation, not pristine, dispatch slots of a FILE page emptied. */
static void invalidate_page(cw_chunk *ck, uint32_t i, uint64_t p)
{
    uint8_t fl = __atomic_fetch_and(&ck->flags[i], (uint8_t)~E_PRISTINE, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&ck->gen[i], 1, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&g_stats.invalidations, 1, __ATOMIC_RELAXED);
    if (fl & E_PRISTINE) {
        __atomic_add_fetch(&rl_code_rewritten, 1, __ATOMIC_RELEASE);
        rl_dispatch_drop(p << g_page_shift, 1ull << g_page_shift);
    }
}

/** @brief Clears the watched flag of page p; true when it was set. */
static bool unwatch_page(cw_chunk *ck, uint32_t i)
{
    uint8_t fl = __atomic_fetch_and(&ck->flags[i], (uint8_t)~E_WATCHED, __ATOMIC_ACQ_REL);
    if (!(fl & E_WATCHED))
        return false;
    __atomic_sub_fetch(&g_watched, 1, __ATOMIC_ACQ_REL);
    return true;
}

static bool watch_page(cw_chunk *ck, uint32_t i)
{
    uint8_t fl = __atomic_fetch_or(&ck->flags[i], (uint8_t)E_WATCHED, __ATOMIC_ACQ_REL);
    if (fl & E_WATCHED)
        return false;
    __atomic_add_fetch(&g_watched, 1, __ATOMIC_ACQ_REL);
    return true;
}

int rl_cw_set(uint64_t addr, uint64_t size, int kind)
{
    rl_vm *vm = __atomic_load_n(&g_vm, __ATOMIC_ACQUIRE);
    if (!vm || size == 0 || ((addr | size) & (vm->guest_page - 1)) || !rl_vm_contains(vm, addr, size))
        return -1;
    if (kind == RL_CW_FILE && rl_dispatch_keep_range(addr, size) != 0)
        return -1;
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    bool changed = false;
    for (uint64_t p = addr >> g_page_shift; p < (addr + size) >> g_page_shift; p++) {
        cw_chunk *ck = chunk_of(p, kind != RL_CW_NONE);
        if (!ck) {
            if (kind != RL_CW_NONE)
                rc = -1;
            continue;
        }
        uint32_t i = (uint32_t)(p % CHUNK_PAGES);
        uint8_t old = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
        if (old & (E_FILE | E_RUN))
            invalidate_page(ck, i, p);
        changed |= unwatch_page(ck, i);
        ck->faults[i] = 0;
        ck->tried[i] = 0;
        uint8_t fl = 0;
        if (kind == RL_CW_FILE) {
            fl = E_FILE | E_PRISTINE;
            rl_dispatch_restore(p << g_page_shift, 1ull << g_page_shift);
        } else if (kind == RL_CW_RUN) {
            fl = E_RUN;
        }
        __atomic_store_n(&ck->flags[i], fl, __ATOMIC_RELEASE);
        if (kind == RL_CW_FILE) {
            watch_page(ck, i);
            changed = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (changed)
        reprotect(addr, size);
    return rc;
}

/** @brief The entry of guest address a, or NULL when no page of its chunk was registered. */
static cw_chunk *entry(uint64_t a, uint32_t *i)
{
    rl_vm *vm = __atomic_load_n(&g_vm, __ATOMIC_ACQUIRE);
    if (!vm || a >= vm->size)
        return NULL;
    uint64_t p = a >> g_page_shift;
    *i = (uint32_t)(p % CHUNK_PAGES);
    return chunk_of(p, false);
}

rl_cw_page rl_cw_query(uint64_t addr)
{
    rl_cw_page r = { RL_CW_NONE, false, false, 0 };
    uint32_t i;
    cw_chunk *ck = entry(addr, &i);
    if (!ck)
        return r;
    uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
    r.kind = fl & E_FILE ? RL_CW_FILE : fl & E_RUN ? RL_CW_RUN : RL_CW_NONE;
    r.pristine = (fl & E_PRISTINE) != 0;
    r.watched = (fl & E_WATCHED) != 0;
    r.gen = __atomic_load_n(&ck->gen[i], __ATOMIC_ACQUIRE);
    return r;
}

int rl_cw_watch(uint64_t addr)
{
    uint32_t i;
    pthread_mutex_lock(&g_lock);
    cw_chunk *ck = entry(addr, &i);
    bool code = ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & (E_FILE | E_RUN));
    bool changed = code && ck->faults[i] < RL_CW_CHECKED_FAULTS && watch_page(ck, i);
    pthread_mutex_unlock(&g_lock);
    if (!code)
        return -1;
    if (changed)
        reprotect(addr & ~(g_vm->guest_page - 1), g_vm->guest_page);
    return 0;
}

bool rl_cw_checked(uint64_t addr)
{
    uint32_t i;
    cw_chunk *ck = entry(addr, &i);
    return ck && __atomic_load_n(&ck->faults[i], __ATOMIC_ACQUIRE) >= RL_CW_CHECKED_FAULTS;
}

/**
 * @brief Ends the code on the guest pages of [addr, addr+size) and clears their watch, without touching host
 * protection. Returns whether any page was watched. Lock-free: the fault hook calls it.
 */
static bool written(uint64_t addr, uint64_t size, bool count_fault)
{
    rl_vm *vm = __atomic_load_n(&g_vm, __ATOMIC_ACQUIRE);
    if (!vm || size == 0 || !rl_vm_contains(vm, addr, size))
        return false;
    bool was = false;
    for (uint64_t p = addr >> g_page_shift; p <= (addr + size - 1) >> g_page_shift; p++) {
        cw_chunk *ck = chunk_of(p, false);
        if (!ck) {
            p |= CHUNK_PAGES - 1;
            continue;
        }
        uint32_t i = (uint32_t)(p % CHUNK_PAGES);
        uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
        if (!(fl & (E_FILE | E_RUN)))
            continue;
        invalidate_page(ck, i, p);
        if (unwatch_page(ck, i)) {
            was = true;
            if (count_fault && ck->faults[i] < UINT16_MAX)
                __atomic_add_fetch(&ck->faults[i], 1, __ATOMIC_RELAXED);
        }
    }
    return was;
}

void rl_cw_will_write(uint64_t addr, uint64_t size)
{
    rl_vm *vm = __atomic_load_n(&g_vm, __ATOMIC_ACQUIRE);
    if (!size || !vm)
        return;
    /* Protection is per host page: a write the runtime (or the kernel, for a system call's buffer) makes to any guest
     * page of a host page that holds a watched page needs the host page open, as rl_cw_fault opens it for the guest.
     * With 16 KiB host pages a data page often shares one with code. */
    uint64_t hp = vm->host_page, s0 = addr & ~(hp - 1), e0 = (addr + size + hp - 1) & ~(hp - 1);
    if (e0 > vm->size)
        e0 = vm->size;
    if (written(s0, e0 - s0, false))
        reprotect(s0, e0 - s0);
}

bool rl_cw_written(uint64_t addr, uint64_t size) { return written(addr, size, false); }

/** @brief Appends "0x<v>\n" to the self-write log. Async-signal-safe. */
static void log_hex(uint64_t v)
{
#if !defined(_WIN32)
    char b[20];
    int n = 0;
    b[n++] = '0';
    b[n++] = 'x';
    int shift = 60;
    while (shift > 0 && ((v >> shift) & 0xf) == 0)
        shift -= 4;
    for (; shift >= 0; shift -= 4)
        b[n++] = "0123456789abcdef"[(v >> shift) & 0xf];
    b[n++] = '\n';
    if (g_self_log >= 0 && write(g_self_log, b, (size_t)n) < 0)
        g_self_log = -1;
#else
    (void)v;
#endif
}

/**
 * @brief Whether the write that faulted lands in a lifted function with a live host frame: the one that stores, or one
 * the host stack returns to (direct returns). That frame would go on running the bytes it was lifted from, so the
 * write cannot be made exact here: the program stops with a report naming the function, and RELIFT_SELF_WRITE_LOG (a
 * dev run's) gets its entry, which the next build runs through the engine. Async-signal-safe.
 */
static bool self_write(const rl_fault *f, uint64_t hs, uint64_t hp)
{
    uintptr_t frames[64];
    int n = rl_crash_walk_context(f->host_ctx, frames, 64);
    if (n == 0 && f->host_pc) {
        frames[0] = f->host_pc;
        n = 1;
    }
    for (int k = 0; k < n; k++) {
        rl_fn_hit h;
        if (!rl_fn_find_host(k ? frames[k] - 1 : frames[k], &h) || !h.exact)
            continue;
        uint64_t lo = h.fn->guest_addr, hi = lo + h.fn->guest_size;
        if (hi > hs && lo < hs + hp) {
            g_self_fn = h.fn->fn_addr;
            g_self_at = f->guest_addr;
            log_hex(g_self_fn);
            return true;
        }
    }
    return false;
}

bool rl_cw_self_written(void) { return __atomic_load_n(&g_self_fn, __ATOMIC_ACQUIRE) != 0; }

void rl_cw_crash_note(char *buf, size_t n)
{
    if (!n)
        return;
    buf[0] = 0;
    if (g_self_fn)
        snprintf(buf, n,
                 "; the lifted function at guest 0x%llx wrote its own code at 0x%llx while it ran: a dev run records it "
                 "and the next build runs it as code written at run time",
                 (unsigned long long)g_self_fn, (unsigned long long)g_self_at);
}

bool rl_cw_fault(const rl_fault *f)
{
    rl_vm *vm = __atomic_load_n(&g_vm, __ATOMIC_ACQUIRE);
    if (!vm || !f->in_guest || f->guest_addr >= vm->size)
        return false;
    uint64_t hp = vm->host_page;
    uint64_t hs = f->guest_addr & ~(hp - 1);
    bool watched = false;
    for (uint64_t a = hs; a < hs + hp; a += vm->guest_page) {
        uint32_t i;
        cw_chunk *ck = entry(a, &i);
        if (ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & E_WATCHED))
            watched = true;
    }
    if (!watched || !rl_vm_guest_writes(vm, hs))
        return false;
    if (self_write(f, hs, hp))
        return false;
    written(hs, hp, true);
    __atomic_add_fetch(&g_stats.faults, 1, __ATOMIC_RELAXED);
    return rl_vm_host_reapply(vm, hs, hp) == 0;
}

bool rl_cw_host_masked(const rl_vm *vm, uint64_t addr, uint64_t size)
{
    if (applying && applying->vm == vm) {
        for (uint64_t a = addr & ~(vm->guest_page - 1); a < addr + size; a += vm->guest_page) {
            uint64_t p = a >> applying->shift;
            cw_chunk *ck = chunk_in(applying->chunks, applying->count, p, false);
            if (ck && (ck->flags[p % CHUNK_PAGES] & E_WATCHED))
                return true;
        }
        return false;
    }
    if (__atomic_load_n(&g_vm, __ATOMIC_ACQUIRE) != vm || !__atomic_load_n(&g_watched, __ATOMIC_ACQUIRE))
        return false;
    uint64_t end = addr + size;
    if (end > vm->size)
        end = vm->size;
    for (uint64_t a = addr & ~(vm->guest_page - 1); a < end; a += vm->guest_page) {
        uint32_t i;
        cw_chunk *ck = entry(a, &i);
        if (!ck) {
            a = ((a >> g_page_shift) | (CHUNK_PAGES - 1)) << g_page_shift;
            continue;
        }
        if (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & E_WATCHED)
            return true;
    }
    return false;
}

void rl_cw_guard(void) { pthread_mutex_lock(&g_lock); }

void rl_cw_unguard(void) { pthread_mutex_unlock(&g_lock); }

bool rl_cw_host_code_guarded(const rl_vm *vm, uint64_t addr, uint64_t size)
{
    if (g_vm != vm || g_base != vm->base)
        return false;
    for (uint64_t a = addr & ~(vm->guest_page - 1); a < addr + size; a += vm->guest_page) {
        uint32_t i;
        cw_chunk *ck = entry(a, &i);
        if (ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & (E_FILE | E_RUN)))
            return true;
    }
    return false;
}

bool rl_cw_any_watched(const rl_vm *vm)
{
    return __atomic_load_n(&g_vm, __ATOMIC_ACQUIRE) == vm && __atomic_load_n(&g_watched, __ATOMIC_ACQUIRE) != 0;
}

rl_cw_stats rl_cw_stats_get(void)
{
    rl_cw_stats s;
    s.faults = __atomic_load_n(&g_stats.faults, __ATOMIC_RELAXED);
    s.invalidations = __atomic_load_n(&g_stats.invalidations, __ATOMIC_RELAXED);
    s.restores = __atomic_load_n(&g_stats.restores, __ATOMIC_RELAXED);
    return s;
}

int rl_code_pristine(uint64_t lo, uint64_t hi)
{
    for (uint64_t a = lo & ~((1ull << g_page_shift) - 1); a < hi; a += 1ull << g_page_shift) {
        uint32_t i;
        cw_chunk *ck = entry(a, &i);
        if (ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & (E_FILE | E_PRISTINE)) == E_FILE)
            return 0;
    }
    return 1;
}

int rl_code_rewrite(uint64_t lo, uint64_t hi)
{
    uint64_t step = 1ull << g_page_shift, first = lo & ~(step - 1);
    for (uint64_t a = first; a < hi; a += step)
        rl_cw_try_restore(a);
    if (rl_code_pristine(lo, hi))
        return 0;
    for (uint64_t a = first; a < hi; a += step) {
        uint32_t i;
        cw_chunk *ck = entry(a, &i);
        if (ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & E_PRISTINE)) {
            __atomic_fetch_or(&ck->flags[i], (uint8_t)E_SPILL, __ATOMIC_ACQ_REL);
            invalidate_page(ck, i, a >> g_page_shift);
        }
    }
    return 1;
}

void rl_cw_set_verify(rl_cw_verify_fn *verify) { __atomic_store_n(&g_verify, verify, __ATOMIC_RELEASE); }

int rl_cw_try_restore(uint64_t addr)
{
    rl_cw_verify_fn *verify = __atomic_load_n(&g_verify, __ATOMIC_ACQUIRE);
    rl_vm *vm = __atomic_load_n(&g_vm, __ATOMIC_ACQUIRE);
    if (!verify || !vm)
        return 0;
    uint64_t gp = vm->guest_page, page = addr & ~(gp - 1);
    uint32_t i;
    pthread_mutex_lock(&g_lock);
    cw_chunk *ck = entry(page, &i);
    uint8_t fl = ck ? __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) : 0;
    if (!(fl & E_FILE) || (fl & (E_PRISTINE | E_SPILL)) ||
        __atomic_load_n(&ck->tried[i], __ATOMIC_ACQUIRE) == __atomic_load_n(&ck->gen[i], __ATOMIC_ACQUIRE) + 1) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    bool changed = watch_page(ck, i);
    uint32_t gen = __atomic_load_n(&ck->gen[i], __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&g_lock);
    if (changed)
        reprotect(page, gp);
    if (!verify(page, gp)) {
        __atomic_store_n(&ck->tried[i], gen + 1, __ATOMIC_RELEASE);
        return 0;
    }
    pthread_mutex_lock(&g_lock);
    fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
    int ok = (fl & E_WATCHED) && __atomic_load_n(&ck->gen[i], __ATOMIC_ACQUIRE) == gen;
    if (ok) {
        __atomic_fetch_or(&ck->flags[i], (uint8_t)E_PRISTINE, __ATOMIC_ACQ_REL);
        rl_dispatch_restore(page, gp);
        __atomic_add_fetch(&g_stats.restores, 1, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

int rl_code_interpret(uint64_t fn)
{
    rl_fn_hit h;
    if (!rl_fn_find_guest(fn, &h))
        return -1;
    uint64_t lo = h.fn->guest_addr, hi = lo + h.fn->guest_size;
    uint64_t step = 1ull << g_page_shift;
    pthread_mutex_lock(&g_lock);
    for (uint64_t a = lo & ~(step - 1); a < hi; a += step) {
        uint32_t i;
        cw_chunk *ck = entry(a, &i);
        if (!ck || !(__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & E_FILE))
            continue;
        __atomic_fetch_or(&ck->flags[i], (uint8_t)E_SPILL, __ATOMIC_ACQ_REL);
        if (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & E_PRISTINE)
            invalidate_page(ck, i, a >> g_page_shift);
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
}

void rl_cw_set_checked(uint64_t addr, uint64_t size)
{
    pthread_mutex_lock(&g_lock);
    for (uint64_t a = addr & ~((1ull << g_page_shift) - 1); a < addr + size; a += 1ull << g_page_shift) {
        uint32_t i;
        cw_chunk *ck = entry(a, &i);
        if (ck)
            __atomic_store_n(&ck->faults[i], (uint16_t)RL_CW_CHECKED_FAULTS, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_lock);
}
