/**
 * @file monitor.c
 * @brief Monitors and identity hashes over the lock word (jobj_int.h): thin locks taken with one compare-and-swap,
 * inflated to a monitor record on contention, on wait, notify and notifyAll, on recursion overflow, and when the
 * object has or gets an identity hash (the record keeps the hash). Every change of a lock word is a compare-and-swap,
 * so a thread that inflates another thread's thin lock records that owner and its count in the record, and the
 * owner's next compare-and-swap fails and finds the record. Records are deflated only by the collector's sweep, with
 * every other thread stopped, when no thread owns, waits on or is entering them; records of dead objects are freed
 * there too.
 *
 * Blocking (entering an owned monitor, wait) parks the thread outside Java code through the lock and park layer
 * (sync.c), so a collection does not wait for it. rl_j_stop_all wakes a blocked thread, which returns without the
 * monitor; a thread that ends releases every monitor it still holds (jobj_release_monitors). An Object.wait of the
 * main thread also returns early once for each posted task that comes due (threads.c). With a single registered environment an untimed wait returns at
 * once, a spurious wakeup Java allows, since no thread could notify it.
 */
#include "jobj_int.h"

#include "core.h"

#include <stdlib.h>
#include <string.h>

static uint32_t *lock_word(rl_j_ref r) { return (uint32_t *)(void *)(jobj_g.base + r + 4); }

static uint32_t lw_load(rl_j_ref r) { return __atomic_load_n(lock_word(r), __ATOMIC_ACQUIRE); }

static bool lw_cas(rl_j_ref r, uint32_t old, uint32_t v)
{
    return __atomic_compare_exchange_n(lock_word(r), &old, v, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static uint32_t thin(uint32_t id, uint32_t count)
{
    return id << JOBJ_LW_OWNER_SHIFT | count << JOBJ_LW_COUNT_SHIFT | JOBJ_LW_THIN;
}

jobj_monitor *jobj_monitor_at(uint32_t index)
{
    return &jobj_g.mon_chunks[index / JOBJ_MON_CHUNK][index % JOBJ_MON_CHUNK];
}

static uint32_t monitor_new(rl_j_ref obj, uint32_t hash, rl_j_env *owner, uint32_t count)
{
    jobj_lock_take(&jobj_g.mon_lock);
    uint32_t idx = 0;
    if (jobj_g.mon_free_count) {
        idx = jobj_g.mon_free[--jobj_g.mon_free_count];
    } else {
        if (!jobj_g.mon_next)
            jobj_g.mon_next = 1;
        uint32_t c = jobj_g.mon_next / JOBJ_MON_CHUNK;
        if (c < JOBJ_MON_CHUNKS && !jobj_g.mon_chunks[c])
            jobj_g.mon_chunks[c] = calloc(JOBJ_MON_CHUNK, sizeof(jobj_monitor));
        if (c < JOBJ_MON_CHUNKS && jobj_g.mon_chunks[c])
            idx = jobj_g.mon_next++;
    }
    if (idx) {
        *jobj_monitor_at(idx) = (jobj_monitor){ .obj = obj, .hash = hash, .owner = owner, .count = count };
        jobj_g.mon_live++;
    }
    jobj_lock_give(&jobj_g.mon_lock);
    return idx;
}

void jobj_monitor_free(uint32_t index)
{
    jobj_lock_take(&jobj_g.mon_lock);
    if (jobj_g.mon_free_count == jobj_g.mon_free_cap) {
        uint32_t cap = jobj_g.mon_free_cap ? jobj_g.mon_free_cap * 2 : 64;
        uint32_t *n = realloc(jobj_g.mon_free, cap * sizeof *n);
        if (!n) {
            jobj_lock_give(&jobj_g.mon_lock);
            return;
        }
        jobj_g.mon_free = n;
        jobj_g.mon_free_cap = cap;
    }
    *jobj_monitor_at(index) = (jobj_monitor){ 0 };
    jobj_g.mon_free[jobj_g.mon_free_count++] = index;
    jobj_g.mon_live--;
    jobj_lock_give(&jobj_g.mon_lock);
}

bool jobj_monitor_idle(uint32_t index)
{
    jobj_monitor *m = jobj_monitor_at(index);
    return !m->owner && !m->waiters && !m->entrants;
}

static uint32_t next_hash(void)
{
    uint32_t h;
    do {
        uint32_t x = __atomic_load_n(&jobj_g.hash_state, __ATOMIC_RELAXED), y;
        do {
            y = x;
            y ^= y << 13;
            y ^= y >> 17;
            y ^= y << 5;
        } while (!__atomic_compare_exchange_n(&jobj_g.hash_state, &x, y, false, __ATOMIC_RELAXED,
                                              __ATOMIC_RELAXED));
        h = y >> JOBJ_LW_HASH_SHIFT;
    } while (h == 0);
    return h;
}

/** @brief Inflates r from lock word lw; the monitor, or NULL when lw changed (retry) or *oom on no memory. */
static jobj_monitor *inflate(rl_j_ref r, uint32_t lw, bool *oom)
{
    uint32_t hash = 0, count = 0;
    rl_j_env *owner = NULL;
    if ((lw & JOBJ_LW_SHAPE_MASK) == JOBJ_LW_NEUTRAL) {
        if (lw & JOBJ_LW_HASHED)
            hash = lw >> JOBJ_LW_HASH_SHIFT;
    } else {
        owner = jobj_env_by_lock_id(lw >> JOBJ_LW_OWNER_SHIFT);
        count = (lw >> JOBJ_LW_COUNT_SHIFT) & JOBJ_LW_COUNT_MAX;
    }
    uint32_t idx = monitor_new(r, hash, owner, count);
    if (!idx) {
        *oom = true;
        return NULL;
    }
    if (!lw_cas(r, lw, idx << JOBJ_LW_INDEX_SHIFT | JOBJ_LW_INFLATED)) {
        jobj_monitor_free(idx);
        return NULL;
    }
    return jobj_monitor_at(idx);
}

/** @brief r's monitor record, inflating it; NULL with OutOfMemoryError pending on e (when not NULL). */
static jobj_monitor *inflated(rl_j_env *e, rl_j_ref r)
{
    for (;;) {
        uint32_t lw = lw_load(r);
        if ((lw & JOBJ_LW_SHAPE_MASK) == JOBJ_LW_INFLATED)
            return jobj_monitor_at(lw >> JOBJ_LW_INDEX_SHIFT);
        bool oom = false;
        jobj_monitor *m = inflate(r, lw, &oom);
        if (m)
            return m;
        if (oom) {
            if (e)
                jobj_throw_oome(e);
            return NULL;
        }
    }
}

int32_t rl_j_identity_hash(rl_j_ref r)
{
    if (r == 0)
        return 0;
    for (;;) {
        uint32_t lw = lw_load(r);
        uint32_t shape = lw & JOBJ_LW_SHAPE_MASK;
        if (shape == JOBJ_LW_NEUTRAL) {
            if (lw & JOBJ_LW_HASHED)
                return (int32_t)(lw >> JOBJ_LW_HASH_SHIFT);
            uint32_t h = next_hash();
            if (lw_cas(r, lw, h << JOBJ_LW_HASH_SHIFT | JOBJ_LW_HASHED | JOBJ_LW_NEUTRAL))
                return (int32_t)h;
            continue;
        }
        jobj_monitor *m = inflated(NULL, r);
        if (!m)
            return (int32_t)(r >> 3 | 1u);
        jobj_lock_take(&m->lock);
        if (!m->hash)
            m->hash = next_hash();
        uint32_t h = m->hash;
        jobj_lock_give(&m->lock);
        return (int32_t)h;
    }
}

void jobj_block(rl_j_env *e, uint64_t deadline_ns)
{
    bool in_java = __atomic_load_n(&e->priv->state, __ATOMIC_SEQ_CST) == JOBJ_IN_JAVA;
    if (in_java)
        rl_j_leave_java(e);
    jobj_park(e, deadline_ns);
    if (in_java)
        rl_j_enter_java(e);
}

static void list_remove(jobj_waiter **head, jobj_waiter *w)
{
    for (jobj_waiter **p = head; *p; p = &(*p)->next)
        if (*p == w) {
            *p = w->next;
            return;
        }
}

static void list_append(jobj_waiter **head, jobj_waiter *w)
{
    jobj_waiter **p = head;
    while (*p)
        p = &(*p)->next;
    w->next = NULL;
    *p = w;
}

/**
 * @brief Takes m for e with recursion count (less one) count, blocking while another thread owns it. w is e's entry
 * in m's entry queue when queued (a waiter wait or notify moved there), else NULL. While e is queued the record is
 * never idle, so the sweep keeps it. A thread rl_j_stop_all ends returns without the monitor.
 */
static void monitor_acquire(rl_j_env *e, jobj_monitor *m, uint32_t count, jobj_waiter *w)
{
    jobj_waiter own = { .env = e };
    bool queued = w != NULL;
    if (!w)
        w = &own;
    for (;;) {
        jobj_lock_take(&m->lock);
        if (!m->owner) {
            if (queued)
                list_remove(&m->entrants, w);
            __atomic_store_n(&m->owner, e, __ATOMIC_RELAXED);
            m->count = count;
            jobj_lock_give(&m->lock);
            return;
        }
        if (!queued) {
            list_append(&m->entrants, w);
            queued = true;
        }
        jobj_lock_give(&m->lock);
        if (jobj_stopping(e)) {
            jobj_lock_take(&m->lock);
            list_remove(&m->entrants, w);
            jobj_lock_give(&m->lock);
            return;
        }
        jobj_block(e, jobj_poll_deadline(10));
    }
}

/** @brief Releases m held by e entirely; m->lock is held. Wakes the first thread entering. */
static void monitor_release_locked(jobj_monitor *m)
{
    __atomic_store_n(&m->owner, NULL, __ATOMIC_RELAXED);
    m->count = 0;
    if (m->entrants)
        jobj_unpark(m->entrants->env);
}

void rl_j_monitor_enter(rl_j_env *e, rl_j_ref r)
{
    if (r == 0) {
        rl_j_throw_npe(e);
        return;
    }
    uint32_t id = e->priv->lock_id;
    for (;;) {
        uint32_t lw = lw_load(r);
        uint32_t shape = lw & JOBJ_LW_SHAPE_MASK;
        if (lw == 0) {
            if (lw_cas(r, 0, thin(id, 0)))
                return;
            continue;
        }
        if (shape == JOBJ_LW_THIN && lw >> JOBJ_LW_OWNER_SHIFT == id) {
            uint32_t count = (lw >> JOBJ_LW_COUNT_SHIFT) & JOBJ_LW_COUNT_MAX;
            if (count < JOBJ_LW_COUNT_MAX) {
                if (lw_cas(r, lw, thin(id, count + 1)))
                    return;
                continue;
            }
        }
        jobj_monitor *m = inflated(e, r);
        if (!m)
            return;
        jobj_lock_take(&m->lock);
        if (m->owner == e) {
            m->count++;
            jobj_lock_give(&m->lock);
            return;
        }
        jobj_lock_give(&m->lock);
        monitor_acquire(e, m, 0, NULL);
        jobj_check_stop(e);
        return;
    }
}

static void throw_imse(rl_j_env *e)
{
    rl_j_throw_new(e, jobj_g.lib->illegal_monitor_state, "current thread is not owner");
}

/** @brief r's monitor record when e owns r (inflating a thin lock e holds); NULL with the exception pending. */
static jobj_monitor *owned_inflated(rl_j_env *e, rl_j_ref r)
{
    if (r == 0) {
        rl_j_throw_npe(e);
        return NULL;
    }
    uint32_t lw = lw_load(r);
    uint32_t shape = lw & JOBJ_LW_SHAPE_MASK;
    if (shape == JOBJ_LW_NEUTRAL || (shape == JOBJ_LW_THIN && lw >> JOBJ_LW_OWNER_SHIFT != e->priv->lock_id)) {
        throw_imse(e);
        return NULL;
    }
    jobj_monitor *m = inflated(e, r);
    if (!m)
        return NULL;
    jobj_lock_take(&m->lock);
    bool mine = m->owner == e;
    jobj_lock_give(&m->lock);
    if (!mine) {
        throw_imse(e);
        return NULL;
    }
    return m;
}

void rl_j_monitor_exit(rl_j_env *e, rl_j_ref r)
{
    if (r == 0) {
        rl_j_throw_npe(e);
        return;
    }
    uint32_t id = e->priv->lock_id;
    for (;;) {
        uint32_t lw = lw_load(r);
        uint32_t shape = lw & JOBJ_LW_SHAPE_MASK;
        if (shape == JOBJ_LW_THIN && lw >> JOBJ_LW_OWNER_SHIFT == id) {
            uint32_t count = (lw >> JOBJ_LW_COUNT_SHIFT) & JOBJ_LW_COUNT_MAX;
            if (lw_cas(r, lw, count ? thin(id, count - 1) : 0u))
                return;
            continue;
        }
        if (shape != JOBJ_LW_INFLATED) {
            throw_imse(e);
            return;
        }
        jobj_monitor *m = jobj_monitor_at(lw >> JOBJ_LW_INDEX_SHIFT);
        jobj_lock_take(&m->lock);
        if (m->owner != e) {
            jobj_lock_give(&m->lock);
            throw_imse(e);
            return;
        }
        if (m->count)
            m->count--;
        else
            monitor_release_locked(m);
        jobj_lock_give(&m->lock);
        return;
    }
}

bool jobj_take_interrupt(rl_j_env *e)
{
    if (jobj_check_stop(e))
        return true;
    if (!__atomic_exchange_n(&e->priv->interrupted, false, __ATOMIC_ACQ_REL))
        return false;
    rl_j_throw_new(e, jobj_g.lib->interrupted, NULL);
    return true;
}

bool jobj_woken(rl_j_env *e) { return __atomic_load_n(&e->priv->interrupted, __ATOMIC_ACQUIRE) || jobj_stopping(e); }

uint64_t jobj_deadline(int64_t ms, int32_t ns)
{
    uint64_t t = (uint64_t)ms > (UINT64_MAX / 4) / 1000000u ? UINT64_MAX / 4 : (uint64_t)ms * 1000000u;
    t += (uint64_t)ns;
    uint64_t now = jobj_now_ns();
    return t > UINT64_MAX - now ? UINT64_MAX : now + t;
}

static const rl_j_class *illegal_argument(void)
{
    return jobj_g.illegal_argument ? jobj_g.illegal_argument : jobj_g.lib->illegal_thread_state;
}

void rl_j_monitor_wait(rl_j_env *e, rl_j_ref r, int64_t ms, int32_t ns)
{
    jobj_monitor *m = owned_inflated(e, r);
    if (!m)
        return;
    if (ms < 0 || ns < 0 || ns > 999999) {
        rl_j_throw_new(e, illegal_argument(), "timeout value is negative or nanos out of range");
        return;
    }
    if (jobj_take_interrupt(e))
        return;
    bool timed = ms || ns;
    if (!timed && __atomic_load_n(&jobj_g.env_count, __ATOMIC_ACQUIRE) <= 1)
        return;
    uint64_t deadline = timed ? jobj_deadline(ms, ns) : 0;
    jobj_waiter w = { .env = e };
    jobj_lock_take(&m->lock);
    uint32_t count = m->count;
    list_append(&m->waiters, &w);
    monitor_release_locked(m);
    jobj_lock_give(&m->lock);
    bool main = e == &jobj_g.main_env;
    while (!__atomic_load_n(&w.notified, __ATOMIC_ACQUIRE) && !jobj_woken(e) &&
           (!timed || jobj_now_ns() < deadline)) {
        if (main && jobj_post_notice())
            break;
        uint64_t d = deadline;
        if (main) {
            uint64_t p = jobj_post_due_ns();
            if (p != UINT64_MAX && (!d || p < d))
                d = p > jobj_now_ns() ? p : jobj_now_ns() + 1;
        }
        jobj_block(e, d);
    }
    if (jobj_stopping(e)) {
        jobj_lock_take(&m->lock);
        list_remove(&m->waiters, &w);
        list_remove(&m->entrants, &w);
        jobj_lock_give(&m->lock);
        jobj_check_stop(e);
        return;
    }
    jobj_lock_take(&m->lock);
    if (!w.notified) {
        list_remove(&m->waiters, &w);
        list_append(&m->entrants, &w);
    }
    jobj_lock_give(&m->lock);
    monitor_acquire(e, m, count, &w);
    jobj_take_interrupt(e);
}

static void notify(rl_j_env *e, rl_j_ref r, bool all)
{
    jobj_monitor *m = owned_inflated(e, r);
    if (!m)
        return;
    jobj_lock_take(&m->lock);
    while (m->waiters) {
        jobj_waiter *w = m->waiters;
        m->waiters = w->next;
        rl_j_env *we = w->env;
        list_append(&m->entrants, w);
        __atomic_store_n(&w->notified, 1u, __ATOMIC_RELEASE);
        jobj_unpark(we);
        if (!all)
            break;
    }
    jobj_lock_give(&m->lock);
}

void rl_j_monitor_notify(rl_j_env *e, rl_j_ref r) { notify(e, r, false); }

void rl_j_monitor_notify_all(rl_j_env *e, rl_j_ref r) { notify(e, r, true); }

void rl_j_thread_interrupt(rl_j_env *e, rl_j_ref thread)
{
    if (thread == 0) {
        rl_j_throw_npe(e);
        return;
    }
    jobj_lock_take(&jobj_g.env_lock);
    for (uint32_t i = 0; i < jobj_g.env_count; i++) {
        rl_j_env *t = jobj_g.envs[i];
        if (t->thread != thread)
            continue;
        __atomic_store_n(&t->priv->interrupted, true, __ATOMIC_RELEASE);
        jobj_unpark(t);
        break;
    }
    jobj_lock_give(&jobj_g.env_lock);
}

void jobj_release_monitors(rl_j_env *e)
{
    uint32_t id = e->priv->lock_id;
    jobj_lock_take(&jobj_g.heap_lock);
    uint32_t words = (jobj_g.top / JOBJ_ALIGN + 63) / 64;
    for (uint32_t w = 0; w < words; w++)
        for (uint64_t b = jobj_g.alloc_bits[w]; b; b &= b - 1) {
            rl_j_ref r = (rl_j_ref)((w * 64u + (uint32_t)__builtin_ctzll(b)) * JOBJ_ALIGN);
            uint32_t lw = lw_load(r);
            if ((lw & JOBJ_LW_SHAPE_MASK) == JOBJ_LW_THIN && lw >> JOBJ_LW_OWNER_SHIFT == id)
                lw_cas(r, lw, 0u);
        }
    jobj_lock_give(&jobj_g.heap_lock);
    jobj_lock_take(&jobj_g.mon_lock);
    for (uint32_t i = 1; i < jobj_g.mon_next; i++) {
        if (!jobj_g.mon_chunks[i / JOBJ_MON_CHUNK])
            break;
        jobj_monitor *m = jobj_monitor_at(i);
        if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) != e)
            continue;
        jobj_lock_take(&m->lock);
        if (m->owner == e)
            monitor_release_locked(m);
        jobj_lock_give(&m->lock);
    }
    jobj_lock_give(&jobj_g.mon_lock);
}
