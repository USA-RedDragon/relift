/**
 * @file bsd_b_threads.h
 * @brief The threads bsd_b_cases.h's scenarios start when they run through relift's layer: each a runtime thread
 * (rl_thread_spawn) with its own Mach thread port in the task's space and its own mac_bthread record, as a guest
 * thread has. BT_THREAD_ENTER, when the driver defines it, runs first on the new thread with its rl_thread.
 */
#ifndef RL_MAC_BSD_B_THREADS_H
#define RL_MAC_BSD_B_THREADS_H

#include "bsd_b_cases.h"
#include "mac_priv.h"
#include "mach_ipc.h"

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
static void bt_thread_contract(bt_env *e)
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

/** @brief Puts the thread starts into the dispatch table as lifted entries (flat, or code windows on x86_64). */
static int bt_code_register(void)
{
    static const rl_fn_entry fns[] = { { BT_THREADSTART, 4, 0, bt_thread_start } };
    static rl_unit u;
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 1;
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

#endif
