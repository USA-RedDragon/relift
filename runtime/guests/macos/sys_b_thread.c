/**
 * @file sys_b_thread.c
 * @brief The BSD calls that make and end a process's threads as libpthread's kernel half answers them
 * (libpthread-539's kern_support.c, xnu-12377's bsd/pthread): bsdthread_register (366), bsdthread_create (360),
 * bsdthread_terminate (361) and thread_selfid (372).
 *
 * Every guest thread is a host thread with a context of its own (rl_thread_spawn), a thread port of its own in the
 * task's space (mac_thread_adopt, so thread_self_trap, thread_suspend and thread_resume reach it) and a mac_bthread
 * record keyed by that port's object. bsdthread_create starts a thread at the registered thread start with the
 * registers libpthread's kext gives it: on arm64 x0 the pthread, x1 the thread port, x2 the function, x3 its argument,
 * x4 the stack and x5 the flags, pc the thread start, sp the stack and TPIDRRO_EL0 the pthread's TSD; on x86_64 RDI,
 * RSI, RDX, RCX, R8 and R9 the same six, RSP the stack and the GS base the TSD. The flags come back without
 * PTHREAD_START_SUSPENDED and with PTHREAD_START_TSD_BASE_SET (read on Mac14,3, macOS 26.4.1, with lldb at
 * thread_start: x5 0x190004fc for the flags 0x090004fc pthread_create passed, sp and x4 the stack). A create without
 * PTHREAD_START_CUSTOM fails with EINVAL, as xnu-12377 answers it: the kernel no longer allocates thread stacks.
 *
 * bsdthread_terminate frees the stack region it is given (a thread's with mach_vm_deallocate; the main thread's is
 * made reusable and inaccessible), signals the joiner's semaphore, drops the user reference to the thread port, and
 * ends the host thread without returning to guest code. When the last thread ends that way the process exits with
 * status 0; the main thread that ends while others run leaves rl_macos_main waiting for them
 * (mac_thread_main_wait).
 *
 * bsdthread_register answers the Mac's feature word 0x400011df (read from libsystem_pthread's
 * __pthread_supported_features on the same Mac, arm64 and x86_64 under Rosetta), the main thread's QoS 0x8ff
 * (QOS_CLASS_DEFAULT: qos_class_main() answers 0x15), the stack hint libpthread's kext gives on arm64, where Rosetta's
 * x86_64 processes run too (the main thread's stack top, page truncated), and kern.pthread_mutex_default_policy, 0.
 */
#include "bsync.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mach_vm.h"
#include "mhost.h"

#include <stdlib.h>
#include <string.h>

#if defined(RL_MAC_X64)
#include "x64.h"
#endif

enum {
    D_EFAULT = 14,
    D_ENOMEM = 12,
    D_EINVAL = 22,
    D_EAGAIN = 35,
    D_EMFILE = 24,
    D_PTHREAD_START_CUSTOM = 0x01000000,
    D_PTHREAD_START_SETSCHED = 0x02000000,
    D_PTHREAD_START_QOSCLASS = 0x08000000,
    D_PTHREAD_START_TSD_BASE_SET = 0x10000000,
    D_PTHREAD_START_SUSPENDED = 0x20000000,
    D_PTHREAD_START_QOSCLASS_MASK = 0x00ffffff,
    D_MAX_PTHREAD_SIZE = 64 * 1024,
    D_REG_SIZE = 56,
    D_VM_BEHAVIOR_REUSABLE = 8,
    D_FEATURES = 0x400011df,
    D_MAIN_QOS = 0x8ff,
    D_MUTEX_DEFAULT_POLICY = 0,
};

/** @brief What bsdthread_register keeps for the process. */
typedef struct reg {
    bool registered;
    uint64_t threadstart;
    uint64_t wqthread;
    uint32_t pthsize;
    uint32_t tsd_offset;
    uint64_t dispatch_queue_offset;
    uint32_t return_to_kernel_offset;
    uint32_t mach_thread_self_offset;
    uint32_t quantum_offset;
} reg;

/** @brief A thread this file started: its runtime thread, record, port object, first pc, and whether its creator let
 * its host thread go (so it may free its own objects). */
typedef struct gthread {
    struct rl_thread *rt;
    mac_bthread *bt;
    uint64_t object;
    uint64_t pc;
    bool detached;
} gthread;

static mac_lock g_lock = MAC_LOCK_INIT;
static mac_cond g_cond = MAC_COND_INIT;
static reg g_reg;
static uint32_t g_live;
static _Thread_local gthread *t_cur;

void mac_thread_b_reset(void)
{
    mac_lock_take(&g_lock);
    memset(&g_reg, 0, sizeof g_reg);
    g_live = 0;
    mac_lock_drop(&g_lock);
    mac_workq_reset();
    mac_kevent_workq_reset();
}

bool mac_thread_b_registered(uint64_t *wqthread, uint32_t *tsd_offset, uint32_t *pthsize)
{
    mac_lock_take(&g_lock);
    bool r = g_reg.registered;
    if (wqthread)
        *wqthread = g_reg.wqthread;
    if (tsd_offset)
        *tsd_offset = g_reg.tsd_offset;
    if (pthsize)
        *pthsize = g_reg.pthsize;
    mac_lock_drop(&g_lock);
    return r;
}

/** @brief A pthread_priority_t's QoS class (1 maintenance to 6 user interactive), 0 when it names none. */
uint32_t mac_pp_qos(uint64_t pp)
{
    if ((pp & (0x20000000u | 0x02000000u)) || !(pp & 0x3f00u))
        return 0;
    return (uint32_t)__builtin_ctz((unsigned)((pp & 0x3f00u) >> 8)) + 1;
}

/** @brief Whether pp is a QoS policy xnu takes (_pthread_priority_to_policy): a class, relative priority -15..0. */
bool mac_pp_policy_ok(uint64_t pp)
{
    uint32_t qos = mac_pp_qos(pp);
    int relpri = (int)(int8_t)(pp & 0xff) + 1;
    return qos != 0 && relpri <= 0 && relpri >= -15;
}

static int do_register(const uint64_t a[8], uint64_t r[2])
{
    int32_t pthsize = (int32_t)a[2];
    if (pthsize < 0 || pthsize > D_MAX_PTHREAD_SIZE)
        return D_EINVAL;
    uint8_t d[D_REG_SIZE];
    memset(d, 0, sizeof d);
    uint64_t data = a[3], data_size = a[4], dq = a[5];
    uint64_t take = 0;
    if (data) {
        if (data_size < 8)
            return D_EINVAL;
        take = data_size < sizeof d ? data_size : sizeof d;
        if (!mac_copyin(d, data, take))
            return D_EFAULT;
        uint64_t version;
        memcpy(&version, d, 8);
        if (version != data_size)
            return D_EINVAL;
    } else {
        memcpy(d + 8, &dq, 8);
    }
    reg n;
    memset(&n, 0, sizeof n);
    n.registered = true;
    n.threadstart = a[0];
    n.wqthread = a[1];
    n.pthsize = (uint32_t)pthsize;
    uint32_t tsd, rtk, mts, quantum;
    memcpy(&dq, d + 8, 8);
    memcpy(&tsd, d + 24, 4);
    memcpy(&rtk, d + 28, 4);
    memcpy(&mts, d + 32, 4);
    memcpy(&quantum, d + 52, 4);
    uint32_t max = 0;
    if (n.pthsize >= 8 && tsd <= n.pthsize - 8)
        max = n.pthsize - tsd - 8;
    else
        tsd = 0;
    n.tsd_offset = tsd;
    n.dispatch_queue_offset = dq > max ? 0 : dq;
    n.return_to_kernel_offset = rtk > max ? 0 : rtk;
    n.mach_thread_self_offset = mts > max ? 0 : mts;
    n.quantum_offset = quantum > max ? 0 : quantum;
    mac_lock_take(&g_lock);
    if (g_reg.registered) {
        mac_lock_drop(&g_lock);
        return D_EINVAL;
    }
    g_reg = n;
    mac_lock_drop(&g_lock);
    if (data) {
        uint64_t version = D_REG_SIZE, main_qos = D_MAIN_QOS, hint = MAC_STACK_TOP & ~(MAC_PAGE - 1);
        uint32_t policy = D_MUTEX_DEFAULT_POLICY;
        memcpy(d, &version, 8);
        memcpy(d + 16, &main_qos, 8);
        memcpy(d + 36, &hint, 8);
        memcpy(d + 44, &policy, 4);
        if (!mac_copyout(data, d, take))
            return D_EINVAL;
    }
    r[0] = D_FEATURES;
    return 0;
}

/** @brief Sets a new thread's context to start at pc with the six arguments a, stack sp and TSD base tsd. */
void mac_thread_b_entry(rl_ctx *c, uint64_t pc, const uint64_t a[6], uint64_t sp, uint64_t tsd)
{
#if defined(RL_MAC_X64)
    rl_x64_regs x;
    rl_x64_regs_get(c, &x);
    x.r[RL_X64_RDI] = a[0];
    x.r[RL_X64_RSI] = a[1];
    x.r[RL_X64_RDX] = a[2];
    x.r[RL_X64_RCX] = a[3];
    x.r[RL_X64_R8] = a[4];
    x.r[RL_X64_R9] = a[5];
    x.r[RL_X64_RSP] = sp;
    x.rip = pc;
    x.rflags = 0x202;
    x.gs_base = tsd;
    rl_x64_regs_set(c, &x);
#else
    for (int i = 0; i < 6; i++)
        c->x[i] = a[i];
    c->x[30] = 0;
    c->sp = sp;
    c->pc = pc;
    c->tpidrro_el0 = tsd;
#endif
}

/** @brief The first run of a thread of c from pc, for mac_exc_run. */
static int run_entry(rl_ctx *c, uint64_t pc)
{
#if defined(RL_MAC_X64)
    return rl_x64_start_guest(c, mac.vm.base, pc);
#else
    return rl_call_guest(c, mac.vm.base, pc);
#endif
}

/** @brief Runs the thread of c from pc until it leaves with a pending record (or returns, on arm64, to its x30 of 0),
 * its guest memory faults raised as EXC_BAD_ACCESS. */
static int run_from(rl_ctx *c, uint64_t pc) { return mac_exc_run(c, pc, run_entry); }

/** @brief Ends one of this file's threads: what its run left decides whether the process goes too. */
static void thread_end(gthread *g, rl_ctx *c, int rc)
{
    if (rc == RL_PENDING && rl_common(c)->pend.kind == RL_PEND_EXIT_PROCESS)
        rl_process_exit(rl_common(c)->pend.code);
    else if (rc == RL_PENDING && rl_common(c)->pend.kind == RL_PEND_UNWIND)
        rl_process_exit(rl_stop_code(c, "macos", "guest unwind to pc 0x%llx left a thread's start: no host frame holds the pad "
                                                 "and the build has no pad entry there (emit.cold off)",
                                     (unsigned long long)rl_common(c)->pend.pc));
    else if (rc != RL_PENDING || rl_common(c)->pend.kind != RL_PEND_EXIT_THREAD)
        rl_process_exit(rl_stop_code(c, "macos", "a thread's start function at 0x%llx returned; on the Mac it never does",
                                     (unsigned long long)g->pc));
    mac_workq_gone(g->bt);
    mac_bthread_remove(g->bt);
    mac_thread_release(g->object);
    t_cur = NULL;
    mac_lock_take(&g_lock);
    while (!g->detached)
        mac_cond_wait(&g_cond, &g_lock, -1);
    g_live--;
    mac_cond_wake(&g_cond);
    mac_lock_drop(&g_lock);
    struct rl_thread *rt = g->rt;
    free(g);
    rl_thread_bind(NULL);
    rl_thread_free(rt);
}

static void thread_body(struct rl_thread *rt)
{
    gthread *g = rt->guest;
    rl_ctx *c = rt->ctx;
    t_cur = g;
    mac_bthread_bind(g->bt);
    uint64_t pc = g->pc;
    bool moved = false;
    mac_thread_enter(c, pc);
    int rc = mac_thread_point(c, &pc, &moved);
    while (rc == RL_OK) {
        if (!rl_dispatch_find_ctx(c, pc)) {
            rc = rl_guest_fatal(c, "macos", "a new thread's start at 0x%llx has no lifted code (discovery did not find it)",
                                (unsigned long long)pc);
            break;
        }
        rc = run_from(c, pc);
        if (rc == RL_PENDING && rl_common(c)->pend.kind == RL_PEND_EXIT_THREAD && mac_workq_park(c, g->bt, &pc)) {
            rl_common(c)->pend.kind = RL_PEND_NONE;
            rc = RL_OK;
        }
    }
    thread_end(g, c, rc);
}

int mac_thread_b_start(struct rl_thread *rt, uint64_t object, uint32_t port, uint64_t pc, uint32_t qos,
                       struct mac_worker *worker)
{
    gthread *g = calloc(1, sizeof *g);
    mac_bthread *bt = mac_bthread_add(object);
    if (!g || !bt) {
        free(g);
        if (bt)
            mac_bthread_remove(bt);
        return D_EAGAIN;
    }
    bt->port = port;
    bt->qos = qos;
    bt->worker = worker;
    g->rt = rt;
    g->bt = bt;
    g->object = object;
    g->pc = pc;
    rt->guest = g;
    mac_lock_take(&g_lock);
    g_live++;
    mac_lock_drop(&g_lock);
    if (rl_thread_spawn(rt, thread_body) != 0) {
        mac_lock_take(&g_lock);
        g_live--;
        mac_lock_drop(&g_lock);
        mac_bthread_remove(bt);
        free(g);
        rt->guest = NULL;
        return D_EAGAIN;
    }
    rl_thread_detach(rt);
    mac_lock_take(&g_lock);
    g->detached = true;
    mac_cond_wake(&g_cond);
    mac_lock_drop(&g_lock);
    return 0;
}

static int do_create(const uint64_t a[8], uint64_t r[2])
{
    mac_lock_take(&g_lock);
    reg rg = g_reg;
    mac_lock_drop(&g_lock);
    if (!rg.registered)
        return D_EINVAL;
    uint64_t func = a[0], arg = a[1], stack = a[2], pthread = a[3];
    uint32_t flags = (uint32_t)a[4];
    bool suspended = flags & D_PTHREAD_START_SUSPENDED;
    struct rl_thread *rt = rl_thread_alloc();
    if (!rt)
        return D_ENOMEM;
    uint32_t port = 0;
    uint64_t object = 0;
    if (!mac_thread_adopt(rt, suspended, &port, &object)) {
        rl_thread_free(rt);
        return D_EMFILE;
    }
    int err = 0;
    uint64_t tsd = 0;
    if (!(flags & D_PTHREAD_START_CUSTOM)) {
        err = D_EINVAL;
        goto out;
    }
    if (rg.tsd_offset) {
        tsd = pthread + rg.tsd_offset;
        flags |= D_PTHREAD_START_TSD_BASE_SET;
    }
    flags &= ~(uint32_t)D_PTHREAD_START_SUSPENDED;
    const uint64_t regs[6] = { pthread, port, func, arg, stack, flags };
    mac_thread_b_entry(rt->ctx, rg.threadstart, regs, stack, tsd);
    uint32_t qos = 0;
    if (!(flags & D_PTHREAD_START_SETSCHED) && (flags & D_PTHREAD_START_QOSCLASS)) {
        if (!mac_pp_policy_ok(flags & D_PTHREAD_START_QOSCLASS_MASK)) {
            err = D_EINVAL;
            goto out;
        }
        qos = mac_pp_qos(flags & D_PTHREAD_START_QOSCLASS_MASK);
    }
    if (rg.mach_thread_self_offset && rg.tsd_offset) {
        uint64_t v = port;
        if (!mac_copyout(pthread + rg.tsd_offset + rg.mach_thread_self_offset, &v, 8)) {
            err = D_EFAULT;
            goto out;
        }
    }
    err = mac_thread_b_start(rt, object, port, rg.threadstart, qos, NULL);
    if (err)
        goto out;
    r[0] = pthread;
    return 0;
out:
    mac_ipc_deallocate(port);
    mac_thread_release(object);
    rl_thread_free(rt);
    return err;
}

static int do_terminate(rl_ctx *c, const uint64_t a[8], int *pend)
{
    if (!c)
        return D_EINVAL;
    bool main = t_cur == NULL;
    uint64_t at = a[0], size = a[1];
    uint32_t kport = (uint32_t)a[2], sem = (uint32_t)a[3];
    if (at && size) {
        if (main) {
            uint64_t n = (size - 1) & ~(MAC_PAGE - 1);
            if (mac_vm_behavior_set(at, n, D_VM_BEHAVIOR_REUSABLE) == 0)
                mac_vm_protect(at, n, false, 0);
        } else {
            mac_vm_deallocate(at, size);
        }
    }
    if (sem)
        mac_sem_signal(sem, false);
    if (kport)
        mac_ipc_deallocate(kport);
    *pend = 1;
    if (main) {
        mac_lock_take(&g_lock);
        bool last = g_live == 0;
        mac_lock_drop(&g_lock);
        if (last)
            return rl_pend_exit_process(c, 0), 0;
    }
    return rl_pend_exit_thread(c), 0;
}

int mac_thread_main_wait(void)
{
    mac_lock_take(&g_lock);
    while (g_live)
        mac_cond_wait(&g_cond, &g_lock, -1);
    mac_lock_drop(&g_lock);
    return 0;
}

uint32_t mac_thread_b_live(void)
{
    mac_lock_take(&g_lock);
    uint32_t n = g_live;
    mac_lock_drop(&g_lock);
    return n;
}

int mac_sys_b_thread(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend)
{
    r[0] = 0;
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 366:
        return do_register(a, r);
    case 360:
        return do_create(a, r);
    case 361:
        return do_terminate(c, a, pend);
    case 372: {
        mac_bthread *self = mac_bthread_self();
        r[0] = 0x1000 + (uint64_t)mh_pid() + (self ? self->object : 0);
        return 0;
    }
    default:
        return 78;
    }
    /// coverage:end
}