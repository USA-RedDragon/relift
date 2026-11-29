/**
 * @file nvn_watch.c
 * @brief Page write tracking for texture storage (nvn_watch.h).
 *
 * Per host page the layer keeps a write stamp (a global counter's value at the last write seen) and a flag byte, in
 * chunks allocated when a range is first watched, so the fault hook only reads and writes memory that already exists
 * and takes no lock. A page's flag says it is read-only because of a watch; a fault on a flagged page, or on a page
 * of a chunk that was once watched and the guest map still makes writable, is a write to watched memory.
 */
#include <stdatomic.h>
#include "nvn_watch.h"

#include "hos.h"
#include "nvn_priv.h"

#include <inttypes.h>
#if defined(__linux__) || defined(__ANDROID__)
#include <link.h>
#endif
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/** @brief Protection calls this file makes, by the layer's threads ([0], nvn_watch_internal) and guest threads ([1]). */
static uint64_t g_prot[2];
static _Thread_local bool t_internal;
static int count_prot(void)
{
    __atomic_add_fetch(&g_prot[t_internal ? 0 : 1], 1, __ATOMIC_RELAXED);
    return 0;
}
#define rl_vm_host_access(...) (count_prot() + rl_vm_host_access(__VA_ARGS__))
#define rl_vm_host_watch(...) (count_prot() + rl_vm_host_watch(__VA_ARGS__))

#define CHUNK_PAGES 8192u
#define GROUP_PAGES 16u
#define F_EVER 1u
#define F_ON 2u
#define F_MIRROR 4u
#define F_DIRTY 8u
#define F_FRESH 16u
/** @brief A page whose guest CPU writes must be seen one by one (nvn_watch_start_exact): a fault elsewhere in its group leaves it armed. */
#define F_EXACT 32u

typedef struct chunk {
    uint64_t stamp[CHUNK_PAGES];
    /** @brief The stamp of the last write to the page through the CPU (a fault, a release), not counting
     * nvn_watch_touch's GPU writes. */
    uint64_t cstamp[CHUNK_PAGES];
    uint8_t flags[CHUNK_PAGES];
    /** @brief Per page, the stamp of the last write by the guest CPU that faulted on it (nvn_watch_cpu_after), 0 for none. */
    uint64_t cpu[CHUNK_PAGES];
    /** @brief Per page, the stamp of the last write by the layer that faulted on it while exactly watched, 0 for none. */
    uint64_t lopen[CHUNK_PAGES];
    /** @brief Set by the fault hook when a mirrored page of the chunk was dirtied; the collector clears it before it scans. */
    uint32_t dirty;
    /**
     * @brief The use counts (nvn_track_use_on), NULL until they are on: per page, the faults on it, then from
     * CHUNK_PAGES the times a fault opened it (its group's tracked pages, which the next collect copies).
     */
    uint32_t *use;
    /**
     * @brief The shadows (nvn_track_shadow_set), NULL until one is set in the chunk: per NVN_SHADOW_UNIT of guest
     * memory, the shadow that copies it or NULL.
     */
    nvn_track_shadow **shadow;
} chunk;

static chunk **g_chunks;
static uint64_t g_nchunks;
static uint64_t g_stamp;
static uint64_t g_faults, g_starts, g_epoch;
/** @brief Fault hooks inside shadow_page now (nvn_track_shadow_set waits for none), and the units they copied. */
static uint64_t g_shadow_busy, g_shadow_copies;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_ready, g_failed;
/** @brief The stamp of the last fault by the guest CPU (nvn_watch_cpu_after answers no at once when it is not newer). */
static uint64_t g_cpu_last;
/** @brief The host device runs on the host CPU (llvmpipe): its writes into imported guest pages fault from host threads. */
static bool g_device_cpu;
/** @brief Exactly watched pages a layer or device write opened (page + 1, 0 for a lost entry), for nvn_watch_rearm_layer_opened. */
#define RING 4096u
static struct {
    uint64_t page[RING];
    uint64_t head, tail;
    bool overflow;
} g_ring;
/** @brief Protection calls nvn_watch_rearm_layer_opened made, for tests. */
static uint64_t g_rearm_calls;

/**
 * @brief The executable segments of the loaded objects, and whether each is the software device's (nvn_watch_objects),
 * in two copies so the fault hook reads one while the other is rewritten.
 */
#define OBJS 256u
static struct objs {
    uintptr_t lo[OBJS], hi[OBJS];
    bool device[OBJS];
    uint32_t n;
} g_objs[2];
static uint32_t g_objs_at;

/**
 * @brief Whether a write that faulted at host pc is the software device's: its code (lavapipe, gallium, LLVM) or code
 * it compiled at run time, outside every loaded object (relift compiles nothing at run time, so its own writes for the
 * guest, from the program, libc or a host library, come from a loaded object). Only on a device that runs on the host
 * CPU; an unknown pc is a guest CPU write.
 */
static bool device_write(uintptr_t pc)
{
    if (!pc || !__atomic_load_n(&g_device_cpu, __ATOMIC_ACQUIRE))
        return false;
    const struct objs *o = &g_objs[__atomic_load_n(&g_objs_at, __ATOMIC_ACQUIRE) & 1];
    for (uint32_t i = 0; i < o->n; i++)
        if (pc >= o->lo[i] && pc < o->hi[i])
            return o->device[i];
    return true;
}
/** @brief The use counts are on: chunks made from now on get them, and nvn_track_use_on gave the others theirs. */
static bool g_use;

/**
 * @brief A write to a watched page opens the whole aligned group of GROUP_PAGES pages around it: every page of the
 * group that was watched is stamped as written and made writable again, so a writer that fills a buffer front to back
 * faults once per group and not once per page.
 */
/**
 * @brief The write log: every range a stamp covered (a CPU fault's page group, a release, a GPU write nvn_watch_touch
 * records), in a ring a reader follows with its own cursor (nvn_watch_log_read), so it can visit just the watches
 * those ranges hit. Writers take an entry with one atomic add; the fault hook can write it.
 */
#define LOG_SIZE 4096u
static struct {
    uint64_t lo[LOG_SIZE], hi[LOG_SIZE];
    /** @brief Entry i's position plus one once its range is stored: a reader that finds another value lost it. */
    uint64_t seq[LOG_SIZE];
    uint64_t head;
} wlog;

static void log_range(uint64_t lo, uint64_t hi)
{
    uint64_t at = __atomic_fetch_add(&wlog.head, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&wlog.lo[at % LOG_SIZE], lo, __ATOMIC_RELAXED);
    __atomic_store_n(&wlog.hi[at % LOG_SIZE], hi, __ATOMIC_RELAXED);
    __atomic_store_n(&wlog.seq[at % LOG_SIZE], at + 1, __ATOMIC_RELEASE);
}

uint32_t nvn_watch_log_read(uint64_t *cursor, uint64_t *map_gen, uint64_t (*out)[2], uint32_t max)
{
    uint64_t head = __atomic_load_n(&wlog.head, __ATOMIC_ACQUIRE);
    uint64_t mg = __atomic_load_n(&hos.vm.map_gen, __ATOMIC_ACQUIRE);
    bool lost = *map_gen != mg || head - *cursor > LOG_SIZE / 2 || head - *cursor > max;
    *map_gen = mg;
    if (lost) {
        *cursor = head;
        return UINT32_MAX;
    }
    uint32_t n = 0;
    for (; *cursor < head; (*cursor)++, n++) {
        uint32_t k = (uint32_t)(*cursor % LOG_SIZE);
        if (__atomic_load_n(&wlog.seq[k], __ATOMIC_ACQUIRE) != *cursor + 1) {
            *cursor = head;
            return UINT32_MAX;
        }
        out[n][0] = __atomic_load_n(&wlog.lo[k], __ATOMIC_RELAXED);
        out[n][1] = __atomic_load_n(&wlog.hi[k], __ATOMIC_RELAXED);
        if (__atomic_load_n(&wlog.seq[k], __ATOMIC_ACQUIRE) != *cursor + 1) {
            *cursor = head;
            return UINT32_MAX;
        }
    }
    return n;
}

static int track_page_on = -1;
static int8_t track_page_ab = -1;

static int track_page(void) { return nvn_flag("RELIFT_NVN_TRACK_PAGE", &track_page_on, &track_page_ab); }

void nvn_track_page_force(int on) { track_page_on = on; }

/**
 * @brief Gives each unit of host page k of chunk c (ck) that a shadow covers and that has no copy its copy of the
 * page's bytes now (nvn_track_shadow); waits for a unit another thread is copying. Signal safe: atomics and memcpy.
 */
static void shadow_page(chunk *ck, uint64_t c, uint32_t k)
{
    __atomic_add_fetch(&g_shadow_busy, 1, __ATOMIC_SEQ_CST);
    nvn_track_shadow **slots = __atomic_load_n(&ck->shadow, __ATOMIC_SEQ_CST);
    uint64_t hp = hos.vm.host_page, per = hp / NVN_SHADOW_UNIT, page = (c * CHUNK_PAGES + k) * hp;
    for (uint64_t j = 0; slots && j < per; j++) {
        nvn_track_shadow *s = __atomic_load_n(&slots[k * per + j], __ATOMIC_SEQ_CST);
        if (!s)
            continue;
        uint64_t a = page + j * NVN_SHADOW_UNIT, off = a - s->guest, n = s->size - off;
        uint8_t *st = &s->state[off / NVN_SHADOW_UNIT], want = NVN_SHADOW_NONE;
        if (__atomic_compare_exchange_n(st, &want, NVN_SHADOW_BUSY, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            memcpy(s->bytes + off, hos.vm.base + a, n < NVN_SHADOW_UNIT ? n : NVN_SHADOW_UNIT);
            __atomic_add_fetch(&s->held, NVN_SHADOW_UNIT, __ATOMIC_RELAXED);
            __atomic_store_n(st, NVN_SHADOW_HELD, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_shadow_copies, 1, __ATOMIC_RELAXED);
            continue;
        }
        while (__atomic_load_n(st, __ATOMIC_ACQUIRE) == NVN_SHADOW_BUSY)
            ;
    }
    __atomic_sub_fetch(&g_shadow_busy, 1, __ATOMIC_SEQ_CST);
}

static bool fault_hook(const rl_fault *f)
{
    rl_vm *vm = &hos.vm;
    uint64_t hp = vm->host_page, page = f->guest_addr / hp;
    uint64_t c = page / CHUNK_PAGES;
    if (c >= g_nchunks)
        return false;
    chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
    if (!ck)
        return false;
    uint32_t i = (uint32_t)(page % CHUNK_PAGES);
    uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
    if (!(fl & F_EVER) || !rl_vm_host_writable(vm, page * hp))
        return false;
    uint32_t lo = i & ~(GROUP_PAGES - 1), hi = lo + GROUP_PAGES;
    uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    /* the layer's own write (a mirror readback), or on a device that runs on the host CPU the device's (device_write),
     * is not a guest CPU write */
    bool layer = t_internal || device_write(f->host_pc);
    if (!layer) {
        __atomic_store_n(&ck->cpu[i], stamp, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cpu_last, stamp, __ATOMIC_RELEASE);
    } else if ((fl & F_EXACT) && (fl & F_ON)) {
        /* it opened an exactly watched page, which must be armed again before the next CPU write into it can be
         * seen: noted for nvn_watch_rearm_layer_opened */
        __atomic_store_n(&ck->lopen[i], stamp, __ATOMIC_RELEASE);
        uint64_t at = __atomic_fetch_add(&g_ring.head, 1, __ATOMIC_ACQ_REL);
        if (at - __atomic_load_n(&g_ring.tail, __ATOMIC_ACQUIRE) < RING) {
            __atomic_store_n(&g_ring.page[at % RING], page + 1, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&g_ring.overflow, true, __ATOMIC_RELEASE);
            __atomic_store_n(&g_ring.page[at % RING], 0, __ATOMIC_RELEASE);
        }
    }
    bool open[GROUP_PAGES], single = track_page();
    uint32_t *use = __atomic_load_n(&ck->use, __ATOMIC_ACQUIRE);
    for (uint32_t k = lo; k < hi; k++) {
        open[k - lo] = k == i;
        uint8_t fk = __atomic_load_n(&ck->flags[k], __ATOMIC_ACQUIRE);
        if (!(fk & F_ON) || (k != i && (fk & F_EXACT)))
            continue;
        /* RELIFT_NVN_TRACK_PAGE=1: a page a capture tracks stays armed until it is written itself, so a take copies
         * the pages written, not the group a fault opened (93% of a take's pages were unchanged, cd1) */
        if (single && k != i && (fk & F_MIRROR))
            continue;
        /* before the page is dirtied and opened: its bytes are still the ones last uploaded */
        if (fk & F_MIRROR)
            shadow_page(ck, c, k);
        __atomic_store_n(&ck->stamp[k], stamp, __ATOMIC_RELEASE);
        __atomic_store_n(&ck->cstamp[k], stamp, __ATOMIC_RELEASE);
        if (__atomic_load_n(&ck->flags[k], __ATOMIC_ACQUIRE) & F_MIRROR) {
            __atomic_or_fetch(&ck->flags[k], F_DIRTY, __ATOMIC_RELEASE);
            __atomic_store_n(&ck->dirty, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
        }
        __atomic_and_fetch(&ck->flags[k], (uint8_t)~F_ON, __ATOMIC_RELEASE);
        open[k - lo] = true;
        if (use && (fk & F_MIRROR))
            __atomic_add_fetch(&use[CHUNK_PAGES + k], 1, __ATOMIC_RELAXED);
    }
    if (use)
        __atomic_add_fetch(&use[i], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_faults, 1, __ATOMIC_RELAXED);
    log_range(((uint64_t)c * CHUNK_PAGES + lo) * hp, ((uint64_t)c * CHUNK_PAGES + hi) * hp);
    bool ok = true;
    for (uint32_t k = lo; k < hi;) {
        if (!open[k - lo]) {
            k++;
            continue;
        }
        uint32_t e = k;
        while (e < hi && open[e - lo])
            e++;
        ok = rl_vm_host_access(vm, ((uint64_t)c * CHUNK_PAGES + k) * hp, (uint64_t)(e - k) * hp, true) == 0 && ok;
        k = e;
    }
    return ok;
}

static bool ready(void)
{
    pthread_mutex_lock(&g_lock);
    if (!g_ready && !g_failed && hos.vm.host_page) {
        rl_vm *vm = &hos.vm;
        uint64_t pages = vm->size / vm->host_page;
        g_nchunks = (pages + CHUNK_PAGES - 1) / CHUNK_PAGES;
        g_chunks = calloc(g_nchunks, sizeof *g_chunks);
        if (!rl_fault_installed() || !g_chunks || !rl_fault_add_hook(fault_hook))
            g_failed = true;
        else
            g_ready = true;
    }
    bool ok = g_ready;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static chunk *chunk_for(uint64_t c)
{
    chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
    if (ck)
        return ck;
    pthread_mutex_lock(&g_lock);
    ck = g_chunks[c];
    if (!ck && (ck = calloc(1, sizeof *ck))) {
        if (g_use)
            ck->use = calloc(2 * CHUNK_PAGES, sizeof *ck->use);
        __atomic_store_n(&g_chunks[c], ck, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_lock);
    return ck;
}

static void track_pages(uint64_t addr, uint64_t size, uint64_t *first, uint64_t *end);
static void arm(chunk *ck, uint64_t base, uint32_t first, uint32_t last);

bool nvn_track_use_on(void)
{
    if (!ready())
        return false;
    pthread_mutex_lock(&g_lock);
    g_use = true;
    bool ok = true;
    for (uint64_t c = 0; c < g_nchunks; c++) {
        chunk *ck = g_chunks[c];
        if (ck && !ck->use) {
            uint32_t *u = calloc(2 * CHUNK_PAGES, sizeof *u);
            ok = ok && u;
            __atomic_store_n(&ck->use, u, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void nvn_track_use_take(uint64_t addr, uint64_t size, uint64_t *faults, uint64_t *pages)
{
    *faults = *pages = 0;
    if (!g_ready || !size)
        return;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks;) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        uint32_t *use = ck ? __atomic_load_n(&ck->use, __ATOMIC_ACQUIRE) : NULL;
        uint64_t stop = (p / CHUNK_PAGES + 1) * CHUNK_PAGES;
        if (stop > end)
            stop = end;
        for (; use && p < stop; p++) {
            uint32_t i = (uint32_t)(p % CHUNK_PAGES);
            *faults += __atomic_exchange_n(&use[i], 0u, __ATOMIC_RELAXED);
            *pages += __atomic_exchange_n(&use[CHUNK_PAGES + i], 0u, __ATOMIC_RELAXED);
        }
        p = stop;
    }
}

void nvn_track_rearm(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks;) {
        uint64_t c = p / CHUNK_PAGES, stop = (c + 1) * CHUNK_PAGES;
        if (stop > end)
            stop = end;
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        uint32_t i = (uint32_t)(p % CHUNK_PAGES), last = (uint32_t)(stop - c * CHUNK_PAGES);
        while (ck && i < last) {
            uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
            if (!(fl & F_MIRROR) || (fl & F_ON)) {
                i++;
                continue;
            }
            uint32_t e = i + 1;
            while (e < last) {
                uint8_t f2 = __atomic_load_n(&ck->flags[e], __ATOMIC_ACQUIRE);
                if (!(f2 & F_MIRROR) || (f2 & F_ON))
                    break;
                e++;
            }
            arm(ck, c * CHUNK_PAGES, i, e);
            i = e;
        }
        p = stop;
    }
}

static bool watch_start(nvn_watch *w, uint64_t addr, uint64_t size, uint8_t extra);

bool nvn_watch_start(nvn_watch *w, uint64_t addr, uint64_t size) { return watch_start(w, addr, size, 0); }

bool nvn_watch_start_exact(nvn_watch *w, uint64_t addr, uint64_t size) { return watch_start(w, addr, size, F_EXACT); }

static bool watch_start(nvn_watch *w, uint64_t addr, uint64_t size, uint8_t extra)
{
    w->on = false;
    if (!ready())
        return false;
    rl_vm *vm = &hos.vm;
    uint64_t hp = vm->host_page;
    uint64_t first = (addr + hp - 1) / hp, end = (addr + size) / hp;
    if (end <= first || !rl_vm_contains(vm, first * hp, (end - first) * hp))
        return false;
    for (uint64_t p = first; p < end; p++)
        if (!rl_vm_host_writable(vm, p * hp))
            return false;
    uint64_t map_gen = __atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE);
    uint64_t stamp = __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE);
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = chunk_for(p / CHUNK_PAGES);
        if (!ck)
            return false;
        __atomic_or_fetch(&ck->flags[p % CHUNK_PAGES], (uint8_t)(F_EVER | F_ON | extra), __ATOMIC_RELEASE);
    }
    if (rl_vm_host_watch(vm, first * hp, (end - first) * hp, true) != 0)
        return false;
    w->addr = first * hp;
    w->size = (end - first) * hp;
    w->stamp = stamp;
    w->map_gen = map_gen;
    w->on = true;
    w->exact = extra != 0;
    __atomic_add_fetch(&g_starts, 1, __ATOMIC_RELAXED);
    return true;
}

void nvn_watch_release(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return;
    rl_vm *vm = &hos.vm;
    uint64_t hp = vm->host_page, first = addr / hp, end = (addr + size + hp - 1) / hp;
    uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    log_range(first * hp, end * hp);
    uint64_t run = 0, n = 0;
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        uint32_t i = (uint32_t)(p % CHUNK_PAGES);
        if (!ck || !(__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_ON)) {
            if (n)
                rl_vm_host_access(vm, run * hp, n * hp, true);
            n = 0;
            continue;
        }
        if (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_MIRROR)
            shadow_page(ck, p / CHUNK_PAGES, i);
        __atomic_store_n(&ck->stamp[i], stamp, __ATOMIC_RELEASE);
        __atomic_store_n(&ck->cstamp[i], stamp, __ATOMIC_RELEASE);
        __atomic_and_fetch(&ck->flags[i], (uint8_t)~F_ON, __ATOMIC_RELEASE);
        /* a page a capture tracks is open now: guest writes to it would go unseen, so the next take copies it and
         * arms it again */
        if (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & F_MIRROR) {
            __atomic_or_fetch(&ck->flags[i], F_DIRTY, __ATOMIC_RELEASE);
            __atomic_store_n(&ck->dirty, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
        }
        if (!n)
            run = p;
        n++;
    }
    if (n)
        rl_vm_host_access(vm, run * hp, n * hp, true);
}

uint64_t nvn_watch_stamp(void)
{
    return __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) + __atomic_load_n(&hos.vm.map_gen, __ATOMIC_ACQUIRE);
}

bool nvn_watch_changed(const nvn_watch *w) { return nvn_watch_changed_in(w, w->addr, w->size); }

/** @brief RELIFT_NVN_WATCH_MAP_ANY=1: any map change anywhere makes every watch changed (the path before). */
static bool map_any(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_WATCH_MAP_ANY");
        on = e && *e == '1';
    }
    return on;
}

static int map_settle_on = -1;
static int8_t map_settle_ab = -1;

static int map_settle(void) { return nvn_flag("RELIFT_NVN_WATCH_MAP_SETTLE", &map_settle_on, &map_settle_ab); }

void nvn_watch_map_settle_force(int on) { map_settle_on = on; }

/** @brief Why watches answered changed, since the last report: not on, the mappings changed, a page written. */
static _Atomic uint64_t why_off, why_map, why_page;

void nvn_watch_why(uint64_t out[3])
{
    out[0] = atomic_exchange(&why_off, 0);
    out[1] = atomic_exchange(&why_map, 0);
    out[2] = atomic_exchange(&why_page, 0);
}

bool nvn_watch_changed_in(const nvn_watch *w, uint64_t addr, uint64_t size)
{
    if (!w->on) {
        atomic_fetch_add_explicit(&why_off, 1, memory_order_relaxed);
        return true;
    }
    rl_vm *vm = &hos.vm;
    /* A map change counts only over the watch's own pages (the vm's changes ring; one too old to tell counts too). */
    uint64_t wg = __atomic_load_n(&w->map_gen, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE) != wg) {
        uint64_t at = wg;
        if (map_any() || rl_vm_changed_since_at(vm, wg, w->addr, w->size, &at)) {
            atomic_fetch_add_explicit(&why_map, 1, memory_order_relaxed);
            return true;
        }
        /* RELIFT_NVN_WATCH_MAP_SETTLE=1: no map change up to at touched the watch's pages, so the next check starts
         * there instead of walking the same changes again (a later change has a later map_gen and is still seen) */
        if (map_settle())
            __atomic_store_n(&((nvn_watch *)w)->map_gen, at, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) == w->stamp)
        return false;
    uint64_t lo = addr > w->addr ? addr : w->addr, hi = addr + size < w->addr + w->size ? addr + size : w->addr + w->size;
    if (hi <= lo)
        return false;
    uint64_t hp = vm->host_page, first = lo / hp, end = (hi + hp - 1) / hp;
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (!ck || __atomic_load_n(&ck->stamp[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) > w->stamp) {
            atomic_fetch_add_explicit(&why_page, 1, memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool nvn_watch_cpu_changed(const nvn_watch *w)
{
    if (!w->on)
        return true;
    rl_vm *vm = &hos.vm;
    if (__atomic_load_n(&vm->map_gen, __ATOMIC_ACQUIRE) != w->map_gen)
        return true;
    if (__atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE) == w->stamp)
        return false;
    uint64_t hp = vm->host_page, first = w->addr / hp, end = (w->addr + w->size + hp - 1) / hp;
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (!ck || __atomic_load_n(&ck->cstamp[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) > w->stamp)
            return true;
    }
    return false;
}

void nvn_watch_touch(uint64_t addr, uint64_t size)
{
    if (!ready() || !size)
        return;
    nvn_wwatch_note(addr, size, "a GPU write to watched texture pages");
    rl_vm *vm = &hos.vm;
    uint64_t hp = vm->host_page, first = addr / hp, end = (addr + size + hp - 1) / hp;
    if (end > g_nchunks * CHUNK_PAGES)
        end = g_nchunks * CHUNK_PAGES;
    uint64_t stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    log_range(first * hp, end * hp);
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && __atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) & F_EVER)
            __atomic_store_n(&ck->stamp[p % CHUNK_PAGES], stamp, __ATOMIC_RELEASE);
    }
}

uint64_t nvn_watch_now(void) { return __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE); }

bool nvn_watch_internal(bool on)
{
    bool was = t_internal;
    t_internal = on;
    return was;
}

#if defined(__linux__) || defined(__ANDROID__)
static int add_object(struct dl_phdr_info *info, size_t size, void *user)
{
    (void)size;
    struct objs *o = user;
    const char *name = info->dlpi_name ? info->dlpi_name : "";
    bool device = strstr(name, "lvp") || strstr(name, "gallium") || strstr(name, "LLVM") || strstr(name, "swrast");
    for (int k = 0; k < info->dlpi_phnum && o->n < OBJS; k++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[k];
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X))
            continue;
        o->lo[o->n] = (uintptr_t)(info->dlpi_addr + ph->p_vaddr);
        o->hi[o->n] = o->lo[o->n] + ph->p_memsz;
        o->device[o->n++] = device;
    }
    return 0;
}
#endif

void nvn_watch_objects(void)
{
    if (!__atomic_load_n(&g_device_cpu, __ATOMIC_ACQUIRE))
        return;
#if defined(__linux__) || defined(__ANDROID__)
    uint32_t next = (__atomic_load_n(&g_objs_at, __ATOMIC_ACQUIRE) + 1) & 1;
    struct objs *o = &g_objs[next];
    o->n = 0;
    dl_iterate_phdr(add_object, o);
    __atomic_store_n(&g_objs_at, next, __ATOMIC_RELEASE);
#endif
}

void nvn_watch_device_runs_on_cpu(bool on)
{
#if !defined(__linux__) && !defined(__ANDROID__)
    on = false; /* no object list to tell the device's writes from relift's: every host write stays a CPU write */
#endif
    __atomic_store_n(&g_device_cpu, on, __ATOMIC_RELEASE);
    nvn_watch_objects();
}

uint64_t nvn_watch_rearm_calls(void) { return __atomic_load_n(&g_rearm_calls, __ATOMIC_RELAXED); }

/** @brief Arms page p again if it is exactly watched and open; extends the run [*run, *run + *n) or flushes it. */
static void rearm_page(rl_vm *vm, uint64_t p, uint64_t *run, uint64_t *n)
{
    uint64_t hp = vm->host_page;
    chunk *ck = p / CHUNK_PAGES < g_nchunks ? __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE) : NULL;
    uint32_t i = (uint32_t)(p % CHUNK_PAGES);
    bool open = ck && (__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & (F_EXACT | F_ON)) == F_EXACT;
    if (*n && (!open || p != *run + *n)) {
        rl_vm_host_watch(vm, *run * hp, *n * hp, true);
        __atomic_add_fetch(&g_rearm_calls, 1, __ATOMIC_RELAXED);
        *n = 0;
    }
    if (!open)
        return;
    __atomic_or_fetch(&ck->flags[i], F_ON, __ATOMIC_RELEASE);
    if (!*n)
        *run = p;
    (*n)++;
}

void nvn_watch_rearm_layer_opened(void)
{
    if (!g_ready)
        return;
    uint64_t head = __atomic_load_n(&g_ring.head, __ATOMIC_ACQUIRE), tail = g_ring.tail;
    if (head == tail)
        return;
    rl_vm *vm = &hos.vm;
    uint64_t run = 0, n = 0;
    bool lost = __atomic_exchange_n(&g_ring.overflow, false, __ATOMIC_ACQ_REL);
    for (uint64_t k = tail; k < head && k - tail < RING; k++) {
        uint64_t e = __atomic_exchange_n(&g_ring.page[k % RING], 0, __ATOMIC_ACQ_REL);
        if (e)
            rearm_page(vm, e - 1, &run, &n);
        else
            lost = true;
    }
    __atomic_store_n(&g_ring.tail, head, __ATOMIC_RELEASE);
    /* entries lost to a full ring: every open exactly watched page of the watched chunks */
    for (uint64_t c = 0; lost && c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; ck && i < CHUNK_PAGES; i++)
            if ((__atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE) & (F_EXACT | F_ON)) == F_EXACT && ck->lopen[i])
                rearm_page(vm, c * CHUNK_PAGES + i, &run, &n);
    }
    rearm_page(vm, UINT64_MAX / 2, &run, &n);
}

bool nvn_watch_cpu_after(uint64_t addr, uint64_t size, uint64_t since)
{
    if (!g_ready || !size || __atomic_load_n(&g_cpu_last, __ATOMIC_ACQUIRE) <= since)
        return false;
    uint64_t hp = hos.vm.host_page, first = (addr + hp - 1) / hp, end = (addr + size) / hp;
    if (end > g_nchunks * CHUNK_PAGES)
        end = g_nchunks * CHUNK_PAGES;
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (!ck) {
            p = (p / CHUNK_PAGES + 1) * CHUNK_PAGES - 1;
            continue;
        }
        if (__atomic_load_n(&ck->cpu[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) > since)
            return true;
    }
    return false;
}

void nvn_watch_cpu_pages(uint64_t addr, uint64_t size, uint64_t since, uint64_t *pages, uint64_t *written)
{
    *pages = *written = 0;
    uint64_t hp = hos.vm.host_page;
    if (!g_ready || !hp)
        return;
    uint64_t first = (addr + hp - 1) / hp, end = (addr + size) / hp;
    if (end > g_nchunks * CHUNK_PAGES)
        end = g_nchunks * CHUNK_PAGES;
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        (*pages)++;
        *written += ck && __atomic_load_n(&ck->cpu[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) > since;
    }
}

void nvn_watch_prot_counts(uint64_t out[3])
{
    out[0] = __atomic_load_n(&g_prot[0], __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&g_prot[1], __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&g_faults, __ATOMIC_RELAXED);
}

void nvn_watch_stats(uint64_t *faults, uint64_t *starts)
{
    *faults = __atomic_load_n(&g_faults, __ATOMIC_RELAXED);
    *starts = __atomic_load_n(&g_starts, __ATOMIC_RELAXED);
}

/** @brief The pages [first, end) a track call over [addr, addr + size) touches, rounded outward to whole host pages. */
static void track_pages(uint64_t addr, uint64_t size, uint64_t *first, uint64_t *end)
{
    uint64_t hp = hos.vm.host_page;
    *first = addr / hp;
    *end = (addr + size + hp - 1) / hp;
}

bool nvn_track_add(uint64_t addr, uint64_t size)
{
    if (!size || !ready())
        return false;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    if (end * hos.vm.host_page > hos.vm.size)
        return false;
    for (uint64_t p = first; p < end; p++) {
        chunk *ck = chunk_for(p / CHUNK_PAGES);
        if (!ck)
            return false;
        __atomic_or_fetch(&ck->flags[p % CHUNK_PAGES], F_EVER | F_MIRROR | F_DIRTY | F_FRESH, __ATOMIC_RELEASE);
        __atomic_store_n(&ck->dirty, 1, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
    return true;
}

void nvn_track_remove(uint64_t addr, uint64_t size)
{
    if (!g_ready)
        return;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck)
            __atomic_and_fetch(&ck->flags[p % CHUNK_PAGES], (uint8_t)~(F_MIRROR | F_DIRTY | F_FRESH), __ATOMIC_RELEASE);
    }
}

void nvn_track_dirty_all(uint64_t addr, uint64_t size)
{
    if (!g_ready)
        return;
    uint64_t first, end;
    track_pages(addr, size, &first, &end);
    for (uint64_t p = first; p < end && p / CHUNK_PAGES < g_nchunks; p++) {
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && (ck->flags[p % CHUNK_PAGES] & F_MIRROR)) {
            __atomic_or_fetch(&ck->flags[p % CHUNK_PAGES], F_DIRTY, __ATOMIC_RELEASE);
            __atomic_store_n(&ck->dirty, 1, __ATOMIC_RELEASE);
        }
    }
    __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
}

uint64_t nvn_track_epoch(void) { return __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE); }

bool nvn_track_any(uint64_t addr, uint64_t size)
{
    if (!g_ready || !size)
        return false;
    uint64_t hp = hos.vm.host_page;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        if (p / CHUNK_PAGES >= g_nchunks)
            return true;
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && (__atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) & F_MIRROR))
            return true;
    }
    return false;
}

bool nvn_track_shadow_set(uint64_t addr, uint64_t size, nvn_track_shadow *s)
{
    if (!g_ready || !size || addr % NVN_SHADOW_UNIT || hos.vm.host_page % NVN_SHADOW_UNIT)
        return false;
    uint64_t per = hos.vm.host_page / NVN_SHADOW_UNIT, first = addr / NVN_SHADOW_UNIT;
    uint64_t end = (addr + size + NVN_SHADOW_UNIT - 1) / NVN_SHADOW_UNIT;
    bool ok = true;
    pthread_mutex_lock(&g_lock);
    for (uint64_t u = first; u < end && u / per / CHUNK_PAGES < g_nchunks; u++) {
        chunk *ck = g_chunks[u / per / CHUNK_PAGES];
        if (!ck)
            continue;
        if (!ck->shadow && s) {
            nvn_track_shadow **v = calloc((size_t)CHUNK_PAGES * per, sizeof *v);
            if (!v) {
                ok = false;
                continue;
            }
            __atomic_store_n(&ck->shadow, v, __ATOMIC_SEQ_CST);
        }
        if (ck->shadow)
            __atomic_store_n(&ck->shadow[u % (CHUNK_PAGES * per)], s, __ATOMIC_SEQ_CST);
    }
    pthread_mutex_unlock(&g_lock);
    /* a hook that loaded the old shadow is counted in g_shadow_busy; one that counts itself later loads NULL */
    while (!s && __atomic_load_n(&g_shadow_busy, __ATOMIC_SEQ_CST))
        ;
    return ok;
}

uint64_t nvn_track_shadow_copies(void) { return __atomic_load_n(&g_shadow_copies, __ATOMIC_RELAXED); }

uint64_t nvn_track_stamp(void) { return __atomic_load_n(&g_stamp, __ATOMIC_ACQUIRE); }

bool nvn_track_cpu_since(uint64_t addr, uint64_t size, uint64_t stamp)
{
    if (!g_ready || !hos.vm.host_page || !size)
        return false;
    uint64_t hp = hos.vm.host_page;
    for (uint64_t p = addr / hp, end = (addr + size + hp - 1) / hp; p < end; p++) {
        if (p / CHUNK_PAGES >= g_nchunks)
            return false;
        chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
        if (ck && __atomic_load_n(&ck->cstamp[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) > stamp)
            return true;
    }
    return false;
}

bool nvn_track_page_dirty(uint64_t addr)
{
    if (!g_ready || !hos.vm.host_page)
        return false;
    uint64_t p = addr / hos.vm.host_page;
    if (p / CHUNK_PAGES >= g_nchunks)
        return false;
    chunk *ck = __atomic_load_n(&g_chunks[p / CHUNK_PAGES], __ATOMIC_ACQUIRE);
    uint8_t fl = ck ? __atomic_load_n(&ck->flags[p % CHUNK_PAGES], __ATOMIC_ACQUIRE) : 0;
    return (fl & F_MIRROR) && (fl & F_DIRTY);
}

/**
 * @brief Arms the pages [first, last) of chunk ck (global page numbers from base) that the policy lets the guest write,
 * so the next write to them faults and dirties them again. Runs of pages the guest cannot write are left unarmed: only a
 * map change alters them.
 */
static void arm(chunk *ck, uint64_t base, uint32_t first, uint32_t last)
{
    rl_vm *vm = &hos.vm;
    uint64_t hp = vm->host_page;
    for (uint32_t k = first; k < last;) {
        if (!rl_vm_host_writable(vm, (base + k) * hp)) {
            k++;
            continue;
        }
        uint32_t e = k;
        while (e < last && rl_vm_host_writable(vm, (base + e) * hp))
            e++;
        for (uint32_t j = k; j < e; j++)
            __atomic_or_fetch(&ck->flags[j], F_EVER | F_ON, __ATOMIC_RELEASE);
        rl_vm_host_watch(vm, (base + k) * hp, (uint64_t)(e - k) * hp, true);
        k = e;
    }
}

void nvn_track_collect(void (*run)(void *user, uint64_t addr, uint64_t size, bool fresh), void *user)
{
    if (!g_ready)
        return;
    uint64_t hp = hos.vm.host_page;
    for (uint64_t c = 0; c < g_nchunks; c++) {
        chunk *ck = __atomic_load_n(&g_chunks[c], __ATOMIC_ACQUIRE);
        if (!ck || !__atomic_exchange_n(&ck->dirty, 0, __ATOMIC_ACQ_REL))
            continue;
        for (uint32_t i = 0; i < CHUNK_PAGES;) {
            uint8_t fl = __atomic_load_n(&ck->flags[i], __ATOMIC_ACQUIRE);
            if (!(fl & F_MIRROR) || !(fl & F_DIRTY)) {
                i++;
                continue;
            }
            bool fresh = fl & F_FRESH;
            uint32_t e = i + 1;
            while (e < CHUNK_PAGES) {
                uint8_t f2 = __atomic_load_n(&ck->flags[e], __ATOMIC_ACQUIRE);
                if (!(f2 & F_MIRROR) || !(f2 & F_DIRTY) || !!(f2 & F_FRESH) != fresh)
                    break;
                e++;
            }
            for (uint32_t j = i; j < e; j++)
                __atomic_and_fetch(&ck->flags[j], (uint8_t)~(F_DIRTY | F_FRESH), __ATOMIC_RELEASE);
            arm(ck, c * CHUNK_PAGES, i, e);
            run(user, (c * CHUNK_PAGES + i) * hp, (uint64_t)(e - i) * hp, fresh);
            i = e;
        }
    }
}

static void (*write_window_hook)(uint64_t page);

void nvn_track_write_window_hook(void (*fn)(uint64_t page)) { write_window_hook = fn; }

/** @brief The part of s inside [lo, hi), as [*a, *b); false when empty. */
static bool seg_clip(const nvn_rw_seg *s, uint64_t lo, uint64_t hi, uint64_t *a, uint64_t *b)
{
    *a = s->addr > lo ? s->addr : lo;
    *b = s->addr + s->n < hi ? s->addr + s->n : hi;
    return *a < *b;
}

/** @brief Writes segs[i, j) clipped to the host page at p (one page), armed or as is; see nvn_track_write. */
static void write_page(uint8_t *mem, const nvn_rw_seg *segs, uint32_t i, uint32_t j, uint64_t p, nvn_rw_count *out,
                       uint64_t *stamp)
{
    rl_vm *vm = &hos.vm;
    uint64_t hp = vm->host_page, e = p + hp, a, b;
    chunk *ck = NULL;
    if (g_ready && hp && mem == vm->base && p / hp / CHUNK_PAGES < g_nchunks)
        ck = __atomic_load_n(&g_chunks[p / hp / CHUNK_PAGES], __ATOMIC_ACQUIRE);
    uint32_t pi = (uint32_t)(p / hp % CHUNK_PAGES);
    uint8_t fl = ck ? __atomic_load_n(&ck->flags[pi], __ATOMIC_ACQUIRE) : 0;
    bool armed = (fl & F_MIRROR) && (fl & F_ON) && rl_vm_host_writable(vm, p);
    static _Thread_local uint8_t *snap;
    static _Thread_local uint64_t snap_size;
    if (armed && snap_size < hp) {
        uint8_t *n = realloc(snap, hp);
        armed = n != NULL;
        if (n) {
            snap = n;
            snap_size = hp;
        }
    }
    if (armed) {
        pthread_mutex_lock(&vm->lock);
        memcpy(snap, mem + p, hp);
        armed = rl_vm_host_access(vm, p, hp, true) == 0;
        if (!armed)
            pthread_mutex_unlock(&vm->lock);
    }
    /* Not armed (or it could not be opened): written as is; an armed page that still faults is a guest-visible write
     * the hook dirties, as before. */
    for (uint32_t k = i; k < j; k++)
        if (seg_clip(&segs[k], p, e, &a, &b))
            memmove(mem + a, segs[k].src + (a - segs[k].addr), b - a);
    if (!armed) {
        out->plain++;
        return;
    }
    if (write_window_hook)
        write_window_hook(p);
    rl_vm_host_watch(vm, p, hp, true);
    pthread_mutex_unlock(&vm->lock);
    /* Read-only again: a guest write from here faults. One that ran while the page was open changed bytes the
     * segments did not write, or bytes they wrote after they wrote them; one before that the segments wrote over, as
     * a device write after it would. */
    bool raced = false;
    uint64_t at = p;
    for (uint32_t k = i; k < j && !raced; k++) {
        if (!seg_clip(&segs[k], p, e, &a, &b))
            continue;
        raced = memcmp(mem + at, snap + (at - p), a - at) || memcmp(mem + a, segs[k].src + (a - segs[k].addr), b - a);
        at = b;
    }
    raced = raced || memcmp(mem + at, snap + (at - p), e - at);
    if (!*stamp)
        *stamp = __atomic_add_fetch(&g_stamp, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&ck->stamp[pi], *stamp, __ATOMIC_RELEASE);
    __atomic_store_n(&ck->cstamp[pi], *stamp, __ATOMIC_RELEASE);
    if (raced) {
        __atomic_or_fetch(&ck->flags[pi], F_DIRTY, __ATOMIC_RELEASE);
        __atomic_store_n(&ck->dirty, 1, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
        out->raced++;
    }
    out->armed++;
}

void nvn_track_write(uint8_t *mem, const nvn_rw_seg *segs, uint32_t nsegs, nvn_rw_count *out)
{
    uint64_t hp = hos.vm.host_page ? hos.vm.host_page : 4096, prev = 0;
    bool sorted = true;
    for (uint32_t k = 0; k < nsegs && sorted; k++) {
        if (!segs[k].n)
            continue;
        sorted = segs[k].addr >= prev;
        prev = segs[k].addr + segs[k].n;
    }
    if (!sorted) {
        for (uint32_t k = 0; k < nsegs; k++)
            nvn_track_write(mem, &segs[k], 1, out);
        return;
    }
    uint64_t stamp = 0, lo = UINT64_MAX, hi = 0;
    uint32_t i = 0;
    while (i < nsegs && !segs[i].n)
        i++;
    uint64_t pos = i < nsegs ? segs[i].addr : 0;
    while (i < nsegs) {
        uint64_t p = pos / hp * hp, e = p + hp;
        uint32_t j = i;
        while (j < nsegs && segs[j].addr < e)
            j++;
        uint64_t armed = out->armed;
        write_page(mem, segs, i, j, p, out, &stamp);
        if (out->armed != armed) {
            lo = p < lo ? p : lo;
            hi = e > hi ? e : hi;
        }
        while (i < nsegs && (!segs[i].n || segs[i].addr + segs[i].n <= e))
            i++;
        if (i < nsegs)
            pos = segs[i].addr > e ? segs[i].addr : e;
    }
    if (hi > lo)
        log_range(lo, hi);
}

#define WW_RANGES 8u

static struct {
    uint64_t lo[WW_RANGES], hi[WW_RANGES];
    uint32_t n, hits;
} ww;
static pthread_once_t ww_once = PTHREAD_ONCE_INIT;

bool nvn_wwatch_parse(const char *e)
{
    ww.n = 0;
    for (const char *at = e; *at;) {
        char *end;
        uint64_t a = strtoull(at, &end, 0), n = *end == ':' ? strtoull(end + 1, &end, 0) : 0;
        if ((*end && *end != ',') || !n || ww.n == WW_RANGES) {
            rl_log(RL_LOG_WARN, "nvn", "RELIFT_GUEST_WRITE_WATCH \"%s\" is not up to %u <addr>:<len>, comma separated; the "
                   "watch is off", e, WW_RANGES);
            ww.n = 0;
            return false;
        }
        nvn_wwatch_add(a, n);
        at = *end ? end + 1 : end;
    }
    return ww.n != 0;
}

static void ww_init(void)
{
    const char *e = getenv("RELIFT_GUEST_WRITE_WATCH");
    if (e && *e)
        nvn_wwatch_parse(e);
}

void nvn_wwatch_set(uint64_t addr, uint64_t len)
{
    pthread_once(&ww_once, ww_init);
    ww.n = 0;
    __atomic_store_n(&ww.hits, 0, __ATOMIC_RELAXED);
    if (len)
        nvn_wwatch_add(addr, len);
}

void nvn_wwatch_add(uint64_t addr, uint64_t len)
{
    if (!len || ww.n == WW_RANGES)
        return;
    ww.lo[ww.n] = addr;
    ww.hi[ww.n++] = addr + len;
    rl_log(RL_LOG_INFO, "nvn", "guest write watch: [0x%" PRIx64 ", 0x%" PRIx64 ")", addr, addr + len);
}

uint32_t nvn_wwatch_hits(void) { return __atomic_load_n(&ww.hits, __ATOMIC_RELAXED); }

bool nvn_wwatch_note(uint64_t guest, uint64_t size, const char *what)
{
    pthread_once(&ww_once, ww_init);
    if (!size)
        return false;
    bool hit = false;
    for (uint32_t i = 0; i < ww.n && !hit; i++)
        hit = guest < ww.hi[i] && guest + size > ww.lo[i];
    if (!hit)
        return false;
    if (__atomic_fetch_add(&ww.hits, 1, __ATOMIC_RELAXED) < 2000)
        rl_log(RL_LOG_WARN, "nvn", "guest write watch: %s writes [0x%" PRIx64 ", 0x%" PRIx64 ") (noted from host %p)",
               what, guest, guest + size, __builtin_return_address(0));
    return true;
}
