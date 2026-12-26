/**
 * @file sys_b_ulock.c
 * @brief ulock_wait (515), ulock_wait2 (544) and ulock_wake (516) as xnu's bsd/kern/sys_ulock.c answers them: one
 * wait queue per lock address while it has waiters, the opcode the first waiter set (EDOM for another), the value
 * read and compared under the queue's lock so a wake between the caller's check and its sleep is never lost, the
 * owner of an unfair lock taken from the thread port name in the lock word (EOWNERDEAD when it names no thread, the
 * caller's own port included), a wait's return value the waiters left on the queue, ENOENT for a wake nobody waits
 * for, EALREADY for a directed wake of a thread that does not wait, and ULF_NO_ERRNO's negated errno in the result.
 * Waiters leave in the order they came. Every guest thread is a host thread blocked on a host condition variable.
 */
#include "bsync.h"
#include "mac_priv.h"
#include "mach_ipc.h"

#include <string.h>

enum {
    D_UL_COMPARE_AND_WAIT = 1,
    D_UL_UNFAIR_LOCK = 2,
    D_UL_COMPARE_AND_WAIT_SHARED = 3,
    D_UL_UNFAIR_LOCK64_SHARED = 4,
    D_UL_COMPARE_AND_WAIT64 = 5,
    D_UL_COMPARE_AND_WAIT64_SHARED = 6,
    D_ULF_WAKE_ALL = 0x100,
    D_ULF_WAKE_THREAD = 0x200,
    D_ULF_WAKE_ALLOW_NON_OWNER = 0x400,
    D_ULF_WAIT_WORKQ_DATA_CONTENTION = 0x10000,
    D_ULF_WAIT_CANCEL_POINT = 0x20000,
    D_ULF_WAIT_ADAPTIVE_SPIN = 0x40000,
    D_ULF_NO_ERRNO = 0x1000000,
    D_ULF_DEADLINE = 0x2000000,
    D_UL_OPCODE_MASK = 0xff,
    D_ULF_WAIT_MASK = D_ULF_NO_ERRNO | D_ULF_DEADLINE | D_ULF_WAIT_WORKQ_DATA_CONTENTION | D_ULF_WAIT_CANCEL_POINT |
                      D_ULF_WAIT_ADAPTIVE_SPIN,
    D_ULF_WAKE_MASK = D_ULF_NO_ERRNO | D_ULF_WAKE_ALL | D_ULF_WAKE_THREAD | D_ULF_WAKE_ALLOW_NON_OWNER,
    E_SRCH = 3,
    E_INTR = 4,
    E_FAULT = 14,
    E_INVAL = 22,
    E_DOM = 33,
    E_ALREADY = 37,
    E_TIMEDOUT = 60,
    E_NOENT = 2,
    E_NOMEM = 12,
    E_OWNERDEAD = 105,
    QUEUES = 256,
    WAITERS = 1024,
    D_UT_CANCEL = 0x1,
    D_UT_CANCELED = 0x2,
    D_UT_CANCELDISABLE = 0x4,
};

typedef struct waiter {
    bool used;
    bool woken;
    uint32_t queue;
    uint64_t thread;
    uint64_t seq;
} waiter;

typedef struct queue {
    uint64_t addr;
    uint32_t waiters;
    uint8_t opcode;
    bool has_owner;
    uint64_t owner;
} queue;

static mac_lock g_lock = MAC_LOCK_INIT;
static mac_cond g_cond;
static bool g_cond_ready;
static queue g_q[QUEUES];
static waiter g_w[WAITERS];
static uint64_t g_seq;

static void ensure_cond(void)
{
    if (!g_cond_ready) {
        mac_cond_init(&g_cond);
        g_cond_ready = true;
    }
}

static queue *find_queue(uint64_t addr)
{
    for (int i = 0; i < QUEUES; i++)
        if (g_q[i].waiters && g_q[i].addr == addr)
            return &g_q[i];
    return NULL;
}

static queue *get_queue(uint64_t addr)
{
    queue *q = find_queue(addr);
    if (q)
        return q;
    for (int i = 0; i < QUEUES; i++)
        if (!g_q[i].waiters) {
            memset(&g_q[i], 0, sizeof g_q[i]);
            g_q[i].addr = addr;
            return &g_q[i];
        }
    return NULL;
}

static uint32_t qidx(const queue *q) { return (uint32_t)(q - g_q); }

static uint32_t leave(queue *q)
{
    uint32_t left = --q->waiters;
    if (!left) {
        q->has_owner = false;
        q->opcode = 0;
    }
    return left;
}

static bool thread_of(uint32_t name, uint64_t *object)
{
    return mac_ipc_kobject(name, object) == MAC_KO_THREAD;
}

static int64_t ticks_to_ns(uint64_t ticks)
{
    uint64_t hz = mac_tick_hz();
    return (int64_t)((ticks / hz) * 1000000000ull + (ticks % hz) * 1000000000ull / hz);
}

static int result(int err, uint32_t flags, int64_t value, uint64_t r[2])
{
    if (err == 0) {
        r[0] = (uint64_t)value;
        return 0;
    }
    if (flags & D_ULF_NO_ERRNO) {
        r[0] = (uint64_t)(int64_t)-err;
        return 0;
    }
    return err;
}

/** @brief Points every waiter left on q at the lock's new owner, as the owner's turnstile moves with the lock. */
static void follow_owner(const queue *q)
{
    uint32_t qi = qidx(q);
    for (int i = 0; i < WAITERS; i++) {
        const waiter *w = &g_w[i];
        if (w->used && !w->woken && w->queue == qi)
            mac_bthread_wait_for(w->thread, q->has_owner, q->owner);
    }
}

static int wait(uint32_t op, uint64_t addr, uint64_t value, uint64_t timeout_ns, uint64_t r[2])
{
    uint8_t opcode = (uint8_t)(op & D_UL_OPCODE_MASK);
    uint32_t flags = op & ~(uint32_t)D_UL_OPCODE_MASK;
    mac_bthread *self = mac_bthread_self();
    if (flags & D_ULF_WAIT_CANCEL_POINT) {
        if (self && (self->flags & (D_UT_CANCELDISABLE | D_UT_CANCEL | D_UT_CANCELED)) == D_UT_CANCEL)
            return E_INTR;
    }
    if ((flags & D_ULF_WAIT_MASK) != flags)
        return result(E_INVAL, flags, 0, r);
    bool owned = false;
    uint64_t size = 4;
    switch (opcode) {
    case D_UL_UNFAIR_LOCK:
        owned = true;
        break;
    case D_UL_COMPARE_AND_WAIT:
    case D_UL_COMPARE_AND_WAIT_SHARED:
        break;
    case D_UL_COMPARE_AND_WAIT64:
    case D_UL_COMPARE_AND_WAIT64_SHARED:
        size = 8;
        break;
    default:
        return result(E_INVAL, flags, 0, r);
    }
    if (addr == 0 || (addr & (size - 1)))
        return result(E_INVAL, flags, 0, r);
    int64_t left_ns = -1;
    if (timeout_ns) {
        if (flags & D_ULF_DEADLINE) {
            uint64_t now = mac_ticks(NULL);
            left_ns = timeout_ns > now ? ticks_to_ns(timeout_ns - now) : 0;
        } else {
            left_ns = (int64_t)(timeout_ns > (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : timeout_ns);
        }
    }
    mac_lock_take(&g_lock);
    ensure_cond();
    queue *q = get_queue(addr);
    if (!q) {
        mac_lock_drop(&g_lock);
        return result(E_NOMEM, flags, 0, r);
    }
    q->waiters++;
    int err = 0;
    if (q->opcode == 0)
        q->opcode = opcode;
    else if (q->opcode != opcode)
        err = E_DOM;
    uint64_t cur = 0;
    if (!err) {
        if (!mac_user_span(addr, size, RL_VM_R))
            err = E_FAULT;
        else if (size == 4)
            cur = __atomic_load_n((uint32_t *)mac_host(addr), __ATOMIC_SEQ_CST);
        else
            cur = __atomic_load_n((uint64_t *)mac_host(addr), __ATOMIC_SEQ_CST);
    }
    if (err || cur != (size == 4 ? (uint32_t)value : value)) {
        uint32_t left = leave(q);
        mac_lock_drop(&g_lock);
        return result(err, flags, left, r);
    }
    if (owned) {
        uint64_t owner = 0;
        uint64_t me = self ? self->object : 0;
        if (!thread_of((uint32_t)value | 3u, &owner) || owner == me) {
            if (((uint32_t)value | 3u) != 0xffffffffu) {
                uint32_t left = leave(q);
                mac_lock_drop(&g_lock);
                return result(E_OWNERDEAD, flags, left, r);
            }
            q->has_owner = false;
        } else {
            q->has_owner = true;
            q->owner = owner;
        }
    }
    waiter *w = NULL;
    for (int i = 0; i < WAITERS; i++)
        if (!g_w[i].used) {
            w = &g_w[i];
            break;
        }
    if (!w) {
        uint32_t left = leave(q);
        mac_lock_drop(&g_lock);
        return result(E_NOMEM, flags, left, r);
    }
    *w = (waiter){ .used = true, .queue = qidx(q), .thread = self ? self->object : 0, .seq = ++g_seq };
    if (owned)
        follow_owner(q);
    int64_t end = left_ns >= 0 ? (int64_t)rl_clock_ns() + left_ns : 0;
    while (!w->woken) {
        int64_t rest = -1;
        if (left_ns >= 0) {
            rest = end - (int64_t)rl_clock_ns();
            if (rest <= 0) {
                err = E_TIMEDOUT;
                break;
            }
        }
        mac_cond_wait(&g_cond, &g_lock, rest);
    }
    w->used = false;
    if (owned)
        mac_bthread_wait_for(w->thread, false, 0);
    uint32_t left = leave(q);
    mac_lock_drop(&g_lock);
    return result(err, flags, left, r);
}

static waiter *first_waiter(uint32_t qi, uint64_t thread, bool any)
{
    waiter *best = NULL;
    for (int i = 0; i < WAITERS; i++) {
        waiter *w = &g_w[i];
        if (!w->used || w->woken || w->queue != qi || (!any && w->thread != thread))
            continue;
        if (!best || w->seq < best->seq)
            best = w;
    }
    return best;
}

static int wake(uint32_t op, uint64_t addr, uint64_t wake_value, uint64_t r[2])
{
    uint8_t opcode = (uint8_t)(op & D_UL_OPCODE_MASK);
    uint32_t flags = op & ~(uint32_t)D_UL_OPCODE_MASK;
    bool owned = false;
    switch (opcode) {
    case D_UL_UNFAIR_LOCK:
        owned = true;
        break;
    case D_UL_COMPARE_AND_WAIT:
    case D_UL_COMPARE_AND_WAIT64:
    case D_UL_COMPARE_AND_WAIT_SHARED:
    case D_UL_COMPARE_AND_WAIT64_SHARED:
        break;
    default:
        return result(E_INVAL, flags, 0, r);
    }
    if ((flags & D_ULF_WAKE_MASK) != flags)
        return result(E_INVAL, flags, 0, r);
    if ((flags & D_ULF_WAKE_THREAD) && ((flags & D_ULF_WAKE_ALL) || owned))
        return result(E_INVAL, flags, 0, r);
    if ((flags & D_ULF_WAKE_ALLOW_NON_OWNER) && !owned)
        return result(E_INVAL, flags, 0, r);
    if (addr == 0)
        return result(E_INVAL, flags, 0, r);
    mac_bthread *self = mac_bthread_self();
    uint64_t me = self ? self->object : 0;
    uint64_t target = 0;
    if (flags & D_ULF_WAKE_THREAD) {
        if (!thread_of((uint32_t)wake_value, &target) || target == me)
            return result(E_SRCH, flags, 0, r);
    }
    mac_lock_take(&g_lock);
    ensure_cond();
    queue *q = find_queue(addr);
    int err = 0;
    if (!q) {
        err = E_NOENT;
    } else if (q->opcode != opcode) {
        err = E_DOM;
    } else if (owned && !(flags & D_ULF_WAKE_ALLOW_NON_OWNER) && (!q->has_owner || q->owner != me)) {
        err = 0;
    } else if (flags & D_ULF_WAKE_THREAD) {
        waiter *w = first_waiter(qidx(q), target, false);
        if (w)
            w->woken = true;
        else
            err = E_ALREADY;
    } else if (flags & D_ULF_WAKE_ALL) {
        for (waiter *w; (w = first_waiter(qidx(q), 0, true)) != NULL;)
            w->woken = true;
        if (owned)
            q->has_owner = false;
    } else {
        waiter *w = first_waiter(qidx(q), 0, true);
        if (w) {
            w->woken = true;
            if (owned) {
                q->has_owner = true;
                q->owner = w->thread;
            }
        } else if (owned) {
            q->has_owner = false;
        }
        if (owned)
            follow_owner(q);
    }
    if (!err)
        mac_cond_wake(&g_cond);
    mac_lock_drop(&g_lock);
    return result(err, flags, 0, r);
}

int mac_sys_b_ulock(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 515:
        return wait((uint32_t)a[0], a[1], a[2], (uint64_t)(uint32_t)a[3] * 1000u, r);
    case 544:
        return wait((uint32_t)a[0], a[1], a[2], a[3], r);
    case 516:
        return wake((uint32_t)a[0], a[1], a[2], r);
    default:
        return 78;
    }
    /// coverage:end
}

uint32_t mac_ulock_waiters(uint64_t addr)
{
    mac_lock_take(&g_lock);
    queue *q = find_queue(addr);
    uint32_t n = q ? q->waiters : 0;
    mac_lock_drop(&g_lock);
    return n;
}
