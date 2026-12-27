/**
 * @file bsd_b_threads.h
 * @brief The threads bsd_b_cases.h's scenarios start when they run through relift's layer: each a runtime thread
 * (rl_thread_spawn) with its own Mach thread port in the task's space and its own mac_bthread record, as a guest
 * thread has. BT_THREAD_ENTER, when the driver defines it, runs first on the new thread with its rl_thread.
 */
#ifndef RL_MAC_BSD_B_THREADS_H
#define RL_MAC_BSD_B_THREADS_H

#include "bsd_b_cases.h"
#include "bsync.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mach_vm.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { BT_THREADS = 64 };

typedef struct bt_thread {
    struct rl_thread *rt;
    void (*fn)(void *);
    void *arg;
    mac_bthread *bt;
} bt_thread;

static bt_thread bt_threads[BT_THREADS];
static int bt_nthreads;
static uint64_t bt_next_object = 0x7000;
static _Thread_local uint32_t bt_my_port;

static void bt_body(struct rl_thread *rt)
{
    bt_thread *t = rt->guest;
    mac_bthread_bind(t->bt);
    bt_my_port = t->bt->port;
#ifdef BT_THREAD_ENTER
    BT_THREAD_ENTER(rt);
#endif
    t->fn(t->arg);
}

static int bt_spawn(void (*fn)(void *), void *arg)
{
    if (bt_nthreads >= BT_THREADS)
        return -1;
    int h = bt_nthreads++;
    bt_thread *t = &bt_threads[h];
    uint64_t object = __atomic_add_fetch(&bt_next_object, 1, __ATOMIC_SEQ_CST);
    t->bt = mac_bthread_add(object);
    t->rt = rl_thread_alloc();
    if (!t->bt || !t->rt)
        return -1;
    t->bt->port = mac_ipc_kernel_send(MAC_KO_THREAD, object);
    t->fn = fn;
    t->arg = arg;
    t->rt->guest = t;
    return rl_thread_spawn(t->rt, bt_body) == 0 ? h : -1;
}

static void bt_join(int h)
{
    bt_thread *t = &bt_threads[h];
    rl_thread_join(t->rt);
    rl_thread_free(t->rt);
    mac_bthread_remove(t->bt);
    t->rt = NULL;
}

static uint32_t bt_self_port(void) { return bt_my_port ? bt_my_port : MAC_NAME_THREAD; }

static void *bt_ptr(uint64_t at) { return mac_host(at); }

static void bt_nap(void) { rl_sleep_ns(1000000); }

static void bt_threads_reset(void) { bt_nthreads = 0; }

/** @brief Where the guest thread start and workqueue start the drivers register live (dispatch entries of their own). */
#define BT_THREADSTART 0x100000000ull
#define BT_WQTHREAD 0x100000010ull
/** @brief libpthread's layout of what bsdthread_register takes: its pthread size and the TSD offsets it registers. */
#define BT_PTHSIZE 0x2000u
#define BT_TSD_OFFSET 0xe0u
#define BT_MTS_OFFSET 0x18u
/** @brief Each emulated pthread's allocation: a stack and then its pthread page, as libpthread's _pthread_allocate. */
#define BT_PSTACK (4 * MAC_PAGE)
#define BT_PALLOC (BT_PSTACK + 2 * MAC_PAGE)

/** @brief A thread the drivers make as libpthread does, and the registers it started with. */
typedef struct bt_pthread {
    void (*fn)(void *);
    void *arg;
    uint64_t alloc;
    uint64_t self;
    uint32_t sem;
    uint64_t seen[8];
    int started;
} bt_pthread_rec;

enum { BT_PTHREADS = 64 };
static bt_pthread_rec bt_pts[BT_PTHREADS];
static int bt_npts;

/** @brief The context of the calling thread's trap path, set by the driver (NULL: the arm64 driver's mac_bsd). */
static _Thread_local rl_ctx *bt_guest_ctx;

/** @brief Registers the driver's thread starts as libpthread's start-up does (version 56 registration data). */
static int64_t bt_pthread_register(bt_env *e, uint64_t *data)
{
    uint8_t d[56];
    memset(d, 0, sizeof d);
    uint64_t version = 56, dq = 0x40;
    uint32_t tsd = BT_TSD_OFFSET, rtk = 0x58, mts = BT_MTS_OFFSET, quantum = 0x90, jbits = 0x6c8;
    memcpy(d, &version, 8);
    memcpy(d + 8, &dq, 8);
    memcpy(d + 24, &tsd, 4);
    memcpy(d + 28, &rtk, 4);
    memcpy(d + 32, &mts, 4);
    memcpy(d + 48, &jbits, 4);
    memcpy(d + 52, &quantum, 4);
    uint64_t at = e->mem(sizeof d);
    e->put(at, d, sizeof d);
    bt_npts = 0;
    if (data)
        *data = at;
    return e->sys(366, BT_THREADSTART, BT_WQTHREAD, BT_PTHSIZE, at, sizeof d, 0x40);
}

/** @brief Ends the calling guest thread as libpthread's _pthread_terminate does: bsdthread_terminate through the
 * ISA's trap with the stack to free, the thread port and the joiner's semaphore. */
static uint64_t bt_terminate(rl_ctx *c, uint8_t *mem, uint64_t at, uint64_t size, uint32_t port, uint32_t sem)
{
#if defined(RL_MAC_X64)
    c->r[RL_X64_RDI] = at;
    c->r[RL_X64_RSI] = size;
    c->r[RL_X64_RDX] = port;
    c->r[RL_X64_R10] = sem;
    c->r[RL_X64_RAX] = 0x2000000u | 361;
    return (uint64_t)rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
#else
    c->x[0] = at;
    c->x[1] = size;
    c->x[2] = port;
    c->x[3] = sem;
    c->x[16] = 361;
    return (uint64_t)rl_svc(c, mem, 0x80);
#endif
}

/** @brief The registered thread start: records the six arguments, the stack and the TSD base it got, runs the
 * thread's function and ends the thread with bsdthread_terminate. */
static uint64_t bt_thread_start(rl_ctx *c, uint8_t *mem)
{
#if defined(RL_MAC_X64)
    rl_x64_regs x;
    rl_x64_regs_get(c, &x);
    const uint64_t got[8] = { x.r[RL_X64_RDI], x.r[RL_X64_RSI], x.r[RL_X64_RDX], x.r[RL_X64_RCX],
                              x.r[RL_X64_R8],  x.r[RL_X64_R9],  x.r[RL_X64_RSP], x.gs_base };
#else
    const uint64_t got[8] = { c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5], c->sp, c->tpidrro_el0 };
#endif
    uint32_t h;
    memcpy(&h, mac_host(got[0]), 4);
    bt_pthread_rec *t = &bt_pts[h];
    memcpy(t->seen, got, sizeof got);
    __atomic_store_n(&t->started, 1, __ATOMIC_SEQ_CST);
    bt_guest_ctx = c;
    bt_my_port = (uint32_t)got[1];
    t->fn(t->arg);
    return bt_terminate(c, mem, t->alloc, t->self - t->alloc, (uint32_t)got[1], t->sem);
}

/** @brief bsdthread_create of a pthread laid out as libpthread lays one out, with flags; its handle, or -1. */
static int bt_pthread_flags(bt_env *e, void (*fn)(void *), void *arg, uint32_t flags, int64_t *rc)
{
    *rc = -1;
    if (bt_npts >= BT_PTHREADS)
        return -1;
    int h = bt_npts++;
    bt_pthread_rec *t = &bt_pts[h];
    memset(t, 0, sizeof *t);
    t->fn = fn;
    t->arg = arg;
    t->alloc = mac_alloc(BT_PALLOC, 3);
    if (!t->alloc)
        return -1;
    t->self = t->alloc + BT_PSTACK;
    uint32_t hv = (uint32_t)h;
    e->put(t->self, &hv, 4);
    t->sem = mac_sem_create(0);
    *rc = e->sys(360, 0x5000 + (uint64_t)h, (uint64_t)(uintptr_t)arg, t->self, t->self, flags, 0);
    return *rc == (int64_t)t->self ? h : -1;
}


static bt_env *bt_pthread_env;

static int bt_pthread(void (*fn)(void *), void *arg)
{
    int64_t rc;
    return bt_pthread_flags(bt_pthread_env, fn, arg, 0x01000000u, &rc);
}

/** @brief Waits on the thread's semaphore, which bsdthread_terminate signals, then for its host thread to end. */
static void bt_pjoin(int h)
{
    bt_pthread_rec *t = &bt_pts[h];
    mac_sem_wait(t->sem, -1);
    mac_sem_destroy(t->sem);
    t->sem = 0;
}

/** @brief Waits (at most about five seconds) until no thread bsdthread_create started runs. */
static bool bt_threads_gone(void)
{
    for (int i = 0; i < 5000 && mac_thread_b_live(); i++)
        bt_nap();
    return mac_thread_b_live() == 0;
}

/** @brief Sends thread_resume (thread_act 3606) to the thread port, as a pthread_create_suspended_np caller does: the
 * mach_msg error, else the routine's kern_return_t. */
static uint64_t bt_resume(bt_env *e, uint32_t port)
{
    uint64_t buf = e->mem(256);
    uint32_t reply = mac_ipc_reply_port();
    uint32_t w[6] = { 0x1513u, 24, port, reply, 0, 3606 };
    e->put(buf, w, sizeof w);
    uint64_t a[8] = { buf, 0x200000003ull, 0x1513u | (uint64_t)24 << 32, port | (uint64_t)reply << 32,
                      (uint64_t)3606 << 32, 0, 256, 0 };
    uint64_t mr = mac_mach_msg2(NULL, a);
    uint32_t kr = 0xffffffffu;
    e->get(&kr, buf + 32, 4);
    mac_ipc_deallocate(reply);
    return mr ? mr : kr;
}

static void bt_nap_worker(void *p)
{
    (void)p;
    for (int i = 0; i < 10; i++)
        bt_nap();
}

/**
 * @brief The contract of bsdthread_register and bsdthread_create that only the layer shows (the Mac's values read with
 * lldb and from libpthread's globals, sys_b_thread.c): a create before registration is EINVAL; registration answers
 * the feature word and fills the registration data; a create without PTHREAD_START_CUSTOM or with a QoS class that
 * names none is EINVAL and starts nothing; a thread starts at the thread start with the pthread, its port, the
 * function, its argument, the stack and the flags (TSD_BASE_SET added, SUSPENDED taken away) in the six argument
 * registers, the stack in sp and the pthread's TSD as its TSD base, its port in the TSD's mach_thread_self slot;
 * bsdthread_terminate frees its stack, drops its port and signals its joiner; a suspended thread runs only after
 * thread_resume; the main thread's end waits for the others.
 */
static inline void bt_thread_contract(bt_env *e)
{
    BT_EQ(e, e->sys(360, 0x5000, 0, 0x1000, 0x1000, 0x01000000u, 0), -BT_EINVAL);
    uint64_t data = 0;
    BT_EQ(e, bt_pthread_register(e, &data), 0x400011df);
    uint8_t d[56];
    e->get(d, data, sizeof d);
    uint64_t version, main_qos, hint;
    uint32_t policy, tsd;
    memcpy(&version, d, 8);
    memcpy(&main_qos, d + 16, 8);
    memcpy(&tsd, d + 24, 4);
    memcpy(&hint, d + 36, 8);
    memcpy(&policy, d + 44, 4);
    BT_EQ(e, version, 56);
    BT_EQ(e, main_qos, 0x8ff);
    BT_EQ(e, tsd, BT_TSD_OFFSET);
    BT_EQ(e, hint, MAC_STACK_TOP & ~(MAC_PAGE - 1));
    BT_EQ(e, policy, 0);
    BT_EQ(e, bt_pthread_register(e, NULL), -BT_EINVAL);
    int64_t rc;
    BT_EQ(e, bt_pthread_flags(e, bt_nap_worker, NULL, 0, &rc), -1);
    BT_EQ(e, rc, -BT_EINVAL);
    BT_EQ(e, bt_pthread_flags(e, bt_nap_worker, NULL, 0x01000000u | 0x08000000u | 0xff, &rc), -1);
    BT_EQ(e, rc, -BT_EINVAL);
    BT_EQ(e, mac_thread_b_live(), 0);
    bt_th w = { .e = e };
    int h = bt_pthread_flags(e, bt_th_worker, &w, 0x090004fcu, &rc);
    BT_EXPECT(e, h >= 0);
    if (h < 0)
        return;
    bt_pjoin(h);
    BT_EXPECT(e, bt_threads_gone());
    bt_pthread_rec *t = &bt_pts[h];
    BT_EQ(e, t->seen[0], t->self);
    BT_EXPECT(e, t->seen[1] != 0 && t->seen[1] != MAC_NAME_THREAD);
    BT_EQ(e, t->seen[1], w.port);
    BT_EQ(e, t->seen[2], 0x5000 + (uint64_t)h);
    BT_EQ(e, t->seen[3], (uint64_t)(uintptr_t)&w);
    BT_EQ(e, t->seen[4], t->self);
    BT_EQ(e, t->seen[5], 0x190004fcu);
    BT_EQ(e, t->seen[6], t->self);
    BT_EQ(e, t->seen[7], t->self + BT_TSD_OFFSET);
    uint64_t slot = 0;
    e->get(&slot, t->self + BT_TSD_OFFSET + BT_MTS_OFFSET, 8);
    BT_EQ(e, slot, t->seen[1]);
    BT_EXPECT(e, !mac_user_span(t->alloc, 8, RL_VM_R));
    BT_EXPECT(e, mac_user_span(t->self, 8, RL_VM_RW));
    uint64_t object = 0;
    BT_EXPECT(e, mac_ipc_kobject((uint32_t)t->seen[1], &object) != MAC_KO_THREAD);
    h = bt_pthread_flags(e, bt_nap_worker, NULL, 0x01000000u | 0x20000000u, &rc);
    BT_EXPECT(e, h >= 0);
    if (h < 0)
        return;
    t = &bt_pts[h];
    for (int i = 0; i < 20; i++)
        bt_nap();
    BT_EQ(e, __atomic_load_n(&t->started, __ATOMIC_SEQ_CST), 0);
    BT_EQ(e, mac_thread_b_live(), 1);
    uint32_t port = 0;
    e->get(&port, t->self + BT_TSD_OFFSET + BT_MTS_OFFSET, 4);
    BT_EQ(e, mac_ipc_kobject(port, &object), MAC_KO_THREAD);
    BT_EQ(e, bt_resume(e, port), 0);
    bt_pjoin(h);
    BT_EQ(e, __atomic_load_n(&t->started, __ATOMIC_SEQ_CST), 1);
    BT_EQ(e, t->seen[5], 0x01000000u | 0x10000000u);
    BT_EXPECT(e, bt_threads_gone());
    h = bt_pthread_flags(e, bt_nap_worker, NULL, 0x01000000u, &rc);
    BT_EXPECT(e, h >= 0);
    BT_EQ(e, mac_thread_main_wait(), 0);
    BT_EQ(e, mac_thread_b_live(), 0);
    if (h >= 0)
        bt_pjoin(h);
}

/** @brief A work item the drivers' workqueue runs, and the queue of them. */
typedef struct bt_wqitem {
    void (*fn)(void *);
    void *arg;
    int done;
} bt_wqitem;

enum { BT_WQ_ITEMS = 1024, BT_WQ_LOG = 4096 };
static bt_wqitem *bt_wq_q[BT_WQ_ITEMS];
static int bt_wq_tail, bt_wq_head;

/** @brief What one start of a worker got: the six argument registers, sp and the TSD base. */
typedef struct bt_wqlog {
    uint64_t r[8];
} bt_wqlog;

static bt_wqlog bt_wq_log[BT_WQ_LOG];
static int bt_wq_nlog;
static mac_lock bt_wq_log_lock = MAC_LOCK_INIT;

/** @brief Calls the BSD call nr with up to four arguments through the ISA's trap on the calling guest thread's context,
 * as libpthread's stubs do; the trap's own return (RL_PENDING when the call ends the run). */
static uint64_t bt_trap_call(rl_ctx *c, uint8_t *mem, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
#if defined(RL_MAC_X64)
    c->r[RL_X64_RDI] = a0;
    c->r[RL_X64_RSI] = a1;
    c->r[RL_X64_RDX] = a2;
    c->r[RL_X64_R10] = a3;
    c->r[RL_X64_RAX] = 0x2000000u | nr;
    return (uint64_t)rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
#else
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[16] = nr;
    return (uint64_t)rl_svc(c, mem, 0x80);
#endif
}

/** @brief An event source the drivers keep on the workqueue's kqueue or a workloop, as libdispatch's dispatch_source:
 * its knote (an EV_DISPATCH read on fd, its udata this record), handler and state. */
typedef struct bt_src {
    void (*fn)(void *, int64_t);
    void *arg;
    int64_t fd;
    int64_t wfd;
    uint64_t wl;
    bool reads;
    int cancelled;
    int running;
} bt_src;

enum { BT_WLS = 16, BT_WL_ITEMS = 2048 };

/** @brief A workloop as libdispatch keeps one: a queue of items, whether a thread request is out for it, and its id. */
typedef struct bt_wl {
    uint64_t id;
    void (*fn[BT_WL_ITEMS])(void *);
    void *arg[BT_WL_ITEMS];
    int head, tail;
    int lock;
    int armed;
} bt_wl;

static bt_wl bt_wls[BT_WLS];
static int bt_nwls;
static bt_src bt_srcs[64];
static int bt_nsrcs;
static int bt_kq_bad;
static _Thread_local uint64_t bt_cur_kqid;

static void bt_wl_lock(bt_wl *w)
{
    while (__atomic_exchange_n(&w->lock, 1, __ATOMIC_ACQUIRE))
        ;
}

static void bt_wl_unlock(bt_wl *w) { __atomic_store_n(&w->lock, 0, __ATOMIC_RELEASE); }

/** @brief Fires workloop w's thread request (NOTE_WL_THREAD_REQUEST at default QoS, overcommit, as libdispatch). */
static void bt_wl_arm(bt_env *e, bt_wl *w)
{
    bt_kev c = bt_wlev(w->id, BT_EV_ADD | BT_EV_ENABLE, (int32_t)0x800008ffu, BT_NOTE_WL_THREAD_REQUEST);
    c.udata = (uint64_t)(uintptr_t)w;
    if (bt_kid(e, w->id, &c, 1, NULL, 0, BT_WL | BT_KF_ERROR_EVENTS) != 0)
        __atomic_add_fetch(&bt_kq_bad, 1, __ATOMIC_SEQ_CST);
}

/** @brief Runs workloop w's queued items in order, then drops the thread request, taking it again for an item that
 * came while it was dropping. */
static void bt_wl_drain(bt_wl *w)
{
    for (;;) {
        bt_wl_lock(w);
        if (w->head == w->tail) {
            __atomic_store_n(&w->armed, 0, __ATOMIC_SEQ_CST);
            bt_wl_unlock(w);
            return;
        }
        int h = w->head++;
        bt_wl_unlock(w);
        w->fn[h % BT_WL_ITEMS](w->arg[h % BT_WL_ITEMS]);
    }
}

/** @brief A kevent or workloop worker as libdispatch's handlers are: each event's source handler (a thread request
 * drains its workloop), then WQOPS_THREAD_KEVENT_RETURN or WORKLOOP_RETURN with the EV_ENABLE of every source still
 * alive, written at the low end of the worker's stack. */
static uint64_t bt_kevent_worker(rl_ctx *c, uint8_t *mem, const uint64_t got[8])
{
    uint32_t flags = (uint32_t)got[4];
    bool wl = (flags & 0x400000u) != 0;
    int n = (int)got[5];
    uint64_t changes = got[2] + 0x1000;
    int nch = 0;
    bt_cur_kqid = 0;
    if (wl)
        memcpy(&bt_cur_kqid, mac_host(got[3] - 8), 8);
    for (int i = 0; i < n && i < 16; i++) {
        bt_kev k;
        memcpy(&k, mac_host(got[3] + 72 * (uint64_t)i), 72);
        if (k.flags & BT_EV_ERROR)
            continue;
        if (k.filter == -17) {
            bt_wl *w = (bt_wl *)(uintptr_t)k.udata;
            if (!wl || w->id != bt_cur_kqid || k.ident != bt_cur_kqid)
                __atomic_add_fetch(&bt_kq_bad, 1, __ATOMIC_SEQ_CST);
            bt_wl_drain(w);
            continue;
        }
        bt_src *s = (bt_src *)(uintptr_t)k.udata;
        if (wl != (s->wl != 0) || (wl && s->wl != bt_cur_kqid))
            __atomic_add_fetch(&bt_kq_bad, 1, __ATOMIC_SEQ_CST);
        __atomic_add_fetch(&s->running, 1, __ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&s->cancelled, __ATOMIC_SEQ_CST)) {
            if (s->reads && bt_pthread_env->sys(3, (uint64_t)s->fd, got[2] + 0x100, 1, 0, 0, 0) != 1)
                __atomic_add_fetch(&bt_kq_bad, 1, __ATOMIC_SEQ_CST);
            s->fn(s->arg, k.data);
            bt_kev en = bt_ev(k.ident, k.filter, BT_EV_ENABLE | BT_EV_UDATA_SPECIFIC, 0, 0, k.udata);
            en.qos = k.qos;
            memcpy(mac_host(changes + 72 * (uint64_t)nch), &en, 72);
            nch++;
        }
        __atomic_sub_fetch(&s->running, 1, __ATOMIC_SEQ_CST);
    }
    return bt_trap_call(c, mem, 368, wl ? 0x100 : 0x40, nch ? changes : 0, (uint64_t)nch, 0);
}

/** @brief The registered workqueue start, as libpthread's _pthread_wqthread uses it: logs what it got, ends the thread
 * for the kevent count -1, serves the events of a kevent or workloop start, else runs queued items until none is left
 * and parks with WQOPS_THREAD_RETURN. */
static uint64_t bt_wq_start(rl_ctx *c, uint8_t *mem)
{
#if defined(RL_MAC_X64)
    rl_x64_regs x;
    rl_x64_regs_get(c, &x);
    const uint64_t got[8] = { x.r[RL_X64_RDI], x.r[RL_X64_RSI], x.r[RL_X64_RDX], x.r[RL_X64_RCX],
                              x.r[RL_X64_R8],  x.r[RL_X64_R9],  x.r[RL_X64_RSP], x.gs_base };
#else
    const uint64_t got[8] = { c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5], c->sp, c->tpidrro_el0 };
#endif
    mac_lock_take(&bt_wq_log_lock);
    int at = bt_wq_nlog++;
    if (at < BT_WQ_LOG)
        memcpy(bt_wq_log[at].r, got, sizeof got);
    mac_lock_drop(&bt_wq_log_lock);
    bt_guest_ctx = c;
    bt_my_port = (uint32_t)got[1];
    if ((int64_t)got[5] == -1)
        return bt_trap_call(c, mem, 361, 0, 0, got[1], 0);
    if (got[4] & 0x80000u)
        return bt_kevent_worker(c, mem, got);
    for (;;) {
        int h = __atomic_load_n(&bt_wq_head, __ATOMIC_SEQ_CST);
        if (h >= __atomic_load_n(&bt_wq_tail, __ATOMIC_SEQ_CST))
            break;
        if (!__atomic_compare_exchange_n(&bt_wq_head, &h, h + 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            continue;
        bt_wqitem *it = bt_wq_q[h % BT_WQ_ITEMS];
        it->fn(it->arg);
        __atomic_add_fetch(&it->done, 1, __ATOMIC_SEQ_CST);
    }
    return bt_trap_call(c, mem, 368, 0x4, 0, 0, 0);
}

/** @brief Queues it and asks the workqueue for one thread at pp, as libdispatch's dispatch_async does. */
static int64_t bt_wq_push(bt_env *e, bt_wqitem *it, uint64_t pp)
{
    int t = bt_wq_tail;
    bt_wq_q[t % BT_WQ_ITEMS] = it;
    __atomic_store_n(&bt_wq_tail, t + 1, __ATOMIC_SEQ_CST);
    return e->sys(368, 0x20, 0, 1, pp, 0, 0);
}

static bool bt_wq_wait(const bt_wqitem *it)
{
    for (int i = 0; i < 10000 && !__atomic_load_n(&it->done, __ATOMIC_SEQ_CST); i++)
        bt_nap();
    return __atomic_load_n(&it->done, __ATOMIC_SEQ_CST) != 0;
}

static void bt_wq_run(void (*fn)(void *), void *arg)
{
    bt_wqitem it = { fn, arg, 0 };
    bt_pthread_env->sys(367, 0, 0, 0, 0, 0, 0);
    if (bt_wq_push(bt_pthread_env, &it, 0x8ff) != 0 || !bt_wq_wait(&it))
        bt_pthread_env->failures++;
}

static void bt_wq_count(void *p) { __atomic_add_fetch((int *)p, 1, __ATOMIC_SEQ_CST); }

typedef struct bt_wqbar {
    int arrived;
    int need;
    bool late;
} bt_wqbar;

static void bt_wq_barrier(void *p)
{
    bt_wqbar *b = p;
    __atomic_add_fetch(&b->arrived, 1, __ATOMIC_SEQ_CST);
    int i = 0;
    while (__atomic_load_n(&b->arrived, __ATOMIC_SEQ_CST) < b->need && i++ < 5000)
        bt_nap();
    if (i > 5000)
        b->late = true;
}

/** @brief The stack layout the kext gives a worker: the guard page, 512 KiB of stack, then the pthread. */
#if defined(RL_MAC_X64)
#define BT_PTHREAD_T_OFFSET 0
#else
#define BT_PTHREAD_T_OFFSET (12 * 1024)
#endif

/**
 * @brief The workqueue's contract that only the layer shows: workq_open and workq_kernreturn before registration and
 * thread requests before workq_open are EINVAL; 300 items queued one request each all run exactly once on workers;
 * the signals workers may keep blocked add up, per-thread ones refused; 8 items that wait for each other all run at
 * once on 8 workers; each start has the pthread, the worker's own
 * thread port, the stack's low end (512 KiB and PTHREAD_T_OFFSET below the pthread), no kevents, the upcall flags (the
 * request's QoS, NEWSPI, PRIO_QOS, OVERCOMMIT for an overcommit request; TSD_BASE_SET the first time, REUSE after a
 * park), sp at the pthread and the TSD base at the pthread's TSD; the stack is tagged VM_MEMORY_STACK; a parked worker
 * past its idle time is started once more with the kevent count -1 at legacy QoS or below, ends, and its stack goes.
 */
static inline void bt_workq_contract(bt_env *e)
{
    BT_EQ(e, e->sys(367, 0, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(368, 0x10, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, bt_pthread_register(e, NULL), 0x400011df);
    BT_EQ(e, e->sys(368, 0x20, 0, 1, 0x8ff, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(368, 0x80, 0, 0x8ff, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(367, 0, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(367, 0, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(478, 0x4000, 1u << 1, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(478, 0x4000, 1u << 3, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(478, 0x4000, 1u << 19, 0, 0, 0, 0), 0);
    BT_EQ(e, mac_workq_allowed_sigmask(), (1u << 1) | (1u << 19));
    bt_wq_head = bt_wq_tail = 0;
    bt_wq_nlog = 0;
    enum { N = 300, CONC = 8 };
    static bt_wqitem items[N];
    int count = 0;
    for (int i = 0; i < N; i++) {
        items[i] = (bt_wqitem){ bt_wq_count, &count, 0 };
        BT_EQ(e, bt_wq_push(e, &items[i], i % 7 == 0 ? 0x800008ffu : 0x8ff), 0);
    }
    for (int i = 0; i < N; i++)
        BT_EXPECT(e, bt_wq_wait(&items[i]));
    BT_EQ(e, __atomic_load_n(&count, __ATOMIC_SEQ_CST), N);
    for (int i = 0; i < N; i++)
        BT_EQ(e, items[i].done, 1);
    bt_wqbar bar = { 0, CONC, false };
    static bt_wqitem conc[CONC];
    for (int i = 0; i < CONC; i++) {
        conc[i] = (bt_wqitem){ bt_wq_barrier, &bar, 0 };
        BT_EQ(e, bt_wq_push(e, &conc[i], 0x8ff), 0);
    }
    for (int i = 0; i < CONC; i++)
        BT_EXPECT(e, bt_wq_wait(&conc[i]));
    BT_EXPECT(e, !bar.late);
    BT_EXPECT(e, mac_workq_workers() >= CONC);
    mac_lock_take(&bt_wq_log_lock);
    uint64_t stack = bt_wq_log[0].r[2];
    mac_lock_drop(&bt_wq_log_lock);
    uint64_t at = stack;
    mac_vm_info info;
    memset(&info, 0, sizeof info);
    BT_EQ(e, mac_vm_region(&at, 0, &info), 0);
    BT_EQ(e, info.tag, 30);
    BT_EXPECT(e, !mac_user_span(stack - MAC_PAGE, 8, RL_VM_R));
    mac_workq_set_idle_ns(20000000);
    for (int i = 0; i < 5000 && (mac_workq_workers() || mac_thread_b_live()); i++)
        bt_nap();
    BT_EQ(e, mac_workq_workers(), 0);
    BT_EQ(e, mac_thread_b_live(), 0);
    mac_lock_take(&bt_wq_log_lock);
    int nlog = bt_wq_nlog;
    BT_EXPECT(e, nlog > 0 && nlog < BT_WQ_LOG);
    uint32_t main_port = (uint32_t)e->trap(27, 0);
    uint32_t ports[64];
    int nports = 0;
    bool overcommit = false;
    int ends = 0;
    for (int i = 0; i < nlog && i < BT_WQ_LOG; i++) {
        const uint64_t *r = bt_wq_log[i].r;
        uint32_t flags = (uint32_t)r[4];
        if ((int64_t)r[5] == -1) {
            ends++;
            BT_EXPECT(e, (flags & 0xfffu) <= 4);
            BT_EQ(e, flags & 0x20000u, 0x20000u);
            continue;
        }
        BT_EQ(e, r[0] - r[2], 512 * 1024 + BT_PTHREAD_T_OFFSET);
        BT_EQ(e, r[3], 0);
        BT_EQ(e, r[5], 0);
        BT_EQ(e, r[6], r[0] & ~15ull);
        BT_EQ(e, r[7], r[0] + BT_TSD_OFFSET);
        BT_EQ(e, flags & 0x4fffu, 0x4004u);
        BT_EQ(e, flags & 0x40000u, 0x40000u);
        BT_EXPECT(e, (uint32_t)r[1] != 0 && (uint32_t)r[1] != main_port);
        overcommit |= (flags & 0x10000u) != 0;
        int k = 0;
        while (k < nports && ports[k] != (uint32_t)r[1])
            k++;
        if (k == nports) {
            BT_EQ(e, flags & 0x220000u, 0x200000u);
            if (nports < 64)
                ports[nports++] = (uint32_t)r[1];
        } else {
            BT_EQ(e, flags & 0x220000u, 0x020000u);
        }
    }
    BT_EXPECT(e, overcommit);
    BT_EXPECT(e, nports >= CONC);
    mac_lock_drop(&bt_wq_log_lock);
    BT_EQ(e, ends, nports);
    BT_EXPECT(e, !mac_user_span(stack, 8, RL_VM_R));
}

/** @brief Puts the thread starts into the dispatch table as lifted entries (flat, or code windows on x86_64). */
static int bt_code_register(void)
{
    static const rl_fn_entry fns[] = { { BT_THREADSTART, 4, 0, bt_thread_start }, { BT_WQTHREAD, 4, 0, bt_wq_start } };
    static rl_unit u;
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "bsd-b-threads";
    const rl_unit *list[] = { &u };
    rl_units_reset();
#if defined(RL_MAC_X64)
    static const uint64_t ranges[] = { BT_THREADSTART, BT_THREADSTART + 0x1000 };
    return rl_units_register_windows(ranges, 1, list, 1, NULL);
#else
    return rl_units_register_flat(BT_THREADSTART, BT_THREADSTART + 0x1000, list, 1, NULL);
#endif
}

/** @brief The drivers' wq_read: an EV_DISPATCH read knote on the workqueue's kqueue at utility QoS. */
static int64_t bt_k_wq_read(int64_t fd, void (*fn)(void *, int64_t), void *arg)
{
    bt_env *e = bt_pthread_env;
    if (e->sys(367, 0, 0, 0, 0, 0, 0) != 0 || bt_nsrcs >= 64)
        return -1;
    int h = bt_nsrcs++;
    bt_src *s = &bt_srcs[h];
    memset(s, 0, sizeof *s);
    s->fn = fn;
    s->arg = arg;
    s->fd = fd;
    bt_kev c = bt_ev((uint64_t)fd, BT_EVFILT_READ, BT_EV_ADD | BT_EV_ENABLE | BT_EV_DISPATCH | BT_EV_UDATA_SPECIFIC, 0, 0,
                     (uint64_t)(uintptr_t)s);
    c.qos = 0x4ff;
    uint64_t cl = e->mem(72);
    e->put(cl, &c, 72);
    const uint64_t a[8] = { 0, cl, 1, 0, 0, 0, 0, 0x22 };
    return e->sys8(374, a) == 0 ? h : -1;
}

/** @brief The drivers' src_cancel: deletes the source's knote and waits until its handler no longer runs. */
static void bt_k_cancel(int64_t h)
{
    bt_env *e = bt_pthread_env;
    bt_src *s = &bt_srcs[h];
    __atomic_store_n(&s->cancelled, 1, __ATOMIC_SEQ_CST);
    bt_kev c = bt_ev((uint64_t)s->fd, BT_EVFILT_READ, BT_EV_DELETE | BT_EV_UDATA_SPECIFIC, 0, 0, (uint64_t)(uintptr_t)s);
    if (s->wl) {
        bt_kid(e, s->wl, &c, 1, NULL, 0, BT_WL);
    } else {
        uint64_t cl = e->mem(72);
        e->put(cl, &c, 72);
        const uint64_t a[8] = { 0, cl, 1, 0, 0, 0, 0, 0x20 };
        e->sys8(374, a);
    }
    for (int i = 0; i < 5000 && __atomic_load_n(&s->running, __ATOMIC_SEQ_CST); i++)
        bt_nap();
    if (s->wfd) {
        e->sys(6, (uint64_t)s->fd, 0, 0, 0, 0, 0);
        e->sys(6, (uint64_t)s->wfd, 0, 0, 0, 0, 0);
    }
}

static int64_t bt_k_wl_new(void)
{
    if (bt_pthread_env->sys(367, 0, 0, 0, 0, 0, 0) != 0 || bt_nwls >= BT_WLS)
        return -1;
    int h = bt_nwls++;
    bt_wl *w = &bt_wls[h];
    memset(w, 0, sizeof *w);
    w->id = (uint64_t)(uintptr_t)w;
    return h;
}

static uint64_t bt_k_wl_id(int64_t h) { return bt_wls[h].id; }

static void bt_k_wl_async(int64_t h, void (*fn)(void *), void *arg)
{
    bt_wl *w = &bt_wls[h];
    bt_wl_lock(w);
    int t = w->tail++;
    w->fn[t % BT_WL_ITEMS] = fn;
    w->arg[t % BT_WL_ITEMS] = arg;
    bt_wl_unlock(w);
    if (!__atomic_exchange_n(&w->armed, 1, __ATOMIC_SEQ_CST))
        bt_wl_arm(bt_pthread_env, w);
}

static void bt_k_mark(void *p) { __atomic_store_n((int *)p, 1, __ATOMIC_SEQ_CST); }

static void bt_k_wl_wait(int64_t h)
{
    int done = 0;
    bt_k_wl_async(h, bt_k_mark, &done);
    for (int i = 0; i < 10000 && !__atomic_load_n(&done, __ATOMIC_SEQ_CST); i++)
        bt_nap();
    if (!done)
        __atomic_add_fetch(&bt_kq_bad, 1, __ATOMIC_SEQ_CST);
}

/** @brief The drivers' wl_user: a pipe whose read end has an EV_DISPATCH read knote on the workloop. */
static int64_t bt_k_wl_user(int64_t h, void (*fn)(void *, int64_t), void *arg)
{
    bt_env *e = bt_pthread_env;
    int64_t p[2];
    if (bt_nsrcs >= 64 || e->pair(false, p) != 0)
        return -1;
    int k = bt_nsrcs++;
    bt_src *s = &bt_srcs[k];
    memset(s, 0, sizeof *s);
    s->fn = fn;
    s->arg = arg;
    s->fd = p[0];
    s->wfd = p[1];
    s->wl = bt_wls[h].id;
    s->reads = true;
    bt_kev c = bt_ev((uint64_t)p[0], BT_EVFILT_READ, BT_EV_ADD | BT_EV_ENABLE | BT_EV_DISPATCH | BT_EV_UDATA_SPECIFIC, 0,
                     0, (uint64_t)(uintptr_t)s);
    c.qos = (int32_t)0x800008ffu;
    return bt_kid(e, s->wl, &c, 1, NULL, 0, BT_WL) == 0 ? k : -1;
}

static void bt_k_wl_trigger(int64_t k)
{
    if (bt_write(bt_pthread_env, bt_srcs[k].wfd, "t") != 1)
        __atomic_add_fetch(&bt_kq_bad, 1, __ATOMIC_SEQ_CST);
}

static uint64_t bt_k_wl_current(void) { return bt_cur_kqid; }

/** @brief The drivers' wl_free: deletes the workloop's thread request knote, as libdispatch's dispose does. */
static void bt_k_wl_free(int64_t h)
{
    bt_wl *w = &bt_wls[h];
    bt_kev c = bt_wlev(w->id, BT_EV_DELETE, (int32_t)0x800008ffu, BT_NOTE_WL_THREAD_REQUEST);
    c.udata = (uint64_t)(uintptr_t)w;
    bt_kid(bt_pthread_env, w->id, &c, 1, NULL, 0, BT_WL);
}

static void bt_kq_reset(void)
{
    bt_nwls = bt_nsrcs = 0;
    bt_kq_bad = 0;
}

/**
 * @brief The register contract of kevent and workloop workers that only the layer shows (read on Mac14,3, macOS
 * 26.4.1 with lldb at _pthread_wqthread, sys_b_kworkloop.c): after a pipe read source on the workqueue's kqueue and a
 * workloop deliver, every kevent start has the kevent list 16 kevent_qos_s below the pthread in the fourth register,
 * 0 to 16 events in the sixth, sp at the list (16 bytes lower for a workloop, whose id is in the 8 bytes below the
 * list), and the upcall flags NEWSPI, KEVENT, PRIO_QOS and OVERCOMMIT with the source's QoS (utility, 3) or, for the
 * workloop, WORKLOOP and its default QoS (4); a worker parks and is reused after the last return; no request is left.
 */
static inline void bt_kwl_contract(bt_env *e)
{
    BT_EQ(e, e->sys(367, 0, 0, 0, 0, 0, 0), 0);
    bt_wq_nlog = 0;
    bt_kwq_read(e);
    bt_wl_deliver(e);
    BT_EQ(e, bt_kq_bad, 0);
    mac_lock_take(&bt_wq_log_lock);
    int nlog = bt_wq_nlog, kev = 0, wls = 0;
    BT_EXPECT(e, nlog > 0 && nlog < BT_WQ_LOG);
    for (int i = 0; i < nlog && i < BT_WQ_LOG; i++) {
        const uint64_t *r = bt_wq_log[i].r;
        uint32_t f = (uint32_t)r[4];
        if (!(f & 0x80000u) || (int64_t)r[5] == -1)
            continue;
        bool wl = (f & 0x400000u) != 0;
        kev++;
        wls += wl;
        BT_EQ(e, r[0] - r[2], 512 * 1024 + BT_PTHREAD_T_OFFSET);
        BT_EQ(e, r[3], r[0] - 16 * 72);
        BT_EXPECT(e, (int64_t)r[5] >= 0 && r[5] <= 16);
        BT_EQ(e, r[6], (r[3] - (wl ? 8 : 0)) & ~15ull);
        BT_EQ(e, r[7], r[0] + BT_TSD_OFFSET);
        BT_EQ(e, f & 0x5dffffu, wl ? 0x4d4004u : 0x0d4003u);
    }
    mac_lock_drop(&bt_wq_log_lock);
    BT_EXPECT(e, kev > 0 && wls > 0 && kev > wls);
}
#endif
