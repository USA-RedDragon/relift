/**
 * @file sys_b_psynch.c
 * @brief The psynch calls libpthread's mutexes, condition variables and reader/writer locks block and wake through
 * (BSD 297 to 309 and 312), as xnu's pthread kext answers them: a kernel wait queue per lock address while it is in
 * use, its two queues of waiters (readers, writers) ordered by their lock sequence (first-fit mutexes in arrival
 * order), preposts for unlocks and signals that reach the kernel before their waiter, the L, U and S generation words
 * the caller passes in sequence arithmetic modulo the 24-bit count, and the updatebits each call returns for
 * libpthread to fold into its words. Every waiter is a host thread blocked on its own host condition variable, so
 * a grant made under the table's lock is never lost. A condition wait ends early with EINTR when its thread is
 * marked for cancellation (__pthread_markcancel); mutex and reader/writer waits do not, as on the Mac. The table
 * keys a process-shared lock by its address, not by its memory object.
 */
#include "bsync.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"

#include <stddef.h>
#include <string.h>

enum {
    D_PTHRW_INC = 0x100,
    D_PTHRW_BITS = 0xff,
    D_RWL_K = 0x01,
    D_RWL_E = 0x02,
    D_RWL_W = 0x04,
    D_RWL_MTX_WAIT = 0x20,
    D_RWL_M = 0x40,
    D_RWL_INIT = 0x80,
    D_RWS_S = 0x01,
    D_RWS_WSV = 0x04,
    D_RWS_INIT = D_RWS_S,
    D_CV_C = 0x01,
    D_CV_P = 0x02,
    D_CV_M = 0x40,
    D_ECVCLEARED = 0x100,
    D_ECVPREPOST = 0x200,
    D_MTX_PSHARED = 0x10,
    D_PSHARED_MASK = 0x30,
    D_MTX_FIRSTFIT = 0x80,
    D_MTX_POLICY_MASK = 0x1c0,
    D_MTX_MUTEX = 0x2000,
    D_UT_CANCEL = 0x1,
    D_UT_CANCELED = 0x2,
    D_UT_CANCELDISABLE = 0x4,
    E_SRCH = 3,
    E_INTR = 4,
    E_NOMEM = 12,
    E_BUSY = 16,
    E_INVAL = 22,
    E_NOTSUP = 45,
    E_TIMEDOUT = 60,
    THREAD_MAX = 2048,
    T_MTX = 1,
    T_CVAR = 2,
    T_RW = 4,
    W_WAIT = 1,
    W_PREPOST = 2,
    W_BROADCAST = 3,
    Q_READ = 0,
    Q_WRITE = 1,
    UL_PREPOST = 0x01,
    UL_PREPOST_READ = 0x08,
    UL_PREPOST_WRITE = 0x20,
    RW_READ = 0x01,
    RW_WRITE = 0x04,
    RW_HAS_READ = 0x100,
    RW_HAS_WRITE = 0x400,
    KF_INITCLEARED = 0x1,
    KF_ZEROED = 0x2,
    KF_OVERLAP = 0x8,
    KWQS = 1024,
    ELEMS = 4096,
    BUCKETS = 256,
    NONE = -1,
};

#define D_PTHRW_COUNT 0xffffff00u
#define FREE_DELAY_NS 10000000000ll

typedef struct elem {
    int32_t next, prev;
    uint8_t state;
    bool used, queued, woken, interrupted, abortable;
    uint32_t lockseq;
    uint32_t count;
    uint32_t ret;
    uint64_t thread;
    bool cond_ready;
    mac_cond cond;
} elem;

typedef struct queue {
    int32_t head, tail;
    uint32_t count, first, last;
} queue;

typedef struct kwq {
    bool used, shared, parked;
    uint8_t type;
    uint16_t kflags;
    int32_t hnext;
    uint64_t addr;
    int64_t parked_at;
    int iocount, dropcount;
    uint32_t inqueue, fakecount, lowseq, highseq;
    uint32_t lword, uword, sword;
    uint32_t lastunlockseq, lastseqword, nextseqword;
    uint32_t pp_count, pp_lseq, pp_sseq;
    queue q[2];
} kwq;

static mac_lock g_lock = MAC_LOCK_INIT;
static kwq g_kwq[KWQS];
static elem g_el[ELEMS];
static int32_t g_bucket[BUCKETS];
static bool g_ready;

static bool seq_higher(uint32_t x, uint32_t y)
{
    x &= D_PTHRW_COUNT;
    y &= D_PTHRW_COUNT;
    return x > y ? x - y < D_PTHRW_COUNT / 2 : y - x > D_PTHRW_COUNT / 2;
}

static bool seq_lower(uint32_t x, uint32_t y) { return seq_higher(y, x); }

static bool seq_same(uint32_t x, uint32_t y) { return (x & D_PTHRW_COUNT) == (y & D_PTHRW_COUNT); }

static bool seq_higher_eq(uint32_t x, uint32_t y) { return seq_same(x, y) || seq_higher(x, y); }

static bool seq_lower_eq(uint32_t x, uint32_t y) { return seq_same(x, y) || seq_lower(x, y); }

static uint32_t seq_diff(uint32_t x, uint32_t y)
{
    x &= D_PTHRW_COUNT;
    y &= D_PTHRW_COUNT;
    if (x == y)
        return 0;
    return x > y ? x - y : (D_PTHRW_COUNT - y) + x + D_PTHRW_INC;
}

static uint32_t count_between(uint32_t upto, uint32_t lowest)
{
    if (upto == lowest)
        return 0;
    uint32_t d = seq_lower(upto, lowest) ? seq_diff(lowest, upto) : seq_diff(upto, lowest);
    return d >> 8;
}

static void ensure_ready(void)
{
    if (g_ready)
        return;
    for (int i = 0; i < BUCKETS; i++)
        g_bucket[i] = NONE;
    g_ready = true;
}

static uint32_t bucket_of(uint64_t addr, bool shared)
{
    return (uint32_t)((addr >> 3) ^ (addr >> 13) ^ (shared ? 0x55u : 0u)) & (BUCKETS - 1);
}

static bool cancel_pending(uint32_t flags)
{
    return (flags & (D_UT_CANCELDISABLE | D_UT_CANCEL | D_UT_CANCELED)) == D_UT_CANCEL;
}

static bool waiter_cancelled(const elem *e)
{
    mac_bthread *t = mac_bthread_find(e->thread);
    return t && cancel_pending(__atomic_load_n(&t->flags, __ATOMIC_SEQ_CST));
}

static int32_t elem_new(uint8_t state, uint32_t lockseq)
{
    for (int32_t i = 0; i < ELEMS; i++) {
        elem *e = &g_el[i];
        if (e->used)
            continue;
        memset(e, 0, offsetof(elem, cond_ready));
        if (!e->cond_ready) {
            mac_cond_init(&e->cond);
            e->cond_ready = true;
        }
        e->used = true;
        e->next = e->prev = NONE;
        e->state = state;
        e->lockseq = lockseq & D_PTHRW_COUNT;
        e->count = 1;
        return i;
    }
    return NONE;
}

static void elem_free(int32_t i) { g_el[i].used = false; }

static void update_low_high(kwq *k, uint32_t seq)
{
    if (k->inqueue == 1) {
        k->lowseq = k->highseq = seq;
        return;
    }
    if (seq_lower(seq, k->lowseq))
        k->lowseq = seq;
    if (seq_higher(seq, k->highseq))
        k->highseq = seq;
}

static void link_after(queue *q, int32_t at, int32_t i)
{
    elem *e = &g_el[i];
    e->prev = at;
    e->next = at == NONE ? q->head : g_el[at].next;
    if (e->next != NONE)
        g_el[e->next].prev = i;
    else
        q->tail = i;
    if (at != NONE)
        g_el[at].next = i;
    else
        q->head = i;
}

static int queue_insert(kwq *k, int qi, int32_t i, bool firstfit)
{
    queue *q = &k->q[qi];
    elem *e = &g_el[i];
    uint32_t seq = e->lockseq;
    if (q->count == 0) {
        link_after(q, NONE, i);
        q->first = q->last = seq;
    } else if (firstfit) {
        link_after(q, q->tail, i);
        if (seq_lower(seq, q->first))
            q->first = seq;
        if (seq_higher(seq, q->last))
            q->last = seq;
    } else if (seq == q->first || seq == q->last) {
        if (e->state != W_PREPOST)
            return E_BUSY;
        int32_t at = q->head;
        while (at != NONE && g_el[at].lockseq != seq)
            at = g_el[at].next;
        if (at == NONE || g_el[at].state != W_WAIT || !waiter_cancelled(&g_el[at]))
            return E_BUSY;
        link_after(q, q->tail, i);
    } else if (seq_lower(q->last, seq)) {
        link_after(q, q->tail, i);
        q->last = seq;
    } else if (seq_lower(seq, q->first)) {
        link_after(q, NONE, i);
        q->first = seq;
    } else {
        int32_t at = q->head;
        while (at != NONE && !seq_higher(g_el[at].lockseq, seq))
            at = g_el[at].next;
        if (at == NONE)
            return E_SRCH;
        link_after(q, g_el[at].prev, i);
    }
    e->queued = true;
    q->count++;
    k->inqueue++;
    update_low_high(k, seq);
    return 0;
}

static uint32_t next_low(const kwq *k)
{
    uint32_t low = 0;
    bool first = true;
    for (int i = 0; i < 2; i++)
        if (k->q[i].count && (first || seq_lower(k->q[i].first, low))) {
            low = k->q[i].first;
            first = false;
        }
    return low;
}

static uint32_t next_high(const kwq *k)
{
    uint32_t high = 0;
    bool first = true;
    for (int i = 0; i < 2; i++)
        if (k->q[i].count && (first || seq_higher(k->q[i].last, high))) {
            high = k->q[i].last;
            first = false;
        }
    return high;
}

static void queue_remove(kwq *k, int qi, int32_t i)
{
    queue *q = &k->q[qi];
    elem *e = &g_el[i];
    if (e->prev != NONE)
        g_el[e->prev].next = e->next;
    else
        q->head = e->next;
    if (e->next != NONE)
        g_el[e->next].prev = e->prev;
    else
        q->tail = e->prev;
    e->next = e->prev = NONE;
    e->queued = false;
    if (--q->count > 0) {
        q->first = g_el[q->head].lockseq;
        q->last = g_el[q->tail].lockseq;
    } else {
        q->first = q->last = 0;
    }
    if (--k->inqueue > 0) {
        if (k->lowseq == e->lockseq)
            k->lowseq = next_low(k);
        if (k->highseq == e->lockseq)
            k->highseq = next_high(k);
    } else {
        k->lowseq = k->highseq = 0;
    }
}

static int32_t queue_find_seq(const kwq *k, int qi, uint32_t seq)
{
    for (int32_t at = k->q[qi].head; at != NONE; at = g_el[at].next)
        if (g_el[at].lockseq == seq)
            return at;
    return NONE;
}

/** @brief Ends waiter i's wait on k with ret. A mutex's waiters left behind now wait for the thread granted, as xnu
 * moves the mutex's owner (and the turnstile push) to it. */
static void grant(kwq *k, int qi, int32_t i, uint32_t ret)
{
    elem *e = &g_el[i];
    queue_remove(k, qi, i);
    e->ret = ret;
    e->woken = true;
    mac_cond_wake(&e->cond);
    if (k->type == T_MTX)
        for (int32_t at = k->q[qi].head; at != NONE; at = g_el[at].next)
            if (g_el[at].state == W_WAIT)
                mac_bthread_wait_for(g_el[at].thread, true, e->thread);
}

static void clear_prepost(kwq *k)
{
    k->pp_count = 0;
    k->pp_lseq = 0;
    k->pp_sseq = D_RWS_INIT;
}

static void clear_reinit(kwq *k)
{
    if (k->type == T_RW) {
        k->nextseqword = D_RWS_INIT;
        k->kflags &= (uint16_t)~KF_OVERLAP;
    }
    clear_prepost(k);
    k->lastunlockseq = D_RWL_INIT;
    k->lastseqword = D_RWS_INIT;
    k->lword = k->uword = 0;
    k->sword = D_RWS_INIT;
}

static bool kwq_used(const kwq *k) { return k->inqueue || k->pp_count; }

static int32_t kwq_index(const kwq *k) { return (int32_t)(k - g_kwq); }

static void kwq_unhash(kwq *k)
{
    int32_t *at = &g_bucket[bucket_of(k->addr, k->shared)];
    while (*at != NONE && *at != kwq_index(k))
        at = &g_kwq[*at].hnext;
    if (*at != NONE)
        *at = k->hnext;
    k->used = false;
    k->parked = false;
}

static kwq *kwq_alloc(void)
{
    for (int i = 0; i < KWQS; i++)
        if (!g_kwq[i].used)
            return &g_kwq[i];
    kwq *oldest = NULL;
    for (int i = 0; i < KWQS; i++)
        if (g_kwq[i].parked && !g_kwq[i].iocount && (!oldest || g_kwq[i].parked_at < oldest->parked_at))
            oldest = &g_kwq[i];
    if (oldest)
        kwq_unhash(oldest);
    return oldest;
}

static int kwq_find(uint64_t addr, uint32_t mgen, uint32_t ugen, uint32_t sgen, uint32_t flags, uint8_t type,
                    bool drop, kwq **out)
{
    ensure_ready();
    bool shared = (flags & D_PSHARED_MASK) == D_MTX_PSHARED;
    if (shared && !mac_user_span(addr, 1, RL_VM_R))
        return E_INVAL;
    uint32_t b = bucket_of(addr, shared);
    kwq *k = NULL;
    for (int32_t at = g_bucket[b]; at != NONE; at = g_kwq[at].hnext)
        if (g_kwq[at].addr == addr && g_kwq[at].shared == shared) {
            k = &g_kwq[at];
            break;
        }
    if (k && k->parked && !k->iocount && (int64_t)rl_clock_ns() - k->parked_at >= FREE_DELAY_NS) {
        kwq_unhash(k);
        k = NULL;
    }
    bool fresh = false;
    if (!k) {
        k = kwq_alloc();
        if (!k)
            return E_NOMEM;
        memset(k, 0, sizeof *k);
        k->used = true;
        k->shared = shared;
        k->addr = addr;
        for (int i = 0; i < 2; i++)
            k->q[i] = (queue){ NONE, NONE, 0, 0, 0 };
        k->hnext = g_bucket[b];
        g_bucket[b] = kwq_index(k);
        fresh = true;
    } else {
        k->parked = false;
        if (k->type != type) {
            if (kwq_used(k) || k->iocount)
                return E_INVAL;
            fresh = true;
        }
    }
    if (fresh) {
        k->type = type;
        clear_reinit(k);
        k->lword = mgen;
        k->uword = ugen;
        k->sword = sgen;
        k->kflags = 0;
    }
    k->iocount++;
    if (drop)
        k->dropcount++;
    *out = k;
    return 0;
}

static void kwq_release(kwq *k, bool now, bool drop)
{
    if (drop)
        k->dropcount--;
    if (--k->iocount || kwq_used(k))
        return;
    if (now) {
        kwq_unhash(k);
    } else {
        k->parked = true;
        k->parked_at = (int64_t)rl_clock_ns();
    }
}

static int block(kwq *k, int qi, uint32_t lockseq, bool firstfit, int64_t timeout_ns, bool abortable, int32_t *out)
{
    *out = NONE;
    mac_bthread *self = mac_bthread_self();
    int32_t i = elem_new(W_WAIT, lockseq);
    if (i == NONE)
        return E_NOMEM;
    elem *e = &g_el[i];
    e->thread = self ? self->object : 0;
    e->abortable = abortable;
    e->interrupted = abortable && self && cancel_pending(__atomic_load_n(&self->flags, __ATOMIC_SEQ_CST));
    int err = queue_insert(k, qi, i, firstfit);
    if (err) {
        elem_free(i);
        return err;
    }
    int64_t end = timeout_ns >= 0 ? (int64_t)rl_clock_ns() + timeout_ns : 0;
    while (!e->woken) {
        if (e->interrupted) {
            err = E_INTR;
            break;
        }
        int64_t rest = -1;
        if (timeout_ns >= 0) {
            rest = end - (int64_t)rl_clock_ns();
            if (rest <= 0) {
                err = E_TIMEDOUT;
                break;
            }
        }
        mac_cond_wait(&e->cond, &g_lock, rest);
    }
    if (err && e->queued)
        queue_remove(k, qi, i);
    *out = i;
    return err;
}

static uint32_t mutex_drop(kwq *k, uint32_t mgen, uint32_t ugen, uint32_t flags)
{
    bool firstfit = (flags & D_MTX_POLICY_MASK) == D_MTX_FIRSTFIT;
    uint32_t nextgen = ugen + D_PTHRW_INC;
    k->lastunlockseq = ugen & D_PTHRW_COUNT;
    uint32_t bits = (k->highseq & D_PTHRW_COUNT) | D_RWL_E | D_RWL_K;
    if (firstfit) {
        if (k->inqueue == 0) {
            k->pp_count++;
            k->pp_lseq = mgen & D_PTHRW_COUNT;
            k->pp_sseq = 0;
        } else {
            grant(k, Q_WRITE, k->q[Q_WRITE].head, bits);
        }
        return 0;
    }
    bool prepost = false;
    if (k->inqueue == 0) {
        prepost = true;
    } else {
        uint32_t low = k->q[Q_WRITE].first & D_PTHRW_COUNT;
        if (low == nextgen) {
            grant(k, Q_WRITE, k->q[Q_WRITE].head, bits | D_RWL_MTX_WAIT);
        } else if (seq_higher(low, nextgen)) {
            prepost = true;
        } else {
            int32_t at = queue_find_seq(k, Q_WRITE, nextgen);
            if (at != NONE)
                grant(k, Q_WRITE, at, bits | D_RWL_MTX_WAIT);
            else
                prepost = true;
        }
    }
    if (prepost && k->pp_count == 0) {
        k->pp_count = 1;
        k->pp_lseq = nextgen & D_PTHRW_COUNT;
        k->pp_sseq = 0;
    }
    return 0;
}

static int mutexdrop(uint64_t addr, uint32_t mgen, uint32_t ugen, uint32_t flags, uint64_t r[2])
{
    kwq *k;
    int err = kwq_find(addr, mgen, ugen, 0, flags, T_MTX, true, &k);
    if (err)
        return err;
    r[0] = mutex_drop(k, mgen, ugen, flags);
    kwq_release(k, true, true);
    return 0;
}

/** @brief The Mach thread object of the thread whose thread_selfid is tid, or false for a tid that names none. */
static bool owner_of(uint64_t tid, uint64_t *object)
{
    uint64_t base = 0x1000u + (uint64_t)mh_pid();
    if (tid < base || !mac_bthread_find(tid - base))
        return false;
    *object = tid - base;
    return true;
}

static int mutexwait(uint64_t addr, uint32_t mgen, uint32_t ugen, uint64_t tid, uint32_t flags, uint64_t r[2])
{
    bool firstfit = (flags & D_MTX_POLICY_MASK) == D_MTX_FIRSTFIT;
    uint32_t lseq = mgen & D_PTHRW_COUNT;
    kwq *k;
    int err = kwq_find(addr, mgen, ugen, 0, flags, T_MTX, false, &k);
    if (err)
        return err;
    if (k->pp_count && (firstfit || lseq == k->pp_lseq)) {
        k->pp_count--;
        if (!firstfit) {
            if (k->pp_count > 0) {
                k->pp_lseq += D_PTHRW_INC;
                kwq_release(k, true, false);
                return E_INVAL;
            }
            clear_prepost(k);
        }
        uint32_t bits = (k->inqueue == 0 ? lseq : (k->highseq & D_PTHRW_COUNT)) | D_RWL_K | D_RWL_E;
        r[0] = bits & ~(uint32_t)D_RWL_MTX_WAIT;
        kwq_release(k, true, false);
        return 0;
    }
    int32_t i;
    mac_bthread *self = mac_bthread_self();
    uint64_t owner = 0;
    if (self && owner_of(tid, &owner))
        mac_bthread_wait_for(self->object, true, owner);
    err = block(k, Q_WRITE, mgen, firstfit, -1, false, &i);
    if (self)
        mac_bthread_wait_for(self->object, false, 0);
    if (!err)
        r[0] = g_el[i].ret & ~(uint32_t)D_RWL_MTX_WAIT;
    if (i != NONE)
        elem_free(i);
    kwq_release(k, true, false);
    return err;
}

static void cv_update(kwq *k, uint32_t mgen, uint32_t ugen, uint32_t sgen)
{
    bool sinit = (sgen & D_CV_C) != 0;
    if (k->kflags & KF_ZEROED) {
        k->lword = mgen;
        k->uword = ugen;
        k->sword = sgen;
        k->kflags &= (uint16_t)~KF_ZEROED;
    } else {
        if (seq_higher(mgen, k->lword))
            k->lword = mgen;
        if (seq_higher(ugen, k->uword))
            k->uword = ugen;
        if (sinit && seq_higher(sgen, k->sword))
            k->sword = sgen;
    }
    if (sinit && seq_lower(k->lastunlockseq, sgen))
        k->lastunlockseq = sgen & D_PTHRW_COUNT;
}

static void cv_free_items(kwq *k, uint32_t upto, bool all)
{
    int32_t i;
    while ((i = k->q[Q_WRITE].head) != NONE) {
        elem *e = &g_el[i];
        if (!all && seq_higher(e->lockseq, upto))
            break;
        if (e->state == W_WAIT) {
            grant(k, Q_WRITE, i, D_PTHRW_INC | D_CV_M | D_RWL_MTX_WAIT);
        } else {
            queue_remove(k, Q_WRITE, i);
            elem_free(i);
            k->fakecount--;
        }
    }
}

static void cv_fixup(kwq *k, uint32_t *bits)
{
    if (seq_same(k->lword, k->sword)) {
        if (k->inqueue)
            cv_free_items(k, k->lword, false);
        k->lword = k->uword = k->sword = 0;
        k->kflags |= KF_ZEROED;
        *bits |= D_CV_C;
    } else if (k->inqueue && k->fakecount == k->inqueue) {
        *bits |= D_CV_P;
    }
}

static void cv_fake(kwq *k, uint8_t state, uint32_t seq)
{
    int32_t i = elem_new(state, seq);
    if (i == NONE)
        return;
    if (queue_insert(k, Q_WRITE, i, false))
        elem_free(i);
    else
        k->fakecount++;
}

static void cv_broadcast(kwq *k, uint32_t upto, uint32_t *bits)
{
    uint32_t woke = 0;
    for (int32_t i = k->q[Q_WRITE].head; i != NONE;) {
        elem *e = &g_el[i];
        int32_t next = e->next;
        if (seq_higher(e->lockseq, upto))
            break;
        if (e->state == W_WAIT) {
            if (!waiter_cancelled(e)) {
                grant(k, Q_WRITE, i, D_RWL_MTX_WAIT);
                woke += D_PTHRW_INC;
            }
        } else {
            queue_remove(k, Q_WRITE, i);
            elem_free(i);
            k->fakecount--;
        }
        i = next;
    }
    if (seq_diff(k->lword, k->sword))
        cv_fake(k, W_BROADCAST, upto);
    *bits |= woke;
}

static int32_t cv_find_signal(const kwq *k, uint32_t upto, uint32_t signalseq)
{
    int32_t found = NONE;
    for (int32_t i = k->q[Q_WRITE].head; i != NONE; i = g_el[i].next) {
        const elem *e = &g_el[i];
        if (e->state == W_PREPOST || e->state == W_BROADCAST) {
            if (e->state == W_PREPOST && seq_higher(e->lockseq, upto))
                return found;
            if (seq_lower(e->lockseq, upto))
                continue;
            return i;
        }
        if (seq_higher(e->lockseq, upto))
            return found;
        if (!waiter_cancelled(e)) {
            if (seq_higher_eq(e->lockseq, signalseq))
                return i;
            if (found == NONE)
                found = i;
        }
    }
    return found;
}

static int cv_signal(uint64_t cv, uint32_t cgen, uint32_t cugen, uint32_t csgen, uint32_t flags, bool all,
                     uint32_t port, uint64_t r[2])
{
    uint32_t upto = cgen & D_PTHRW_COUNT;
    uint32_t from = (cugen & D_PTHRW_COUNT) + D_PTHRW_INC;
    if ((port == 0 && seq_higher(from, upto)) || seq_higher(csgen, upto))
        return E_INVAL;
    uint64_t target = 0;
    if (port != 0 && mac_ipc_kobject(port, &target) != MAC_KO_THREAD)
        return E_SRCH;
    kwq *k;
    int err = kwq_find(cv, cgen, cugen, csgen, flags, T_CVAR, false, &k);
    if (err)
        return err;
    uint32_t bits = 0;
    cv_update(k, cgen, cugen, csgen);
    if (!all && seq_diff(k->lword, k->sword)) {
        if (port != 0) {
            int32_t i = k->q[Q_WRITE].head;
            while (i != NONE && !(g_el[i].state == W_WAIT && g_el[i].thread == target))
                i = g_el[i].next;
            if (i == NONE) {
                all = true;
            } else {
                uint32_t seq = g_el[i].lockseq;
                grant(k, Q_WRITE, i, D_RWL_MTX_WAIT);
                if (seq_higher(seq, upto) || seq_lower(seq, from))
                    all = true;
                else
                    bits += D_PTHRW_INC;
            }
        } else {
            int32_t i = cv_find_signal(k, upto, from);
            if (i == NONE) {
                cv_fake(k, W_PREPOST, upto);
            } else if (g_el[i].state == W_WAIT) {
                if (seq_lower(g_el[i].lockseq, from)) {
                    all = true;
                } else {
                    grant(k, Q_WRITE, i, D_RWL_MTX_WAIT);
                    bits += D_PTHRW_INC;
                }
            } else if (g_el[i].state == W_PREPOST) {
                g_el[i].count++;
            }
        }
    }
    if (all)
        cv_broadcast(k, upto, &bits);
    k->sword += bits & D_PTHRW_COUNT;
    cv_fixup(k, &bits);
    r[0] = bits;
    kwq_release(k, true, false);
    return 0;
}

static int64_t cv_timeout(int64_t sec, uint32_t nsec)
{
    nsec &= 0x3fffffffu;
    if (sec == 0 && nsec == 0)
        return -1;
    uint64_t s = (uint64_t)sec;
    if (s > (uint64_t)INT64_MAX / 1000000000ull - 1)
        return -1;
    return (int64_t)(s * 1000000000ull + nsec);
}

static int cv_wait(uint64_t cv, uint64_t cvlsgen, uint32_t cvugen, uint64_t mutex, uint64_t mugen, uint32_t flags,
                   int64_t sec, uint32_t nsec, uint64_t r[2])
{
    uint32_t csgen = (uint32_t)(cvlsgen >> 32), cgen = (uint32_t)cvlsgen;
    uint32_t ugen = (uint32_t)(mugen >> 32), mgen = (uint32_t)mugen;
    uint32_t lockseq = cgen & D_PTHRW_COUNT;
    if (seq_higher_eq(csgen, lockseq))
        return E_INVAL;
    kwq *k;
    int err = kwq_find(cv, cgen, cvugen, csgen, flags, T_CVAR, false, &k);
    if (err)
        return err;
    if (mutex) {
        uint64_t mr[2] = { 0, 0 };
        err = mutexdrop(mutex, mgen, ugen, flags, mr);
        if (err) {
            kwq_release(k, true, false);
            return err;
        }
    }
    cv_update(k, cgen, cvugen, csgen);
    int32_t found = NONE;
    for (int32_t i = k->q[Q_WRITE].head; i != NONE; i = g_el[i].next)
        if (seq_higher_eq(g_el[i].lockseq, cgen)) {
            if (g_el[i].state != W_WAIT || g_el[i].lockseq == lockseq)
                found = i;
            break;
        }
    if (found != NONE) {
        elem *e = &g_el[found];
        uint32_t bits = 0;
        if (e->state == W_PREPOST) {
            if (e->lockseq == lockseq) {
                if (--e->count == 0) {
                    queue_remove(k, Q_WRITE, found);
                    elem_free(found);
                    k->fakecount--;
                }
            } else {
                cv_broadcast(k, e->lockseq, &bits);
            }
        } else if (e->state == W_WAIT) {
            err = E_BUSY;
        }
        if (!err) {
            bits |= D_PTHRW_INC;
            k->sword += D_PTHRW_INC;
            cv_fixup(k, &bits);
            r[0] = bits;
        }
        kwq_release(k, true, false);
        return err;
    }
    int32_t i;
    err = block(k, Q_WRITE, cgen, false, cv_timeout(sec, nsec), true, &i);
    if (i == NONE) {
        kwq_release(k, true, false);
        return err;
    }
    elem *e = &g_el[i];
    if (err) {
        k->sword += D_PTHRW_INC;
        if (seq_same(k->lword, k->sword)) {
            err |= D_ECVCLEARED;
            if (k->inqueue)
                cv_free_items(k, k->lword, true);
            k->lword = k->uword = k->sword = 0;
            k->kflags |= KF_ZEROED;
        } else if (k->inqueue && k->fakecount == k->inqueue) {
            err |= D_ECVPREPOST;
        }
    } else {
        r[0] = (e->ret & D_CV_M) ? D_PTHRW_INC | D_CV_C : 0;
    }
    elem_free(i);
    kwq_release(k, true, false);
    return err;
}

static int cv_clrprepost(uint64_t cv, uint32_t cvgen, uint32_t cvugen, uint32_t cvsgen, uint32_t preposeq,
                         uint32_t flags)
{
    bool mutex = (flags & D_MTX_MUTEX) != 0;
    kwq *k;
    int err = kwq_find(cv, cvgen, cvugen, mutex ? 0 : cvsgen, flags, mutex ? T_MTX : T_CVAR, mutex, &k);
    if (err)
        return err;
    if (mutex) {
        bool firstfit = (flags & D_MTX_POLICY_MASK) == D_MTX_FIRSTFIT;
        if (firstfit && k->pp_count && seq_lower_eq(k->pp_lseq, cvgen))
            clear_prepost(k);
    } else {
        cv_free_items(k, preposeq, false);
    }
    kwq_release(k, true, mutex);
    return 0;
}

static uint32_t count_to(const queue *q, uint32_t upto)
{
    if (q->count == 0 || seq_higher(q->first, upto))
        return 0;
    if (upto == q->first)
        return 1;
    uint32_t n = 0;
    for (int32_t i = q->head; i != NONE; i = g_el[i].next) {
        uint32_t seq = g_el[i].lockseq;
        if (seq_higher(seq, upto))
            break;
        n++;
        if (upto == seq)
            break;
    }
    return n;
}

static bool seq_till(const kwq *k, uint32_t upto, uint32_t want, uint32_t *count)
{
    uint32_t n = 0;
    for (int i = 0; i < 2; i++) {
        n += count_to(&k->q[i], upto);
        if (n >= want)
            break;
    }
    *count = n;
    return n != 0 && n >= want;
}

static int rw_lowest(const kwq *k, int flags, uint32_t premgen, uint32_t lowest[2])
{
    int type = 0, n = 0, kinds[2] = { 0, 0 };
    uint32_t seqs[2] = { 0, 0 };
    lowest[Q_READ] = lowest[Q_WRITE] = 0;
    if (k->q[Q_READ].count || (flags & UL_PREPOST_READ)) {
        uint32_t fr = premgen;
        if (k->q[Q_READ].count) {
            fr = k->q[Q_READ].first;
            if ((flags & UL_PREPOST_READ) && seq_lower(premgen, fr))
                fr = premgen;
        }
        type |= RW_HAS_READ;
        lowest[Q_READ] = seqs[n] = fr;
        kinds[n++] = RW_READ;
    }
    if (k->q[Q_WRITE].count || (flags & UL_PREPOST_WRITE)) {
        uint32_t fw = premgen;
        if (k->q[Q_WRITE].count) {
            fw = k->q[Q_WRITE].first;
            if ((flags & UL_PREPOST_WRITE) && seq_lower(premgen, fw))
                fw = premgen;
        }
        type |= RW_HAS_WRITE;
        lowest[Q_WRITE] = seqs[n] = fw;
        kinds[n++] = RW_WRITE;
    }
    int low = kinds[0];
    if (n > 1 && seq_lower(seqs[1], seqs[0]))
        low = kinds[1];
    return type | low;
}

static uint32_t rw_grant(kwq *k, uint32_t rw_wc, int flags, uint32_t premgen, bool *self_granted)
{
    uint32_t lowest[2];
    k->lastseqword = rw_wc;
    k->lastunlockseq = rw_wc & D_PTHRW_COUNT;
    k->kflags &= (uint16_t)~KF_OVERLAP;
    int type = rw_lowest(k, flags, premgen, lowest);
    uint32_t bits = 0, low_writer = lowest[Q_WRITE];
    *self_granted = false;
    if ((type & 0xff) == RW_READ) {
        bool writers = (type & RW_HAS_WRITE) != 0;
        uint32_t need = 0;
        if (writers) {
            bits |= D_RWL_W | D_RWL_K;
            need = count_to(&k->q[Q_READ], low_writer);
            if ((flags & UL_PREPOST_READ) && seq_lower(premgen, low_writer)) {
                *self_granted = true;
                need++;
            }
        } else {
            k->kflags |= KF_OVERLAP;
            need = k->q[Q_READ].count;
            if (flags & UL_PREPOST_READ) {
                *self_granted = true;
                need++;
            }
        }
        bits += need << 8;
        k->nextseqword = (rw_wc & D_PTHRW_COUNT) + bits;
        while (k->q[Q_READ].count && (!writers || seq_lower(k->q[Q_READ].first, low_writer)))
            grant(k, Q_READ, k->q[Q_READ].head, bits);
    } else if ((type & 0xff) == RW_WRITE) {
        bits = D_PTHRW_INC | D_RWL_K | D_RWL_E;
        if ((flags & UL_PREPOST_WRITE) && low_writer == premgen) {
            *self_granted = true;
            if (k->q[Q_WRITE].count)
                bits |= D_RWL_W;
        } else {
            if (k->q[Q_WRITE].count > 1 || (flags & UL_PREPOST_WRITE))
                bits |= D_RWL_W;
            grant(k, Q_WRITE, k->q[Q_WRITE].head, bits);
        }
        k->nextseqword = (rw_wc & D_PTHRW_COUNT) + bits;
    }
    return bits;
}

static bool rw_check_init(kwq *k, uint32_t lgen)
{
    if (!(lgen & D_RWL_INIT))
        return false;
    if (!(k->kflags & KF_INITCLEARED)) {
        clear_reinit(k);
        k->kflags |= KF_INITCLEARED;
    }
    return true;
}

static int rw_lock(uint64_t addr, bool write, uint32_t lgen, uint32_t ugen, uint32_t rw_wc, uint32_t flags,
                   uint64_t r[2])
{
    uint32_t lockseq = lgen & D_PTHRW_COUNT;
    kwq *k;
    int err = kwq_find(addr, lgen, ugen, rw_wc, flags, T_RW, false, &k);
    if (err)
        return err;
    rw_check_init(k, lgen);
    if (!write && (k->kflags & KF_OVERLAP) && !(rw_wc & D_RWS_WSV) && !(lgen & D_RWL_W) &&
        (seq_lower_eq(rw_wc, k->nextseqword) || seq_higher_eq(k->lastseqword, rw_wc))) {
        k->nextseqword += D_PTHRW_INC;
        r[0] = D_PTHRW_INC | (k->nextseqword & D_PTHRW_BITS) | D_RWL_M;
        kwq_release(k, false, false);
        return 0;
    }
    if (k->pp_count && seq_lower_eq(lockseq, k->pp_lseq) && --k->pp_count == 0) {
        uint32_t pp_sseq = k->pp_sseq;
        clear_prepost(k);
        k->kflags &= (uint16_t)~KF_INITCLEARED;
        bool self;
        uint32_t bits = rw_grant(k, pp_sseq, (write ? UL_PREPOST_WRITE : UL_PREPOST_READ) | UL_PREPOST, lockseq, &self);
        if (self) {
            r[0] = bits;
            kwq_release(k, false, false);
            return 0;
        }
    }
    int32_t i;
    err = block(k, write ? Q_WRITE : Q_READ, lgen, false, -1, false, &i);
    if (!err)
        r[0] = g_el[i].ret;
    if (i != NONE)
        elem_free(i);
    kwq_release(k, false, false);
    return err;
}

static int rw_unlock(uint64_t addr, uint32_t lgen, uint32_t ugen, uint32_t rw_wc, uint32_t flags, uint64_t r[2])
{
    uint32_t curgen = lgen & D_PTHRW_COUNT;
    kwq *k;
    int err = kwq_find(addr, lgen, ugen, rw_wc, flags, T_RW, false, &k);
    if (err)
        return err;
    bool init = rw_check_init(k, lgen);
    uint32_t bits = 0;
    if (k->lastunlockseq != D_RWL_INIT && seq_lower(ugen, k->lastunlockseq)) {
        r[0] = 0;
        kwq_release(k, false, false);
        return 0;
    }
    uint32_t diff = count_between(lgen, ugen), count = 0;
    if (!seq_till(k, curgen, diff, &count)) {
        if ((k->pp_sseq & D_RWS_S) || seq_higher_eq(rw_wc, k->pp_sseq)) {
            k->pp_count = diff - count;
            k->pp_lseq = curgen;
            k->pp_sseq = rw_wc;
            bits = lgen;
        }
        r[0] = bits;
        kwq_release(k, false, false);
        return 0;
    }
    if (init && (k->kflags & KF_INITCLEARED))
        k->kflags &= (uint16_t)~KF_INITCLEARED;
    clear_prepost(k);
    bool self;
    r[0] = rw_grant(k, rw_wc, 0, 0, &self);
    kwq_release(k, false, false);
    return 0;
}

int mac_sys_b_psynch(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    int err;
    mac_lock_take(&g_lock);
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 297:
    case 298:
        err = E_SRCH;
        break;
    case 299:
    case 300:
        err = 0;
        break;
    case 309:
        err = E_NOTSUP;
        break;
    case 301:
        err = mutexwait(a[0], (uint32_t)a[1], (uint32_t)a[2], a[3], (uint32_t)a[4], r);
        break;
    case 302:
        err = mutexdrop(a[0], (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[4], r);
        break;
    case 303:
        if (((uint32_t)a[2] >> 8) > THREAD_MAX)
            err = E_BUSY;
        else
            err = cv_signal(a[0], (uint32_t)a[1], (uint32_t)(a[2] >> 32), (uint32_t)(a[1] >> 32), (uint32_t)a[3], true,
                            0, r);
        break;
    case 304:
        err = cv_signal(a[0], (uint32_t)a[1], (uint32_t)a[2], (uint32_t)(a[1] >> 32), (uint32_t)a[7], false,
                        (uint32_t)a[3], r);
        break;
    case 305:
        err = cv_wait(a[0], a[1], (uint32_t)a[2], a[3], a[4], (uint32_t)a[5], (int64_t)a[6], (uint32_t)a[7], r);
        break;
    case 306:
    case 307:
        err = rw_lock(a[0], nr == 307, (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3], (uint32_t)a[4], r);
        break;
    case 308:
        err = rw_unlock(a[0], (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3], (uint32_t)a[4], r);
        break;
    case 312:
        err = cv_clrprepost(a[0], (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3], (uint32_t)a[5], (uint32_t)a[6]);
        break;
    default:
        err = 78;
        break;
    }
    /// coverage:end
    mac_lock_drop(&g_lock);
    if (!err)
        r[0] = (uint32_t)r[0];
    return err;
}

void mac_psynch_abort(uint64_t object)
{
    mac_lock_take(&g_lock);
    for (int i = 0; i < ELEMS; i++) {
        elem *e = &g_el[i];
        if (e->used && e->state == W_WAIT && e->abortable && !e->woken && e->thread == object) {
            e->interrupted = true;
            mac_cond_wake(&e->cond);
        }
    }
    mac_lock_drop(&g_lock);
}
