/**
 * @file thread.c
 * @brief Threads: clone with L_CLONE_THREAD over host threads, thread exit and
 * the futex.
 *
 * A thread is a host thread with a context of its own over the one guest
 * address space. The child of a clone starts at the instruction after the
 * `svc`, which the build made a function entry (guests/linux lift.rs), with
 * the parent's registers, x0 = 0 and the stack and thread pointer clone
 * gave it. A clone without the flags of a thread is a fork (process.c).
 */
#include "arch.h"
#include "hostio.h"
#include "hostmisc.h"
#include "hostfs2.h"
#include "compat.h"
#include "gorder.h"
#include "linux_priv.h"
#include "mnt.h"
#include "lxmisc.h"
#include "sys_keys.h"

#include <stdlib.h>
#include <string.h>


typedef struct waiter {
    uint64_t addr;
    uint32_t bits;
    int *winner;
    int index;
    struct waiter *next;
} waiter;

lx_mutex lx_big = LX_MUTEX_INIT;
lx_cond lx_ended = LX_COND_INIT;
static lx_mutex fx_lock = LX_MUTEX_INIT;
static lx_cond fx_cond = LX_COND_INIT;
static waiter *fx_waiters;
static uint64_t g_child_gen;

/** @brief A vector has one winner and doorbell, even after a key is requeued. No guest pointers cross fork. */
typedef struct shared_wait {
    int32_t owner;
    uint32_t count, bits, gate;
    int winner;
    lx_futex_key keys[128];
} shared_wait;

typedef struct shared_queue {
    size_t used;
    shared_wait slots[1024];
} shared_queue;

static shared_queue *queue;
static unsigned mixed;

void lx_futex_init(void)
{
    queue = hmx_futex_table(sizeof *queue);
}

void lx_child_event(void)
{
    lx_mutex_lock(&fx_lock);
    g_child_gen++;
    lx_cond_broadcast(&fx_cond);
    lx_mutex_unlock(&fx_lock);
}

uint64_t lx_child_gen(void)
{
    lx_mutex_lock(&fx_lock);
    uint64_t g = g_child_gen;
    lx_mutex_unlock(&fx_lock);
    return g;
}

bool lx_child_wait(uint64_t gen)
{
    lx_mutex_lock(&fx_lock);
    while (g_child_gen == gen && !lx_signal_ready())
        lx_cond_wait(&fx_cond, &fx_lock, -1);
    bool sig = g_child_gen == gen;
    lx_mutex_unlock(&fx_lock);
    return sig;
}

void lx_threads_fork(int step)
{
    static const lx_mutex fresh_mutex = LX_MUTEX_INIT;
    static const lx_cond fresh_cond = LX_COND_INIT;
    switch (step) {
    case RL_FORK_PREPARE:
        lx_mutex_lock(&lx_exec_policy);
        lx_aio_fork(step);
        lx_mutex_lock(&lx_big);
        lx_aio_budget_fork(true);
        lx_mutex_lock(&fx_lock);
        break;
    case RL_FORK_PARENT:
        lx_mutex_unlock(&fx_lock);
        lx_aio_budget_fork(false);
        lx_mutex_unlock(&lx_big);
        lx_aio_fork(step);
        lx_mutex_unlock(&lx_exec_policy);
        break;
    default: {
        lx_aio_fork(step);
        lx_exec_policy = fresh_mutex;
        lx_big = fresh_mutex;
        fx_lock = fresh_mutex;
        fx_cond = fresh_cond;
        lx_ended = fresh_cond;
        fx_waiters = NULL;
        mixed = 0;
        lx_thread *me = lx_cur();
        for (lx_thread *t = lx.threads, *next; t; t = next) {
            next = t->next;
            if (t == me)
                continue;
            hio_waker_free(t->waker);
            free(t);
        }
        hio_waker_free(me->waker);
        me->waker = hio_waker_new();
        me->next = NULL;
        me->main = true;
        for (int s = 0; s <= L_NSIG; s++)
            me->pending[s].queued = false;
        lx_signal_fork_child();
        lx.threads = me;
        lx.live = 1;
        break;
    }
    }
}

void lx_thread_kick(lx_thread *t)
{
    lx_mutex_lock(&lx_big);
    if (t->waker)
        hio_waker_kick(t->waker);
    if (t->futex_gate)
        hmx_futex_ring(t->futex_gate);
    lx_mutex_unlock(&lx_big);
    lx_mutex_lock(&fx_lock);
    lx_cond_broadcast(&fx_cond);
    lx_mutex_unlock(&fx_lock);
}

int64_t lx_wait(int h, uint32_t events, int64_t timeout_ns)
{
    lx_thread *t = lx_cur();
    int64_t end = timeout_ns < 0 ? 0 : (int64_t)rl_clock_ns() + timeout_ns;
    for (;;) {
        int64_t left = -1;
        if (timeout_ns >= 0) {
            left = end - (int64_t)rl_clock_ns();
            if (left < 0)
                left = 0;
        }
        int64_t r = hio_wait(h, events, left, t->waker);
        if (r != -L_EINTR)
            return r;
        hio_waker_clear(t->waker);
        if (lx_signal_ready())
            return -L_EINTR;
    }
}

int64_t lx_epoll_wait(int ep, hio_epoll_event *out, int max, int64_t timeout_ns)
{
    lx_thread *t = lx_cur();
    int64_t end = timeout_ns < 0 ? 0 : (int64_t)rl_clock_ns() + timeout_ns;
    for (;;) {
        int64_t left = -1;
        if (timeout_ns >= 0) {
            left = end - (int64_t)rl_clock_ns();
            if (left < 0)
                left = 0;
        }
        int64_t r = hio_epoll_wait(ep, out, max, left, t->waker);
        if (r != -L_EINTR)
            return r;
        hio_waker_clear(t->waker);
        if (lx_signal_ready())
            return -L_EINTR;
    }
}

static uint32_t futex_word(uint64_t addr)
{
    return lx_g32(__atomic_load_n((uint32_t *)(rl_mem_base() + addr), __ATOMIC_SEQ_CST));
}

static bool live(shared_wait *w)
{
    if (w->owner && w->owner != lx.pid && !hio_pid_alive(w->owner))
        w->owner = 0;
    return w->owner != 0;
}

static int64_t select_waiters(lx_futex_key src, uint32_t wake, uint32_t bits, lx_futex_key dst, uint32_t move,
                              uint64_t addr, const uint32_t *expect)
{
    int64_t done = 0;
    hmx_futex_lock();
    if (expect && futex_word(addr) != *expect) {
        hmx_futex_unlock();
        return -L_EAGAIN;
    }
    for (size_t i = 0; i < queue->used && (wake || move); i++) {
        shared_wait *w = &queue->slots[i];
        if (!w->owner || w->winner >= 0 || !(w->bits & bits))
            continue;
        for (uint32_t j = 0; j < w->count && (wake || move); j++) {
            lx_futex_key *k = &w->keys[j];
            if (k->offset != src.offset || k->pid != src.pid || k->ino != src.ino || k->dev != src.dev)
                continue;
            if (!live(w))
                break;
            done++;
            if (wake) {
                wake--;
                w->winner = (int)j;
                hmx_futex_ring(&w->gate);
                break;
            }
            *k = dst;
            move--;
        }
    }
    hmx_futex_unlock();
    return done;
}

static lx_futex_key private_key(uint64_t addr)
{
    return (lx_futex_key){.pid = -lx.pid, .offset = addr};
}

int64_t lx_futex_shared(uint64_t addr, uint32_t wake, uint32_t bits, const uint64_t *target, uint32_t move, const uint32_t *expect)
{
    lx_futex_key src, dst = {0};
    lx_mutex_lock(&lx_big);
    int64_t rc = lx_futex_key_at(addr, &src);
    if (!rc && target)
        rc = lx_futex_key_at(*target, &dst);
    if (!rc && queue)
        rc = select_waiters(src, wake, bits, dst, move, addr, expect);
    else if (!rc && (!src.pid || (target && !dst.pid)))
        rc = -L_ENOSYS;
    lx_mutex_unlock(&lx_big);
    if (rc || queue)
        return rc;
    return target ? lx_futex_cmp_requeue(addr, wake, *target, move, expect) : lx_futex_wake(addr, wake, bits);
}

static int64_t local_waitv(const lx_futex_entry *entries, uint32_t count, int64_t timeout_ns, uint32_t bits);

/** @brief Publish all keys after checking all words. Signal delivery advances the gate under lx_big;
 * a wake advances it under the table lock. Neither may slip between checking and parking. */
static int64_t shared_waitv(const lx_futex_entry *entries, uint32_t count, int64_t timeout_ns, uint32_t bits)
{
    lx_futex_key keys[128];
    bool local = false;
    int64_t rc = 0;
    lx_thread *t = lx_cur();
    lx_mutex_lock(&lx_big);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t a = entries[i].addr;
        if (a & 3)
            rc = -L_EINVAL;
        else if (entries[i].flags & L_FUTEX_PRIVATE) {
            local = true;
            keys[i] = private_key(a);
            if (!lx_ok(a, 4, RL_VM_R))
                rc = -L_EFAULT;
        } else {
            rc = lx_futex_key_at(a, &keys[i]);
            if (!rc && !queue && !keys[i].pid)
                rc = -L_ENOSYS;
        }
        if (rc)
            break;
    }
    if (rc || !queue) {
        lx_mutex_unlock(&lx_big);
        return rc ? rc : local_waitv(entries, count, timeout_ns, bits);
    }
    lx_mutex_lock(&fx_lock);
    hmx_futex_lock();
    for (uint32_t i = 0; i < count; i++) {
        if (futex_word(entries[i].addr) != entries[i].value) {
            rc = -L_EAGAIN;
            goto out;
        }
    }
    size_t i = 0;
    while (i < queue->used && live(&queue->slots[i]))
        i++;
    if (i == sizeof queue->slots / sizeof queue->slots[0]) {
        rc = -L_ENOMEM;
        goto out;
    }
    if (i == queue->used)
        queue->used++;
    shared_wait *w = &queue->slots[i];
    memcpy(w->keys, keys, count * sizeof *keys);
    w->bits = bits;
    w->count = count;
    w->winner = -1;
    w->owner = lx.pid;
    t->futex_gate = &w->gate;
    if (local)
        mixed++;
    int64_t now = (int64_t)rl_clock_ns();
    int64_t end = timeout_ns > INT64_MAX - now ? INT64_MAX : now + timeout_ns;
    while (w->winner < 0 && !rc) {
        uint32_t generation = __atomic_load_n(&w->gate, __ATOMIC_ACQUIRE);
        if (lx_signal_ready()) {
            rc = timeout_ns >= 0 ? -L_ERESTART_RESTARTBLOCK : -L_ERESTARTSYS;
            break;
        }
        int64_t left = timeout_ns < 0 ? -1 : end - (int64_t)rl_clock_ns();
        if (timeout_ns >= 0 && left <= 0) {
            rc = -L_ETIMEDOUT;
            break;
        }
        hmx_futex_unlock();
        lx_mutex_unlock(&fx_lock);
        lx_mutex_unlock(&lx_big);
        rc = hmx_futex_park(&w->gate, generation, left);
        lx_mutex_lock(&lx_big);
        lx_mutex_lock(&fx_lock);
        hmx_futex_lock();
    }
    if (w->winner >= 0)
        rc = w->winner;
    t->futex_gate = NULL;
    w->owner = 0;
    if (local)
        mixed--;
out:
    hmx_futex_unlock();
    lx_mutex_unlock(&fx_lock);
    lx_mutex_unlock(&lx_big);
    return rc;
}

int lx_futex_wake(uint64_t a, uint32_t n, uint32_t bits)
{
    int woke = 0;
    lx_mutex_lock(&fx_lock);
    for (waiter *w = fx_waiters; w && (uint32_t)woke < n; w = w->next)
        if (*w->winner < 0 && w->addr == a && (w->bits & bits)) {
            *w->winner = w->index;
            woke++;
        }
    if (mixed && (uint32_t)woke < n)
        woke += (int)select_waiters(private_key(a), n - (uint32_t)woke, bits, private_key(0), 0, a, NULL);
    if (woke)
        lx_cond_broadcast(&fx_cond);
    lx_mutex_unlock(&fx_lock);
    return woke;
}

int64_t lx_futex_requeue(uint64_t a, uint32_t nwake, uint64_t a2, uint32_t nrequeue)
{
    return lx_futex_cmp_requeue(a, nwake, a2, nrequeue, NULL);
}

int64_t lx_futex_cmp_requeue(uint64_t a, uint32_t nwake, uint64_t a2, uint32_t nrequeue, const uint32_t *expected)
{
    int64_t done = 0;
    uint32_t moved = 0;
    lx_mutex_lock(&fx_lock);
    if (expected && futex_word(a) != *expected) {
        lx_mutex_unlock(&fx_lock);
        return -L_EAGAIN;
    }
    for (waiter *w = fx_waiters; w; w = w->next) {
        if (*w->winner >= 0 || w->addr != a)
            continue;
        if ((uint32_t)done < nwake) {
            *w->winner = w->index;
            done++;
        } else if (moved < nrequeue) {
            w->addr = a2;
            moved++;
            done++;
        }
    }
    if (mixed) {
        uint32_t left = (uint32_t)done < nwake ? nwake - (uint32_t)done : 0;
        done += select_waiters(private_key(a), left, ~0u, private_key(a2), nrequeue - moved, a, NULL);
    }
    if (done)
        lx_cond_broadcast(&fx_cond);
    lx_mutex_unlock(&fx_lock);
    return done;
}

int64_t lx_futex_wait(uint64_t a, uint32_t val, int64_t timeout_ns, uint32_t bits)
{
    if (!lx_ok(a, 4, RL_VM_R) || (a & 3))
        return -L_EFAULT;
    const lx_futex_entry entry = {a, val, 0};
    return local_waitv(&entry, 1, timeout_ns, bits);
}

int64_t lx_futex_waitv(const lx_futex_entry *entries, uint32_t count, int64_t timeout_ns, uint32_t bits)
{
    for (uint32_t i = 0; i < count; i++)
        if (entries[i].flags == 2)
            return shared_waitv(entries, count, timeout_ns, bits);
    return local_waitv(entries, count, timeout_ns, bits);
}

static int64_t local_waitv(const lx_futex_entry *entries, uint32_t count, int64_t timeout_ns, uint32_t bits)
{
    waiter local;
    waiter *nodes = count == 1 ? &local : calloc(count, sizeof *nodes);
    if (!nodes)
        return -L_ENOMEM;
    int winner = -1;
    int64_t rc = 0;
    lx_mutex_lock(&fx_lock);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t addr = entries[i].addr;
        if ((addr & 3) || !lx_ok(addr, 4, RL_VM_R)) {
            rc = (addr & 3) ? -L_EINVAL : -L_EFAULT;
            goto out;
        }
        if (futex_word(addr) != entries[i].value) {
            rc = -L_EAGAIN;
            goto out;
        }
    }
    for (uint32_t i = count; i > 0; i--) {
        nodes[i - 1] = (waiter){entries[i - 1].addr, bits, &winner, (int)i - 1, fx_waiters};
        fx_waiters = &nodes[i - 1];
    }
    int64_t now = (int64_t)rl_clock_ns();
    int64_t end = timeout_ns > INT64_MAX - now ? INT64_MAX : now + timeout_ns;
    while (winner < 0) {
        if (lx_signal_ready()) {
            rc = timeout_ns >= 0 ? -L_ERESTART_RESTARTBLOCK : -L_ERESTARTSYS;
            break;
        }
        int64_t left = -1;
        if (timeout_ns >= 0) {
            left = end - (int64_t)rl_clock_ns();
            if (left <= 0) {
                rc = -L_ETIMEDOUT;
                break;
            }
        }
        lx_cond_wait(&fx_cond, &fx_lock, left);
    }
    waiter **p = &fx_waiters;
    while (*p != nodes)
        p = &(*p)->next;
    *p = nodes[count - 1].next;
    if (winner >= 0)
        rc = winner;
out:
    lx_mutex_unlock(&fx_lock);
    if (nodes != &local)
        free(nodes);
    return rc;
}

void lx_futex_exit_wake(uint64_t addr)
{
    if (lx_futex_shared(addr, 1, ~0u, NULL, 0, NULL) <= 0)
        lx_futex_wake(addr, 1, ~0u);
}

void lx_thread_end(lx_thread *t)
{
    lx_arch_untag_as(&t->px);
    uint64_t ctid = t->clear_child_tid ? lx_arch_untag(t->clear_child_tid) : 0;
    lx_mutex_lock(&lx_big);
    for (lx_thread **p = &lx.threads; *p; p = &(*p)->next)
        if (*p == t) {
            *p = t->next;
            break;
        }
    lx_mutex_unlock(&lx_big);
    lx_keys_thread_end(t);
    lx_px_end(t);
    lx_arch_untag_as(NULL);
    if (ctid && lx_ok(ctid, 4, RL_VM_W)) {
        __atomic_store_n((uint32_t *)(rl_mem_base() + ctid), 0, __ATOMIC_SEQ_CST);
        lx_futex_exit_wake(ctid);
    }
    lx_mutex_lock(&lx_big);
    hio_waker_free(t->waker);
    t->waker = NULL;
    lx.live--;
    lx_cond_broadcast(&lx_ended);
    lx_mutex_unlock(&lx_big);
    lx_mem_thread_end(t);
}

void lx_wait_others(void)
{
    lx_mutex_lock(&lx_big);
    while (lx.live > 0)
        lx_cond_wait(&lx_ended, &lx_big, -1);
    lx_mutex_unlock(&lx_big);
}

static void thread_body(struct rl_thread *rt)
{
    lx_thread *t = rt->guest;
    rl_ctx *c = rt->ctx;
    lx_px_start(t);
    int rc = lx_arch_start_guest(c, rl_mem_base(), t->start);
    if (rc == RL_PENDING && rl_common(c)->pend.kind == RL_PEND_EXIT_PROCESS)
        lx_exit_process(rl_common(c)->pend.code);
    if (rc == RL_PENDING && rl_common(c)->pend.kind == RL_PEND_UNWIND) {
        rl_process_exit(rl_stop_code(c, "linux", "guest unwind to pc 0x%llx left the thread: no host frame holds the pad and "
                                     "the build has no pad entry there (emit.cold off)",
                                     (unsigned long long)rl_common(c)->pend.pc));
    }
    lx_thread_end(t);
}

int64_t lx_sys_clone(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    uint64_t flags = a[0];
    if (!(flags & L_CLONE_THREAD))
        return lx_fork(c, a);
    if ((flags & L_CLONE_THREAD_SET) != L_CLONE_THREAD_SET || (flags & 0xff)) {
        rl_report_unknown(0x4c58434c4f4eull, "linux", "clone with flags 0x%llx is neither a thread nor a fork", (unsigned long long)flags);
        return -L_EINVAL;
    }
    uint64_t site = lx_arch_after_trap(c);
    if (!rl_dispatch_find_ctx(c, site))
        return rl_guest_fatal(c, "linux", "clone at 0x%llx: nothing was lifted at the instruction after it", (unsigned long long)site), LX_PENDING;
    lx_thread *t = calloc(1, sizeof *t);
    struct rl_thread *rt = rl_thread_alloc();
    if (!t || !rt) {
        free(t);
        return -L_ENOMEM;
    }
    rl_ctx *n = rt->ctx;
    int ar = lx_arch_clone_regs(n, c, flags, a);
    if (ar != 0) {
        rl_thread_free(rt);
        free(t);
        return ar;
    }
    t->waker = hio_waker_new();
    if (!t->waker) {
        rl_thread_free(rt);
        free(t);
        return -L_EMFILE;
    }
    t->rt = rt;
    t->start = site;
    t->blocked = lx_cur()->blocked;
    rt->guest = t;
    lx_mutex_lock(&lx_big);
    lx_px_clone(t, lx_cur());
    t->tid = lx.next_tid++;
    t->next = lx.threads;
    lx.threads = t;
    lx.live++;
    lx_mutex_unlock(&lx_big);
    lx_mem_thread_clone(lx_cur(), t);
    if (flags & L_CLONE_PARENT_SETTID)
        lx_put_u32(a[2], (uint32_t)t->tid);
    if (flags & L_CLONE_CHILD_SETTID)
        lx_put_u32(a[lx_arch_clone_ctid_arg()], (uint32_t)t->tid);
    if (flags & L_CLONE_CHILD_CLEARTID)
        t->clear_child_tid = a[lx_arch_clone_ctid_arg()];
    if (rl_thread_spawn(rt, thread_body) != 0) {
        lx_thread_end(t);
        rl_thread_free(rt);
        free(t);
        return -L_EAGAIN;
    }
    rl_thread_detach(rt);
    return t->tid;
}

void lx_exit_process(uint32_t code)
{
    lx_aio_exit();
    lx_ipc_exit();
    lx_mutex_lock(&lx_big);
    lx_fs_shutdown();
    lx_mnt_exit();
    lx_mutex_unlock(&lx_big);
    lx_robust_exit_all();
    if (lx.death_signal)
        hio_die_by_signal(lx.death_signal);
    rl_process_exit(code);
}
