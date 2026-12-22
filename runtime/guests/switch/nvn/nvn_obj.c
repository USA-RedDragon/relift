#include "nvn_memory.h"
/**
 * @file nvn_obj.c
 * @brief relift's NVN2 objects: the state behind each device, queue, memory
 * pool, buffer, sync, texture, sampler, pool of descriptors and window the
 * game initializes, found by the guest address of its NVN object.
 *
 * The game owns the object memory; relift keeps its own state in a table and
 * never reads or writes the driver's layout of these objects. Builders stay
 * the driver's (nvn_driver.c), and relift reads them through the driver's
 * getters.
 */
#include "nvn_priv.h"
#ifdef RL_NVN_OBJ_TEST_HOOK
#include "nvn_obj_test_hook.h"
#endif
#include <relift/finish.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#if defined(_WIN32)
#include <malloc.h>
#endif

/* Every lock here is held for a few loads and stores, and the game's job threads make and finalize buffers on several
 * cores at once: a lock that spins before it sleeps saves each of them a futex sleep and wake. */
#ifdef PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP
#define OBJ_LOCK_INIT PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP
#else
#define OBJ_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#endif

#define MAP_MIN 64u

#define GONE_RING 512u

typedef struct obj_tbl {
    uint32_t cap;
    nvn_obj *slots[];
} obj_tbl;

static struct {
    pthread_mutex_t lock;
    /** @brief The open-addressed table; replaced whole when it grows. Readers load it and its slots without the lock. */
    obj_tbl *tbl;
    uint32_t used, filled;
    /** @brief The last objects removed: address, kind, how, guest thread and time, newest at gone_next - 1. */
    struct {
        uint64_t addr, tid;
        int64_t ns;
        uint32_t kind, how;
    } gone[GONE_RING];
    uint32_t gone_next;
    uint64_t serials;
    uint64_t pools_removed;
} objs = { .lock = OBJ_LOCK_INIT };

/*
 * Lookups read the table without the lock. Memory a reader may still be reading (an object whose last reference went,
 * a table replaced by a larger one) is retired, not freed: it is freed once every thread inside a lookup entered it
 * after the retirement (each such thread announces the epoch it read).
 */
typedef struct obj_reader {
    uint64_t epoch;
    struct obj_reader *next;
} __attribute__((aligned(64))) obj_reader;

typedef struct obj_retired {
    void *p;
    uint64_t tag;
    struct obj_retired *next;
} obj_retired;

#define RETIRE_BATCH 64u

static uint64_t epoch = 1;
static obj_reader *readers;
static _Thread_local obj_reader *me;
static pthread_mutex_t retire_lock = OBJ_LOCK_INIT;
static obj_retired *retired;
static uint32_t n_retired;

static obj_reader *reader_enter(uint64_t *prev)
{
    obj_reader *r = me;
    if (__builtin_expect(!r, 0)) {
#if defined(_WIN32)
        r = _aligned_malloc(sizeof *r, 64); /* a reader lives as long as its thread's process: never freed */
#else
        r = aligned_alloc(64, sizeof *r);
#endif
        if (!r) {
            rl_emergency_report("NVN object reader allocation failed");
            abort();
        }
        r->epoch = 0;
        r->next = __atomic_load_n(&readers, __ATOMIC_RELAXED);
        while (!__atomic_compare_exchange_n(&readers, &r->next, r, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            ;
        me = r;
    }
    *prev = r->epoch;
    if (!*prev) {
        __atomic_store_n(&r->epoch, __atomic_load_n(&epoch, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
    return r;
}

/** @brief Ends a lookup; one nested in another (a signal handler's) keeps the outer one's epoch. */
static void reader_leave(obj_reader *r, uint64_t prev)
{
    if (!prev)
        __atomic_store_n(&r->epoch, 0, __ATOMIC_RELEASE);
}

/** @brief Frees p once no lookup that may have seen it is still running; p is unreachable from the table. */
static void retire(void *p)
{
    obj_retired *n = malloc(sizeof *n);
    if (!n)
        rl_stop("nvn", "cannot allocate an object retirement record");
    n->p = p;
    n->tag = __atomic_fetch_add(&epoch, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_lock(&retire_lock);
    n->next = retired;
    retired = n;
    if (++n_retired >= RETIRE_BATCH) {
        uint64_t low = UINT64_MAX;
        for (obj_reader *r = __atomic_load_n(&readers, __ATOMIC_ACQUIRE); r; r = r->next) {
            uint64_t e = __atomic_load_n(&r->epoch, __ATOMIC_SEQ_CST);
            if (e && e < low)
                low = e;
        }
        obj_retired **pp = &retired;
        while (*pp) {
            obj_retired *x = *pp;
            if (x->tag < low) {
                *pp = x->next;
                free(x->p);
                free(x);
                n_retired--;
            } else {
                pp = &x->next;
            }
        }
    }
    pthread_mutex_unlock(&retire_lock);
}

static void note_gone_locked(const nvn_obj *o, uint32_t how, const hos_thread *h, struct timespec ts)
{
    if (o->kind == NVN_POOL)
        __atomic_add_fetch(&objs.pools_removed, 1, __ATOMIC_RELEASE);
    uint32_t i = objs.gone_next++ % GONE_RING;
    objs.gone[i].addr = o->addr;
    objs.gone[i].kind = o->kind;
    objs.gone[i].how = how;
    objs.gone[i].tid = h ? h->id : 0;
    objs.gone[i].ns = (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

bool nvn_obj_gone(uint64_t addr, char *out, size_t n)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now = (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
    bool found = false;
    pthread_mutex_lock(&objs.lock);
    for (uint32_t k = 0; k < GONE_RING && k < objs.gone_next; k++) {
        uint32_t i = (objs.gone_next - 1 - k) % GONE_RING;
        if (objs.gone[i].addr != addr)
            continue;
        snprintf(out, n, "kind %u %s by guest thread %llu %.3f ms ago", objs.gone[i].kind,
                 objs.gone[i].how ? "replaced" : "finalized", (unsigned long long)objs.gone[i].tid,
                 (double)(now - objs.gone[i].ns) / 1e6);
        found = true;
        break;
    }
    pthread_mutex_unlock(&objs.lock);
    return found;
}

static uint32_t hash(uint64_t a) { return (uint32_t)((a >> 3) * 0x9E3779B97F4A7C15ull >> 32); }

/**
 * @brief Rebuilds the table without its tombstones, at four times the live objects: a game that makes and finalizes
 * buffers every frame fills slots with tombstones, and doubling at each rebuild would grow the table without end.
 */
static void grow_locked(void)
{
    obj_tbl *o = objs.tbl;
    uint32_t cap = MAP_MIN;
    while (cap < (objs.used + 1) * 4)
        cap *= 2;
    obj_tbl *t = calloc(1, sizeof *t + cap * sizeof t->slots[0]);
    if (!t)
        return;
    t->cap = cap;
    for (uint32_t i = 0; o && i < o->cap; i++) {
        nvn_obj *e = o->slots[i];
        if (!e || e == NVN_TOMB)
            continue;
        uint32_t k = hash(e->addr) & (cap - 1);
        while (t->slots[k])
            k = (k + 1) & (cap - 1);
        t->slots[k] = e;
    }
    __atomic_store_n(&objs.tbl, t, __ATOMIC_RELEASE);
    if (o)
        retire(o);
    objs.filled = objs.used;
}

nvn_obj *nvn_obj_new(uint64_t addr, uint32_t kind, size_t size)
{
    nvn_obj *o = calloc(1, size);
    if (!o)
        return NULL;
    o->addr = addr;
    o->kind = kind;
    o->refs = 1;
    return o;
}

/**
 * @brief Whether an object of kind decides a texture or sampler's validity (nvn_valid_gen): pools, textures and
 * samplers. Command buffers, syncs and the other objects a game makes every frame do not, so making them does not
 * invalidate the texture checks kept by that generation.
 */
static bool touches_validity(uint32_t kind) { return kind == NVN_POOL || kind == NVN_TEXTURE || kind == NVN_SAMPLER; }

nvn_obj *nvn_obj_publish(nvn_obj *o)
{
    if (!o)
        return NULL;
    uint64_t addr = o->addr;
    pthread_mutex_lock(&objs.lock);
    o->serial = ++objs.serials;
    if (!objs.tbl || (objs.filled + 1) * 2 > objs.tbl->cap)
        grow_locked();
    obj_tbl *t = objs.tbl;
    if (!t) {
        pthread_mutex_unlock(&objs.lock);
        nvn_obj_release(o);
        return NULL;
    }
    nvn_obj *old = NULL;
    uint32_t k = hash(addr) & (t->cap - 1), free_slot = UINT32_MAX;
    for (nvn_obj *e; (e = t->slots[k]) != NULL; k = (k + 1) & (t->cap - 1)) {
        if (e == NVN_TOMB) {
            if (free_slot == UINT32_MAX)
                free_slot = k;
        } else if (e->addr == addr) {
            old = e;
            break;
        }
    }
    /* a pool made where none was can make no kept check false: it only adds storage (RELIFT_NVN_GEN_CUTS) */
    bool adds_only = !old && o->kind == NVN_POOL && nvn_gen_cuts_on();
    if (!adds_only && (touches_validity(o->kind) || (old && touches_validity(old->kind)))) {
        if (old)
            nvn_valid_causes[o->kind == NVN_TEXTURE ? 6 : 7]++;
        nvn_valid_touch_object(o->kind == NVN_TEXTURE && (!old || old->kind == NVN_TEXTURE));
    }
    if (old)
        nvn_texset_note_replaced(addr);
    if (old) {
        __atomic_store_n(&t->slots[k], o, __ATOMIC_RELEASE);
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        note_gone_locked(old, 1, hos_current(), ts);
    } else {
        if (free_slot != UINT32_MAX)
            k = free_slot;
        if (!t->slots[k])
            objs.filled++;
        __atomic_store_n(&t->slots[k], o, __ATOMIC_RELEASE);
        objs.used++;
    }
    pthread_mutex_unlock(&objs.lock);
    if (old)
        nvn_obj_release(old);
    return o;
}

/** @brief Calls per lookup kind (nvn_priv.h), for the lookup line. */
uint64_t nvn_lookups[8];

/** @brief The object at addr in the current table, or NULL; inside a lookup (reader_enter) or under the lock. */
static nvn_obj *find(uint64_t addr)
{
    obj_tbl *t = __atomic_load_n(&objs.tbl, __ATOMIC_ACQUIRE);
    if (!t)
        return NULL;
    uint32_t k = hash(addr) & (t->cap - 1);
    for (nvn_obj *o; (o = __atomic_load_n(&t->slots[k], __ATOMIC_ACQUIRE)) != NULL; k = (k + 1) & (t->cap - 1))
        if (o != NVN_TOMB && o->addr == addr)
            return o;
    return NULL;
}

nvn_obj *nvn_obj_get(uint64_t addr, uint32_t kind)
{
#ifdef RL_NVN_OBJ_TEST_HOOK
    nvn_obj_lookup_for_test(addr, kind);
#endif
    uint64_t prev;
    obj_reader *r = reader_enter(&prev);
    nvn_obj *o = find(addr);
    if (o && kind && o->kind != kind)
        o = NULL;
    reader_leave(r, prev);
    return o;
}

uint64_t nvn_obj_serial(uint64_t addr, uint32_t kind)
{
    uint64_t prev;
    obj_reader *r = reader_enter(&prev);
    nvn_obj *o = find(addr);
    uint64_t serial = o && o->kind == kind ? o->serial : 0;
    reader_leave(r, prev);
    return serial;
}

uint32_t nvn_obj_table_slots(void)
{
    pthread_mutex_lock(&objs.lock);
    uint32_t n = objs.tbl ? objs.tbl->cap : 0;
    pthread_mutex_unlock(&objs.lock);
    return n;
}

uint64_t nvn_obj_pools_removed(void) { return __atomic_load_n(&objs.pools_removed, __ATOMIC_ACQUIRE); }

static uint64_t lookup_retries;

uint64_t nvn_obj_lookup_retries(void) { return __atomic_load_n(&lookup_retries, __ATOMIC_RELAXED); }

nvn_obj *nvn_obj_acquire(uint64_t addr, uint32_t kind)
{
#ifdef RL_NVN_OBJ_TEST_HOOK
    nvn_obj_lookup_for_test(addr, kind);
#endif
    uint64_t prev;
    obj_reader *r = reader_enter(&prev);
    nvn_obj *o;
    for (;;) {
        o = find(addr);
        if (!o || (kind && o->kind != kind)) {
            o = NULL;
            break;
        }
#ifdef RL_NVN_OBJ_TEST_HOOK
        nvn_obj_before_acquire_ref_for_test();
#endif
        uint32_t n = __atomic_load_n(&o->refs, __ATOMIC_ACQUIRE);
        while (n && !__atomic_compare_exchange_n(&o->refs, &n, n + 1, true, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE))
            ;
        /* no references left: it was unlinked first, so the table now holds what replaced it, or nothing */
        if (n)
            break;
        __atomic_add_fetch(&lookup_retries, 1, __ATOMIC_RELAXED);
    }
    reader_leave(r, prev);
    return o;
}

void nvn_obj_release(nvn_obj *o)
{
    if (!o)
        return;
    if (__atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL) != 0)
        return;
    if (o->drop)
        o->drop(o);
    free(o->label);
    retire(o);
}

void nvn_obj_free(nvn_obj *o)
{
    if (!o)
        return;
    bool unlinked = false;
    const hos_thread *h = hos_current();
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    pthread_mutex_lock(&objs.lock);
    obj_tbl *t = objs.tbl;
    for (uint32_t k = t ? hash(o->addr) & (t->cap - 1) : 0; t && t->slots[k]; k = (k + 1) & (t->cap - 1))
        if (t->slots[k] == o) {
            __atomic_store_n(&t->slots[k], NVN_TOMB, __ATOMIC_RELEASE);
            if (touches_validity(o->kind))
                nvn_valid_touch_by(3);
            objs.used--;
            note_gone_locked(o, 0, h, ts);
            unlinked = true;
            break;
        }
    pthread_mutex_unlock(&objs.lock);
    if (unlinked)
        nvn_obj_release(o);
}
