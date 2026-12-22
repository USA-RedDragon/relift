/**
 * @file kobj.c
 * @brief Kernel objects, the handle table, events and the blocking primitive.
 *
 * Handle encoding and event rules follow Ryujinx (MIT) KHandleTable,
 * KReadableEvent and KWritableEvent.
 */
#include "hos.h"
#include "timed_wake.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

hos_process hos;

#define WAKE_QUEUE 64

/**
 * @brief The host wakes this host thread queued while it held hos.lock
 * (hos_signal), issued when it lets the lock go: a thread woken under the
 * lock would only wake to sleep again on it. depth counts hos_lock calls.
 */
static _Thread_local struct {
    int depth;
    int n;
    hos_thread *q[WAKE_QUEUE];
} g_wq;

#define LOCK_SPIN_NS 10000ull

static uint64_t g_lock_waits;

uint64_t hos_lock_waits(void) { return __atomic_load_n(&g_lock_waits, __ATOMIC_RELAXED); }

static bool spin_begin(void);
static void spin_end(void);
static void spin_hint(void);

static void lock_slow(void)
{
    if (spin_begin()) {
        uint64_t end = rl_clock_ns() + LOCK_SPIN_NS;
        do {
            for (int i = 0; i < 8; i++)
                spin_hint();
            if (pthread_mutex_trylock(&hos.lock) == 0) {
                spin_end();
                return;
            }
        } while (rl_clock_ns() < end);
        spin_end();
    }
    __atomic_add_fetch(&g_lock_waits, 1, __ATOMIC_RELAXED);
    pthread_mutex_lock(&hos.lock);
}

static void relock(void)
{
    if (pthread_mutex_trylock(&hos.lock) != 0)
        lock_slow();
}

void hos_lock(void)
{
    relock();
    g_wq.depth++;
}

static uint64_t g_host_wakes;

uint64_t hos_host_wakes(void) { return __atomic_load_n(&g_host_wakes, __ATOMIC_RELAXED); }

static void signal_thread(hos_thread *t)
{
    __atomic_store_n(&t->park, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&t->sleeping, __ATOMIC_SEQ_CST))
        return;
#if defined(_WIN32)
    rl_timed_wake_signal(t->timed_wake);
#endif
    __atomic_add_fetch(&g_host_wakes, 1, __ATOMIC_RELAXED);
    pthread_cond_signal(&t->cv);
}

static void signal_queued(int n, hos_thread *const *q)
{
    for (int i = 0; i < n; i++) {
        signal_thread(q[i]);
        hos_kobj_unref(&q[i]->obj);
    }
}

void hos_unlock(void)
{
    if (g_wq.depth > 0 && --g_wq.depth == 0 && g_wq.n) {
        hos_thread *q[WAKE_QUEUE];
        int n = g_wq.n;
        memcpy(q, g_wq.q, sizeof q[0] * (size_t)n);
        g_wq.n = 0;
        pthread_mutex_unlock(&hos.lock);
        signal_queued(n, q);
        return;
    }
    pthread_mutex_unlock(&hos.lock);
}

int hos_lock_drop(void)
{
    int depth = g_wq.depth;
    for (int i = 0; i < depth; i++)
        hos_unlock();
    return depth;
}

void hos_lock_retake(int depth)
{
    for (int i = 0; i < depth; i++)
        hos_lock();
}

static int64_t mono_ns(void);

void hos_signal(hos_thread *t)
{
    if (__atomic_load_n(&hos_block_span, __ATOMIC_ACQUIRE) && t->block_ns && t->wait_kind == HW_MUTEX &&
        t->wake_ns && !t->signal_ns)
        t->signal_ns = mono_ns();
    if (g_wq.depth == 0) {
        signal_thread(t);
        return;
    }
    for (int i = 0; i < g_wq.n; i++)
        if (g_wq.q[i] == t)
            return;
    if (g_wq.n == WAKE_QUEUE)
        hos_signal_now();
    hos_kobj_ref(&t->obj);
    g_wq.q[g_wq.n++] = t;
}

void hos_signal_now(void)
{
    int n = g_wq.n;
    g_wq.n = 0;
    signal_queued(n, g_wq.q);
}

void hos_cv_wait(pthread_cond_t *cv)
{
    hos_signal_now();
    pthread_cond_wait(cv, &hos.lock);
}

void hos_kobj_init(hos_kobj *o, uint32_t type, void (*destroy)(hos_kobj *))
{
    o->type = type;
    o->refs = 1;
    o->destroy = destroy;
}

void hos_kobj_ref(hos_kobj *o)
{
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED);
}

void hos_kobj_unref(hos_kobj *o)
{
    if (o && __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL) == 0 && o->destroy)
        o->destroy(o);
}

rl_result hos_handle_add(hos_kobj *o, uint32_t *out)
{
    for (uint32_t i = 0; i < HOS_HANDLES; i++) {
        if (hos.handles[i])
            continue;
        if (++hos.next_handle_id >= 0x8000 || hos.next_handle_id == 0)
            hos.next_handle_id = 1;
        hos.handles[i] = o;
        hos.handle_ids[i] = hos.next_handle_id;
        hos_kobj_ref(o);
        *out = ((uint32_t)hos.next_handle_id << 15) | i;
        return KR_SUCCESS;
    }
    return KR_HANDLE_TABLE_FULL;
}

static int slot_of(uint32_t h)
{
    uint32_t i = h & 0x7FFF, id = (h >> 15) & 0x7FFF;
    if ((h >> 30) || i >= HOS_HANDLES || id == 0 || !hos.handles[i] || hos.handle_ids[i] != id)
        return -1;
    return (int)i;
}

hos_kobj *hos_handle_get(uint32_t h, uint32_t type)
{
    hos_kobj *o = NULL;
    if (h == HOS_CUR_THREAD) {
        hos_thread *t = hos_current();
        o = t ? &t->obj : NULL;
    } else {
        int s = slot_of(h);
        if (s >= 0)
            o = hos.handles[s];
    }
    if (!o || (type && o->type != type))
        return NULL;
    hos_kobj_ref(o);
    return o;
}

hos_kobj *hos_handle_remove(uint32_t h)
{
    int s = slot_of(h);
    if (s < 0)
        return NULL;
    hos_kobj *o = hos.handles[s];
    hos.handles[s] = NULL;
    hos.handle_ids[s] = 0;
    return o;
}

uint32_t hos_handle_count(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < HOS_HANDLES; i++)
        n += hos.handles[i] != NULL;
    return n;
}

static void revent_destroy(hos_kobj *o) { free(o); }

static void wevent_destroy(hos_kobj *o)
{
    hos_wevent *w = (hos_wevent *)o;
    hos_kobj_unref(&w->r->obj);
    free(w);
}

hos_revent *rl_hos_event_create(void)
{
    hos_revent *e = calloc(1, sizeof *e);
    if (e)
        hos_kobj_init(&e->obj, KOBJ_READABLE_EVENT, revent_destroy);
    return e;
}

void rl_hos_event_signal(hos_revent *e)
{
    hos_lock();
    if (!e->signaled) {
        e->signaled = true;
        hos_sync_signal(&e->obj);
    }
    hos_unlock();
}

void rl_hos_event_clear(hos_revent *e)
{
    hos_lock();
    e->signaled = false;
    hos_unlock();
}

rl_result hos_create_event(uint32_t *wh, uint32_t *rh)
{
    hos_revent *r = rl_hos_event_create();
    hos_wevent *w = calloc(1, sizeof *w);
    if (!r || !w) {
        free(r);
        free(w);
        return KR_OUT_OF_RESOURCE;
    }
    hos_kobj_init(&w->obj, KOBJ_WRITABLE_EVENT, wevent_destroy);
    w->r = r;
    hos_lock();
    rl_result rc = hos_handle_add(&w->obj, wh);
    if (rc == KR_SUCCESS) {
        rc = hos_handle_add(&r->obj, rh);
        if (rc != KR_SUCCESS) {
            hos_handle_remove(*wh);
            hos_kobj_unref(&w->obj);
        }
    }
    hos_unlock();
    hos_kobj_unref(&w->obj);
    return rc;
}

rl_result hos_signal_event(uint32_t h)
{
    hos_lock();
    hos_kobj *o = hos_handle_get(h, KOBJ_WRITABLE_EVENT);
    if (!o) {
        hos_unlock();
        return KR_INVALID_HANDLE;
    }
    hos_revent *r = ((hos_wevent *)o)->r;
    if (!r->signaled) {
        r->signaled = true;
        hos_sync_signal(&r->obj);
    }
    hos_unlock();
    hos_kobj_unref(o);
    return KR_SUCCESS;
}

static hos_revent *event_of(hos_kobj *o)
{
    if (o->type == KOBJ_WRITABLE_EVENT)
        return ((hos_wevent *)o)->r;
    if (o->type == KOBJ_READABLE_EVENT)
        return (hos_revent *)o;
    return NULL;
}

rl_result hos_clear_event(uint32_t h)
{
    hos_lock();
    hos_kobj *o = hos_handle_get(h, 0);
    hos_revent *r = o ? event_of(o) : NULL;
    if (r)
        r->signaled = false;
    hos_unlock();
    if (o)
        hos_kobj_unref(o);
    return r ? KR_SUCCESS : KR_INVALID_HANDLE;
}

rl_result hos_reset_signal(uint32_t h)
{
    rl_result rc;
    hos_lock();
    hos_kobj *o = hos_handle_get(h, KOBJ_READABLE_EVENT);
    if (!o) {
        rc = KR_INVALID_HANDLE;
    } else if (!((hos_revent *)o)->signaled) {
        rc = KR_INVALID_STATE;
    } else {
        ((hos_revent *)o)->signaled = false;
        rc = KR_SUCCESS;
    }
    hos_unlock();
    if (o)
        hos_kobj_unref(o);
    return rc;
}

static bool is_signaled(hos_kobj *o)
{
    switch (o->type) {
    case KOBJ_READABLE_EVENT:
        return ((hos_revent *)o)->signaled;
    case KOBJ_THREAD:
        return ((hos_thread *)o)->state == HT_EXITED;
    default:
        return false;
    }
}

void hos_sync_signal(hos_kobj *o)
{
    if (!is_signaled(o))
        return;
    for (hos_thread *t = hos.threads; t; t = t->next_all) {
        if (t->wait_kind != HW_SYNC || t->woken)
            continue;
        for (int32_t i = 0; i < t->wait_count; i++)
            if (t->wait_objs[i] == o) {
                t->sync_index = i;
                hos_wake(t, KR_SUCCESS);
                break;
            }
    }
}

void (*hos_block_span)(int64_t lo, int64_t mid, int64_t hi);

/** @brief The host's monotonic clock in ns, for hos_block_span. */
static int64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/** @brief Wakes of blocked guest threads since boot: the hang watch's sign of progress (hos_wakes). */
static uint64_t g_wakes;

uint64_t hos_wakes(void) { return __atomic_load_n(&g_wakes, __ATOMIC_RELAXED); }

void hos_wake(hos_thread *t, rl_result r)
{
    __atomic_add_fetch(&g_wakes, 1, __ATOMIC_RELAXED);
    t->wait_result = r;
    t->woken = true;
    t->deadline = 0;
    if (__atomic_load_n(&hos_block_span, __ATOMIC_ACQUIRE)) {
        t->wake_ns = mono_ns();
        if (t->block_ns && t->wait_kind == HW_MUTEX) {
            hos_thread *from = hos_current();
            t->wake_id = from ? from->id : 0;
            t->wake_lr = from && from->rt && from->rt->ctx ? from->rt->ctx->x[30] : 0;
        }
    }
    if (hos.sched.free || hos.sched.fixed || t->host_wait_depth)
        hos_signal(t);
    if (!t->host_wait_depth)
        hos_sched_ready(t);
}

static void spin_hint(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ volatile("yield" ::: "memory");
#endif
}

static int32_t g_spinners;

static bool spin_begin(void)
{
    int32_t n = __atomic_load_n(&g_spinners, __ATOMIC_RELAXED);
    while (n < hos.sched.park_spinners_max)
        if (__atomic_compare_exchange_n(&g_spinners, &n, n + 1, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return true;
    return false;
}

static void spin_end(void) { __atomic_sub_fetch(&g_spinners, 1, __ATOMIC_RELAXED); }

static bool park_spin(hos_thread *t, uint64_t deadline, int *round)
{
    hos_signal_now();
    uint64_t spin = hos.sched.park_spin_ns;
    if ((*round)++ == 0 && spin && spin_begin()) {
        __atomic_store_n(&t->park, 0, __ATOMIC_RELAXED);
        uint64_t end = rl_clock_ns() + spin;
        if (deadline && deadline < end)
            end = deadline;
        pthread_mutex_unlock(&hos.lock);
        while (!__atomic_load_n(&t->park, __ATOMIC_ACQUIRE) && rl_clock_ns() < end)
            for (int i = 0; i < 8; i++)
                spin_hint();
        spin_end();
        relock();
        return true;
    }
    return false;
}

void hos_park(hos_thread *t, int *round)
{
    if (park_spin(t, 0, round))
        return;
    __atomic_store_n(&t->sleeping, 1, __ATOMIC_SEQ_CST);
    pthread_cond_wait(&t->cv, &hos.lock);
    __atomic_store_n(&t->sleeping, 0, __ATOMIC_RELAXED);
}

static bool timed_sleep(hos_thread *t, uint64_t deadline)
{
#if defined(_WIN32) || defined(__APPLE__)
    uint64_t now = rl_clock_ns();
    if (now >= deadline)
        return false;
#endif
#if defined(_WIN32)
    uint64_t rel = deadline - now;
    if (t->timed_wake) {
        pthread_mutex_unlock(&hos.lock);
        rl_timed_wake_wait(t->timed_wake, rel);
        relock();
        return true;
    }
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return false;
    uint64_t sub = (uint64_t)ts.tv_nsec + rel % 1000000000ull;
    ts.tv_sec += (time_t)(rel / 1000000000ull + sub / 1000000000ull);
    ts.tv_nsec = (long)(sub % 1000000000ull);
    pthread_cond_timedwait(&t->cv, &hos.lock, &ts);
#elif defined(__APPLE__)
    uint64_t rel = deadline - now;
    struct timespec ts = { (time_t)(rel / 1000000000ull), (long)(rel % 1000000000ull) };
    pthread_cond_timedwait_relative_np(&t->cv, &hos.lock, &ts);
#else
    struct timespec ts = { (time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull) };
    pthread_cond_timedwait(&t->cv, &hos.lock, &ts);
#endif
    return true;
}

static bool wait_woken(hos_thread *t, int64_t timeout_ns)
{
    int round = 0;
    if (hos.sched.fixed) {
        hos_fs_set_deadline(t, timeout_ns);
        while (!t->woken && !t->expired)
            hos_park(t, &round);
        t->deadline = 0;
        return t->woken;
    }
    if (timeout_ns < 0) {
        while (!t->woken)
            hos_park(t, &round);
        return true;
    }
    uint64_t deadline = rl_clock_ns() + (uint64_t)timeout_ns;
    while (!t->woken) {
        uint64_t now = rl_clock_ns();
        if (now >= deadline)
            return false;
        if (park_spin(t, deadline, &round))
            continue;
        __atomic_store_n(&t->sleeping, 1, __ATOMIC_SEQ_CST);
        bool ok = timed_sleep(t, deadline);
        __atomic_store_n(&t->sleeping, 0, __ATOMIC_RELAXED);
        if (!ok)
            return false;
    }
    return true;
}

bool hos_block(hos_thread *t, int64_t timeout_ns)
{
    void (*span)(int64_t, int64_t, int64_t) = __atomic_load_n(&hos_block_span, __ATOMIC_ACQUIRE);
    int64_t lo = mono_ns();
    t->block_ns = lo;
    t->wake_ns = 0;
    if (span) {
        t->block_owner = t->wait_kind == HW_MUTEX && t->mutex_owner ? t->mutex_owner->id : 0;
        t->wake_id = t->wake_lr = 0;
        t->signal_ns = 0;
    }
    hos_sched_unready(t);
    bool woken = wait_woken(t, timeout_ns);
    t->block_ns = 0;
    int64_t mid = span ? (woken && t->wake_ns ? t->wake_ns : mono_ns()) : 0;
    if (!t->host_wait_depth) {
        hos_sched_ready(t);
        hos_sched_run(t);
    }
    if (span)
        span(lo, mid, mono_ns());
    return woken;
}

rl_result hos_wait_sync(int32_t *index, uint64_t handles_addr, int32_t count, int64_t timeout)
{
    hos_thread *t = hos_current();
    uint32_t hs[HOS_WAIT_MAX];
    *index = 0;
    if (count < 0 || count > HOS_WAIT_MAX)
        return KR_MAXIMUM_EXCEEDED;
    if (count && (handles_addr & 3))
        return KR_USER_COPY_FAILED;
    hos_lock();
    for (int32_t i = 0; i < count; i++)
        if (!hos_read_u32(handles_addr + 4u * (uint32_t)i, &hs[i])) {
            hos_unlock();
            return KR_USER_COPY_FAILED;
        }
    int32_t n = 0;
    rl_result rc = KR_SUCCESS;
    for (; n < count; n++) {
        hos_kobj *o = hos_handle_get(hs[n], 0);
        if (!o || (o->type != KOBJ_READABLE_EVENT && o->type != KOBJ_THREAD)) {
            if (o)
                hos_kobj_unref(o);
            rc = KR_INVALID_HANDLE;
            break;
        }
        t->wait_objs[n] = o;
    }
    if (rc == KR_SUCCESS) {
        t->wait_count = n;
        if (t->cancel_pending) {
            t->cancel_pending = false;
            rc = KR_CANCELLED;
        } else {
            int32_t ready = -1;
            for (int32_t i = 0; i < n && ready < 0; i++)
                if (is_signaled(t->wait_objs[i]))
                    ready = i;
            if (ready >= 0) {
                *index = ready;
            } else if (timeout == 0) {
                rc = KR_TIMED_OUT;
            } else {
                t->woken = false;
                t->wait_kind = HW_SYNC;
                t->wait_result = KR_TIMED_OUT;
                hos_block(t, timeout);
                t->wait_kind = HW_NONE;
                rc = t->woken ? t->wait_result : KR_TIMED_OUT;
                if (rc == KR_SUCCESS)
                    *index = t->sync_index;
                else if (rc == KR_CANCELLED)
                    *index = -1;
                t->woken = false;
            }
        }
    }
    t->wait_count = 0;
    hos_unlock();
    for (int32_t i = 0; i < n; i++)
        hos_kobj_unref(t->wait_objs[i]);
    return rc;
}

rl_result hos_cancel_sync(uint32_t h)
{
    hos_lock();
    hos_thread *t = hos_thread_get(h);
    if (!t) {
        hos_unlock();
        return KR_INVALID_HANDLE;
    }
    if (t->wait_kind == HW_SYNC && !t->woken)
        hos_wake(t, KR_CANCELLED);
    else
        t->cancel_pending = true;
    hos_unlock();
    hos_kobj_unref(&t->obj);
    return KR_SUCCESS;
}

bool hos_read_u32(uint64_t addr, uint32_t *v)
{
    if ((addr & 3) || !rl_vm_contains(&hos.vm, addr, 4))
        return false;
    rl_vm_block b = rl_vm_query(&hos.vm, addr);
    if (!((uint32_t)b.tag & MS_MAPPED) || !(b.perm & RL_VM_R))
        return false;
    *v = __atomic_load_n((uint32_t *)(void *)(hos.vm.base + addr), __ATOMIC_SEQ_CST);
    return true;
}

bool hos_read_u64(uint64_t addr, uint64_t *v)
{
    if ((addr & 7) || !rl_vm_contains(&hos.vm, addr, 8))
        return false;
    rl_vm_block b = rl_vm_query(&hos.vm, addr);
    if (!((uint32_t)b.tag & MS_MAPPED) || !(b.perm & RL_VM_R))
        return false;
    *v = __atomic_load_n((uint64_t *)(void *)(hos.vm.base + addr), __ATOMIC_SEQ_CST);
    return true;
}

size_t hos_frame_chain(uint64_t fp, uint64_t *lrs, size_t max)
{
    size_t n = 0;
    while (n < max && fp) {
        uint64_t next, lr;
        if (!hos_read_u64(fp, &next) || !hos_read_u64(fp + 8, &lr))
            break;
        lrs[n++] = lr;
        if (next <= fp)
            break;
        fp = next;
    }
    return n;
}

bool hos_writable_u32(uint64_t addr)
{
    if ((addr & 3) || !rl_vm_contains(&hos.vm, addr, 4))
        return false;
    rl_vm_block b = rl_vm_query(&hos.vm, addr);
    return ((uint32_t)b.tag & MS_MAPPED) && (b.perm & RL_VM_W);
}

bool hos_write_u32(uint64_t addr, uint32_t v)
{
    if (!hos_writable_u32(addr))
        return false;
    __atomic_store_n((uint32_t *)(void *)(hos.vm.base + addr), v, __ATOMIC_SEQ_CST);
    rl_dirty_mark_vm(&hos.vm, addr, 4);
    return true;
}

bool hos_cas_u32(uint64_t addr, uint32_t *expected, uint32_t desired)
{
    if (!hos_writable_u32(addr))
        return false;
    bool ok = __atomic_compare_exchange_n((uint32_t *)(void *)(hos.vm.base + addr), expected, desired, 0, __ATOMIC_SEQ_CST,
                                          __ATOMIC_SEQ_CST);
    if (ok)
        rl_dirty_mark_vm(&hos.vm, addr, 4);
    return ok;
}
