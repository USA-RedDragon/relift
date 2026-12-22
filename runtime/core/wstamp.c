/**
 * @file wstamp.c
 * @brief Write stamps by write faults (core.h, rl_wstamp): which host pages of a guest range were written since a
 * reader last looked, for guests whose lifted code sets no write marks (the GameCube's texture reads).
 *
 * A tracker covers one host-page aligned guest range. Per host page it keeps a stamp (the value of a process-wide
 * counter at the last write seen, 0 for none) and whether the page is armed. Arming makes the page read-only
 * (rl_vm_host_watch); the first write to it, by lifted code or by the runtime's own copies into guest memory, faults
 * into the hook here, which stamps the page, disarms it and gives it its write access back, so the store retries. A
 * reader arms a range, reads it, and later asks the range's stamp again: an unchanged stamp means no byte of the range
 * was written in between. The hook takes no lock and allocates nothing; trackers are made and freed off the fault path.
 */
#include "core.h"

#include <stdlib.h>
#include <string.h>

/** @brief Most trackers at once (the fault hook scans them). */
#define TRACKERS 4

typedef struct pending_write {
    uint64_t first, end;
    void (*land)(void *);
    void *user;
} pending_write;

struct rl_wstamp {
    pending_write *pending;
    rl_vm *vm;
    uint64_t addr, size, hp;
    /** @brief Per host page: the stamp of its last write seen, 0 for none. */
    uint64_t *stamp;
    /** @brief Per host page: 1 while it is read-only for the tracker. */
    uint8_t *armed;
};

static rl_wstamp *g_trackers[TRACKERS];
static uint64_t g_clock;

/* Deferred writes are restricted to a single owner: while it faults, no
 * other thread can observe the interval temporarily opened for landing. */
static bool land_page(rl_wstamp *w, uint64_t p)
{
    pending_write a = w->pending[p];
    uint64_t addr = w->addr + a.first * w->hp, size = (a.end - a.first) * w->hp;
    if (rl_vm_host_access(w->vm, addr, size, true) != 0)
        return false;
    a.land(a.user);
    for (uint64_t k = a.first; k < a.end; ++k)
        w->pending[k].land = NULL;
    /* Reads do not invalidate a texture stamp. Retry a store against the
     * read-only watch so that it advances the stamp in the usual way. */
    if (rl_vm_host_watch(w->vm, addr, size, true) != 0) {
        for (uint64_t k = a.first; k < a.end; ++k)
            __atomic_store_n(&w->armed[k], 0, __ATOMIC_RELEASE);
        rl_wstamp_wrote(w, addr, size);
    }
    return true;
}

static bool hook(const rl_fault *f)
{
    if (!f->in_guest)
        return false;
    for (int i = 0; i < TRACKERS; i++) {
        rl_wstamp *w = __atomic_load_n(&g_trackers[i], __ATOMIC_ACQUIRE);
        if (!w || f->guest_addr < w->addr || f->guest_addr - w->addr >= w->size)
            continue;
        uint64_t p = (f->guest_addr - w->addr) / w->hp;
        if (w->pending && w->pending[p].land)
            return land_page(w, p);
        if (!__atomic_load_n(&w->armed[p], __ATOMIC_ACQUIRE))
            return false;
        __atomic_store_n(&w->stamp[p], __atomic_add_fetch(&g_clock, 1, __ATOMIC_ACQ_REL), __ATOMIC_RELEASE);
        __atomic_store_n(&w->armed[p], 0, __ATOMIC_RELEASE);
        return rl_vm_host_watch(w->vm, w->addr + p * w->hp, w->hp, false) == 0;
    }
    return false;
}

rl_wstamp *rl_wstamp_new(rl_vm *vm, uint64_t addr, uint64_t size)
{
    uint64_t hp = vm->host_page;
    if (!size || (addr | size) & (hp - 1) || !rl_vm_contains(vm, addr, size) || !rl_fault_installed())
        return NULL;
    rl_wstamp *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    uint64_t pages = size / hp;
    w->vm = vm;
    w->addr = addr;
    w->size = size;
    w->hp = hp;
    w->stamp = calloc(pages, sizeof *w->stamp);
    w->armed = calloc(pages, 1);
    if (!w->stamp || !w->armed || !rl_fault_add_hook(hook)) {
        rl_wstamp_free(w);
        return NULL;
    }
    for (int i = 0; i < TRACKERS; i++) {
        rl_wstamp *none = NULL;
        if (__atomic_compare_exchange_n(&g_trackers[i], &none, w, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return w;
    }
    rl_wstamp_free(w);
    return NULL;
}

void rl_wstamp_free(rl_wstamp *w)
{
    if (!w)
        return;
    rl_wstamp_resolve(w, w->addr, w->size);
    for (int i = 0; i < TRACKERS; i++) {
        rl_wstamp *mine = w;
        __atomic_compare_exchange_n(&g_trackers[i], &mine, NULL, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    if (w->armed)
        for (uint64_t p = 0; p < w->size / w->hp; p++)
            if (w->armed[p])
                rl_vm_host_watch(w->vm, w->addr + p * w->hp, w->hp, false);
    free(w->pending);
    free(w->stamp);
    free(w->armed);
    free(w);
}

/** @brief The tracker's pages that guest [addr, addr + size) touches, clipped to it; false when none. */
static bool pages_of(const rl_wstamp *w, uint64_t addr, uint64_t size, uint64_t *first, uint64_t *end)
{
    if (!size || addr >= w->addr + w->size || addr + size <= w->addr)
        return false;
    uint64_t lo = addr > w->addr ? addr : w->addr, hi = addr + size < w->addr + w->size ? addr + size : w->addr + w->size;
    *first = (lo - w->addr) / w->hp;
    *end = (hi - w->addr + w->hp - 1) / w->hp;
    return true;
}

uint64_t rl_wstamp_arm(rl_wstamp *w, uint64_t addr, uint64_t size)
{
    uint64_t first, end, top = 0;
    if (!pages_of(w, addr, size, &first, &end))
        return 0;
    for (uint64_t p = first; p < end; p++) {
        if (!__atomic_load_n(&w->armed[p], __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&w->armed[p], 1, __ATOMIC_RELEASE);
            if (rl_vm_host_watch(w->vm, w->addr + p * w->hp, w->hp, true) != 0) {
                /* Not armed: count the page as written at every look, so a reader never trusts it. */
                __atomic_store_n(&w->armed[p], 0, __ATOMIC_RELEASE);
                __atomic_store_n(&w->stamp[p], __atomic_add_fetch(&g_clock, 1, __ATOMIC_ACQ_REL), __ATOMIC_RELEASE);
            }
        }
        uint64_t s = __atomic_load_n(&w->stamp[p], __ATOMIC_ACQUIRE);
        if (s > top)
            top = s;
    }
    return top;
}

void rl_wstamp_wrote(rl_wstamp *w, uint64_t addr, uint64_t size)
{
    uint64_t first, end;
    if (!pages_of(w, addr, size, &first, &end))
        return;
    uint64_t s = __atomic_add_fetch(&g_clock, 1, __ATOMIC_ACQ_REL);
    for (uint64_t p = first; p < end; p++)
        __atomic_store_n(&w->stamp[p], s, __ATOMIC_RELEASE);
}

void rl_wstamp_resolve(rl_wstamp *w, uint64_t addr, uint64_t size)
{
    uint64_t first, end;
    if (!w->pending || !pages_of(w, addr, size, &first, &end))
        return;
    for (uint64_t p = first; p < end; ++p)
        if (w->pending[p].land && !land_page(w, p)) {
            rl_emergency_report("cannot restore a protected guest mapping after a write stamp");
            abort();
        }
}

bool rl_wstamp_defer(rl_wstamp *w, uint64_t addr, uint64_t size, void (*land)(void *), void *user)
{
    uint64_t first, end;
    if (!land || addr < w->addr || size > w->size || addr - w->addr > w->size - size ||
        !pages_of(w, addr, size, &first, &end))
        return false;
    if (!w->pending) {
        w->pending = calloc(w->size / w->hp, sizeof *w->pending);
        if (!w->pending)
            return false;
    }
    rl_wstamp_resolve(w, addr, size);
    if (rl_vm_host_access(w->vm, w->addr + first * w->hp, (end - first) * w->hp, false) != 0)
        return false;
    for (uint64_t p = first; p < end; ++p) {
        w->pending[p] = (pending_write){ first, end, land, user };
        __atomic_store_n(&w->armed[p], 1, __ATOMIC_RELEASE);
    }
    rl_wstamp_wrote(w, addr, size);
    return true;
}
