/**
 * @file mig_thread.c
 * @brief The task's threads and the thread_act MIG subsystem (routines 3600 to 3633) sent to a thread port, as
 * xnu-12377's thread_act.c, thread.c and thread_policy.c answer an unprivileged process (thread_act.defs, pack 4),
 * measured on the Mac (oracle thread1.c and thread2.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta).
 *
 * Every guest thread is a host thread with its own context. A thread joins the table the first time it traps (the
 * first one holds the task's first thread port, 0x103); thread_create adds one that has not run. A thread's context
 * is whole while it is inside a trap (from the trap's entry until it leaves mac_signal_check) or parked there, so
 * another thread reads or writes its state only then: thread_get_state of a running thread holds it and ends its
 * preemption budget, so it parks at its next preemption check (every loop back edge with a call, trap or computed
 * jump, every call) or trap, as xnu's thread_stop interrupts it. Suspension is a count honored at the same points,
 * and thread_suspend and task_suspend wait until the threads have stopped (with the task's own count,
 * task_suspend's). A state
 * set on the calling thread takes effect when its trap returns: its registers at once, a new pc by a redirect.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"
#include "mig_req.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#if defined(RL_MAC_X64)
#include "x64.h"
#endif

#if defined(_WIN32)
#include <windows.h>
static SRWLOCK g_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_cond = CONDITION_VARIABLE_INIT;
static void lock(void) { AcquireSRWLockExclusive(&g_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&g_lock); }
static void wake_all(void) { WakeAllConditionVariable(&g_cond); }
static void cond_wait(void) { SleepConditionVariableSRW(&g_cond, &g_lock, INFINITE, 0); }
#else
#include <pthread.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&g_lock); }
static void unlock(void) { pthread_mutex_unlock(&g_lock); }
static void wake_all(void) { pthread_cond_broadcast(&g_cond); }
static void cond_wait(void) { pthread_cond_wait(&g_cond, &g_lock); }
#endif

enum {
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    KERN_RESOURCE_SHORTAGE = 6,
    KERN_NO_ACCESS = 8,
    KERN_INVALID_POLICY = 28,
    KERN_NOT_DEPRESSED = 36,
    KERN_NOT_SUPPORTED = 46,
    KERN_DENIED = 53,
    THREADS = 64,
    INFO_MAX = 32,
    POLICY_MAX = 16,
    STATE_MAX = 1296,
    OPAQUE_INSPECT = 0x200,
    OPAQUE_READ = 0x300,
    OPAQUE_TOKEN = 0x400,
    TH_RUNNING = 1,
    TH_WAITING = 3,
    TH_UNINTERRUPTIBLE = 4,
    DISPATCH_QUEUE_OFFSET = 0xa0,
};

/** @brief One thread of the task: its runtime thread (none while it has never run), the kernel's send right to its
 * port, its counts and where its context stands, its exception actions, special ports and policies. */
typedef struct thr {
    bool used;
    bool bound;
    bool created;
    bool dead;
    struct rl_thread *t;
    struct rl_thread *own;
    mac_right port;
    mac_right inspect;
    mac_right read;
    uint64_t tid;
    uint32_t suspend;
    uint32_t hold;
    atomic_bool in_trap;
    bool parked;
    uint64_t resume;
    bool moved;
    uint64_t new_pc;
    bool exit_req;
    mac_exc exc;
    mac_right voucher;
    uint32_t timeshare;
    uint32_t precedence;
    uint32_t latency;
    uint32_t qos;
    uint8_t debug[130 * 4];
} thr;

static thr g_thr[THREADS];
static atomic_int g_pending;
static atomic_bool g_live;
static atomic_uint g_gen;
static _Thread_local thr *t_self;
static _Thread_local unsigned t_gen;

void mac_thread_pending(int delta) { atomic_fetch_add(&g_pending, delta); }

static thr *cached_self(void) { return t_self && t_gen == atomic_load(&g_gen) ? t_self : NULL; }

static void bind_self(thr *e)
{
    t_self = e;
    t_gen = atomic_load(&g_gen);
}

/** @brief Changes the suspend count of e; a thread that runs counts toward the work its safe points look for. */
static void susp_add(thr *e, int d)
{
    e->suspend = (uint32_t)((int)e->suspend + d);
    if (!e->created)
        mac_thread_pending(d);
}

void mac_mig_thread_forget(void)
{
    lock();
    for (int i = 0; i < THREADS; i++)
        if (g_thr[i].own)
            rl_thread_free(g_thr[i].own);
    memset(g_thr, 0, sizeof g_thr);
    atomic_store(&g_pending, 0);
    atomic_store(&g_live, false);
    atomic_fetch_add(&g_gen, 1);
    unlock();
}

static uint64_t base_tid(void) { return 0x1000u + (uint64_t)mh_pid(); }

static mac_right named_right(uint32_t name)
{
    mac_right r = { 0, 0 };
    if (mac_ipc_copyin(name, MAC_MSGT_COPY_SEND, &r))
        r.port = 0;
    return r;
}

static mac_right kernel_right(mac_ko ko, uint64_t id)
{
    mac_right r = { 0, 0 };
    uint32_t name = mac_ipc_kernel_send(ko, id);
    if (name && mac_ipc_copyin(name, MAC_MSGT_MOVE_SEND, &r))
        r.port = 0;
    return r;
}

/** @brief A new table entry (the lock held) with its thread port: the task's first thread port for entry 0, else a
 * fresh kernel port standing for the entry. NULL when the table is full. */
static thr *add_locked(void)
{
    for (int i = 0; i < THREADS; i++) {
        thr *e = &g_thr[i];
        if (e->used)
            continue;
        memset(e, 0, sizeof *e);
        e->used = true;
        e->timeshare = 1;
        e->tid = base_tid() + (uint64_t)i;
        atomic_store(&g_live, true);
        unlock();
        mac_right p = i == 0 ? named_right(MAC_NAME_THREAD) : kernel_right(MAC_KO_THREAD, (uint64_t)i);
        lock();
        e->port = p;
        return e;
    }
    return NULL;
}

/** @brief The calling thread's entry, added (and bound to the runtime thread) the first time it is asked for. */
static thr *self_locked(void)
{
    struct rl_thread *cur = rl_thread_current();
    for (int i = 0; i < THREADS; i++)
        if (g_thr[i].used && g_thr[i].bound && !g_thr[i].created && g_thr[i].t == cur && !g_thr[i].dead) {
            bind_self(&g_thr[i]);
            return &g_thr[i];
        }
    if (!g_thr[0].used) {
        thr *e = add_locked();
        if (e) {
            e->bound = true;
            e->t = cur;
            e->qos = 4;
            bind_self(e);
        }
        return e;
    }
    thr *e = add_locked();
    if (e) {
        e->bound = true;
        e->t = cur;
        bind_self(e);
    }
    return e;
}

static thr *self_entry(void)
{
    lock();
    thr *e = self_locked();
    unlock();
    return e;
}

static thr *by_kobj(uint64_t kid)
{
    if (kid >= THREADS)
        return NULL;
    if (kid == 0 && !g_thr[0].used)
        return self_locked();
    thr *e = &g_thr[kid];
    return e->used && !e->dead ? e : NULL;
}

uint32_t mac_thread_self_name(void)
{
    thr *e = self_entry();
    if (!e || e == &g_thr[0])
        return mac_ipc_copyout_kernel_send(MAC_NAME_THREAD);
    return mac_ipc_copyout(mac_ipc_right_copy(e->port));
}

uint64_t mac_thread_self_kid(void)
{
    thr *e = cached_self();
    if (!e)
        e = self_entry();
    return e ? (uint64_t)(e - g_thr) : UINT64_MAX;
}

uint32_t mac_thread_ports(mac_right *out, uint32_t max)
{
    lock();
    if (!g_thr[0].used)
        self_locked();
    uint32_t n = 0;
    for (int i = 0; i < THREADS; i++) {
        thr *e = &g_thr[i];
        if (!e->used || e->dead)
            continue;
        if (n < max)
            out[n] = e->port;
        n++;
    }
    unlock();
    for (uint32_t i = 0; i < n && i < max; i++)
        out[i] = mac_ipc_right_copy(out[i]);
    return n;
}

uint32_t mac_thread_count(void) { return mac_thread_ports(NULL, 0); }

mac_right mac_thread_create(void)
{
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return (mac_right){ 0, 0 };
    lock();
    if (!g_thr[0].used)
        self_locked();
    thr *e = add_locked();
    if (e) {
        e->created = true;
        e->own = t;
        susp_add(e, 1);
#if defined(RL_MAC_X64)
        rl_x64_regs r;
        rl_x64_regs_get(t->ctx, &r);
        r.rflags = 0x203;
        rl_x64_regs_set(t->ctx, &r);
#endif
    }
    mac_right p = e ? e->port : (mac_right){ 0, 0 };
    unlock();
    if (!e) {
        rl_thread_free(t);
        return p;
    }
    return mac_ipc_right_copy(p);
}

bool mac_thread_adopt(struct rl_thread *t, bool suspended, uint32_t *name, uint64_t *object)
{
    lock();
    if (!g_thr[0].used)
        self_locked();
    thr *e = add_locked();
    if (e && !e->port.port) {
        memset(e, 0, sizeof *e);
        e = NULL;
    }
    if (!e) {
        unlock();
        return false;
    }
    e->bound = true;
    e->t = t;
    if (suspended)
        susp_add(e, 1);
    *object = (uint64_t)(e - g_thr);
    mac_right p = mac_ipc_right_copy(e->port);
    unlock();
    *name = mac_ipc_copyout(p);
    return true;
}

void mac_thread_release(uint64_t object)
{
    if (object == 0 || object >= THREADS)
        return;
    lock();
    thr *e = &g_thr[object];
    if (!e->used || e->created) {
        unlock();
        return;
    }
    e->dead = true;
    wake_all();
    while (e->hold)
        cond_wait();
    mac_thread_pending(-(int)e->suspend - (e->exit_req ? 1 : 0) - (e->moved ? 1 : 0));
    mac_right p = e->port;
    mac_exc exc = e->exc;
    memset(e, 0, sizeof *e);
    unlock();
    mac_exc_clear(&exc);
    if (p.port)
        mac_ipc_right_kill(p);
}

void mac_thread_wake(void)
{
    lock();
    wake_all();
    unlock();
}

void mac_thread_enter(rl_ctx *c, uint64_t resume)
{
    (void)c;
    thr *e = cached_self();
    if (!e) {
        if (!atomic_load(&g_live))
            return;
        lock();
        e = self_locked();
        unlock();
        if (!e)
            return;
    }
    e->resume = resume;
    atomic_store(&e->in_trap, true);
    if (atomic_load(&g_pending)) {
        lock();
        wake_all();
        unlock();
    }
}

static uint32_t live_threads_locked(void)
{
    uint32_t n = 0;
    for (int i = 0; i < THREADS; i++)
        if (g_thr[i].used && !g_thr[i].dead && !g_thr[i].created)
            n++;
    return n;
}

int mac_thread_point(rl_ctx *c, uint64_t *resume, bool *moved)
{
    *moved = false;
    thr *e = cached_self();
    if (!e)
        return RL_OK;
    bool was_in_trap = atomic_exchange(&e->in_trap, false);
    if (atomic_load(&g_pending) == 0)
        return RL_OK;
    lock();
    if (!was_in_trap)
        e->resume = *resume;
    rl_preempt_clear(c);
    e->parked = true;
    wake_all();
    while (e->suspend || e->hold || mac_task_suspended())
        cond_wait();
    e->parked = false;
    if (e->moved) {
        e->moved = false;
        mac_thread_pending(-1);
        *resume = e->new_pc;
        *moved = true;
    }
    if (!e->exit_req) {
        unlock();
        return RL_OK;
    }
    e->exit_req = false;
    mac_thread_pending(-1);
    bool last = live_threads_locked() <= 1;
    e->dead = true;
    mac_right p = e->port;
    e->port = (mac_right){ 0, 0 };
    bool first = e == &g_thr[0];
    mac_right v = e->voucher;
    e->voucher = (mac_right){ 0, 0 };
    unlock();
    mac_ipc_right_drop(v);
    mac_exc_clear(&e->exc);
    if (first)
        mac_ipc_right_drop(p);
    else
        mac_ipc_right_kill(p);
    return last ? rl_pend_exit_process(c, 0) : rl_pend_exit_thread(c);
}

/**
 * @brief Ends the preemption budget of e's running thread (the lock held), so its lifted code leaves for the safe
 * point at its next preemption check (a loop's back edge, a call, a computed jump) instead of at its next trap.
 */
static void kick_locked(thr *e)
{
    if (e->t && !e->created && !e->dead)
        rl_preempt_request(e->t->ctx);
}

/** @brief Waits (the lock held) until e, kicked, has stopped running guest code: inside a trap, parked or dead. */
static void wait_stopped_locked(thr *e)
{
    kick_locked(e);
    while (!atomic_load(&e->in_trap) && !e->parked && !e->dead)
        cond_wait();
}

/**
 * @brief Waits (the lock held) until the context of e is whole: e is the caller, has never run, or is inside a trap
 * or parked. A running thread is held meanwhile and kicked, so it parks at its next preemption check, trap return or
 * safe point, as xnu's thread_stop interrupts it.
 */
static void stop_locked(thr *e, bool self)
{
    if (self || e->created)
        return;
    e->hold++;
    mac_thread_pending(1);
    wait_stopped_locked(e);
}

void mac_thread_stop_others(void)
{
    lock();
    thr *me = self_locked();
    for (int i = 0; i < THREADS; i++) {
        thr *e = &g_thr[i];
        if (e->used && !e->dead && !e->created && e != me)
            wait_stopped_locked(e);
    }
    unlock();
}

static void unstop_locked(thr *e, bool self)
{
    if (self || e->created)
        return;
    e->hold--;
    mac_thread_pending(-1);
    wake_all();
}

/** @brief One request to a thread: the request, the thread (NULL for a port that is no thread) and whether it is the
 * calling one, and the calling thread's context (NULL from a host-only caller). */
typedef struct treq {
    req q;
    thr *e;
    bool self;
    bool exc;
    rl_ctx *c;
    uint32_t mr;
} treq;

/** @brief The header bits of the replies Rosetta makes itself for an x86_64 process's thread state calls (oracle
 * thread1x.out): the request's own, not the kernel's 0x1200. */
#define ROSETTA_BITS 0x1500u

static rl_ctx *ctx_of(const treq *r)
{
    if (r->self)
        return r->c ? r->c : (r->e->t ? r->e->t->ctx : NULL);
    if (r->e->created)
        return r->e->own->ctx;
    return r->e->t ? r->e->t->ctx : NULL;
}

static void put64(uint32_t *w, uint32_t at, uint64_t v)
{
    w[at] = (uint32_t)v;
    w[at + 1] = (uint32_t)(v >> 32);
}

static uint64_t get64(const uint32_t *w, uint32_t at) { return (uint64_t)w[at] | (uint64_t)w[at + 1] << 32; }

static uint32_t array_reply(req *q, const uint32_t *w, uint32_t n)
{
    head(q, 40 + 4 * n, false);
    put_ndr(q->b + HDR);
    wr32(q, BODY, 0);
    wr32(q, 36, n);
    memcpy(q->b + 40, w, 4 * n);
    return 40 + 4 * n;
}

/** @brief Asks e to resume at pc when it leaves its trap or safe point (the lock held). */
static void set_moved(thr *e, uint64_t pc)
{
    if (!e->moved)
        mac_thread_pending(1);
    e->moved = true;
    e->new_pc = pc;
}

/**
 * @brief task_restartable_ranges_synchronize's work, as restartable.c's synchronize: each other thread that has run is
 * held until its context is whole (inside a trap or parked at a safe point), and when the pc it resumes at is inside a
 * registered range it is asked to resume at the range's recovery point instead; KERN_ALREADY_WAITING (30) while another
 * thread is doing it.
 */
static bool g_rr_busy;

int32_t mac_thread_restart_ranges(void)
{
    lock();
    thr *me = self_locked();
    if (g_rr_busy) {
        unlock();
        return 30;
    }
    g_rr_busy = true;
    for (int i = 0; i < THREADS; i++) {
        thr *e = &g_thr[i];
        if (!e->used || e->dead || e->created || e == me)
            continue;
        stop_locked(e, false);
        uint64_t pc = e->moved ? e->new_pc : e->resume;
        uint64_t to = e->dead ? 0 : mac_rr_lookup(pc);
        if (to)
            set_moved(e, to);
        unstop_locked(e, false);
    }
    g_rr_busy = false;
    unlock();
    return 0;
}

/** @brief Where the thread resumes: the caller's trap return, or the pc it parked at. */
static uint64_t resume_pc(const treq *r, const rl_ctx *c)
{
    if ((!r->self || r->exc) && !r->e->created && (atomic_load(&r->e->in_trap) || r->e->parked))
        return r->e->resume;
#if defined(RL_MAC_X64)
    return c->pc;
#else
    return r->self ? c->pc + 4 : c->pc;
#endif
}

#if defined(RL_MAC_X64)
static const unsigned g_order[16] = { RL_X64_RAX, RL_X64_RBX, RL_X64_RCX, RL_X64_RDX, RL_X64_RDI, RL_X64_RSI,
                                      RL_X64_RBP, RL_X64_RSP, RL_X64_R8,  RL_X64_R9,  RL_X64_R10, RL_X64_R11,
                                      RL_X64_R12, RL_X64_R13, RL_X64_R14, RL_X64_R15 };

static uint32_t thread_state64(const treq *r, const rl_ctx *c, uint32_t *w)
{
    rl_x64_regs x;
    rl_x64_regs_get(c, &x);
    for (unsigned i = 0; i < 16; i++)
        put64(w, 2 * i, x.r[g_order[i]]);
    put64(w, 32, r->e->created ? 0 : resume_pc(r, c));
    put64(w, 34, r->e->created ? 0x203 : x.rflags | 0x202);
    put64(w, 36, 0x2b);
    return 42;
}

static uint32_t float_state64(const rl_ctx *c, uint32_t *w, bool avx)
{
    uint8_t b[844];
    memset(b, 0, sizeof b);
    rl_x64_fx_get(c, b + 8);
    if (avx)
        rl_x64_ymmh_get(c, b + 524 + 64);
    uint32_t n = avx ? 211 : 131;
    memcpy(w, b, 4 * n);
    return n;
}

/**
 * @brief The state flavors an x86_64 process gets from thread_get_state (Rosetta's answers on the Mac): thread state
 * 64 (4, 42 words), float state 64 (5, 131), exception state 64 (6, 4: the system call trap 0xde), the forms with a
 * flavor and count before them (7, 8, 9), debug state 64 (11, 16 words, no breakpoints) and its form (12), AVX state
 * 64 (17, 211) and its form (18). The AVX-512 flavors are KERN_FAILURE, every other KERN_INVALID_ARGUMENT.
 */
static int32_t get_state(const treq *r, int32_t flavor, uint32_t *w, uint32_t *n, uint32_t *need)
{
    const rl_ctx *c = ctx_of(r);
    uint32_t inner = 0;
    switch (flavor) {
    case 4:
        *n = *need = thread_state64(r, c, w);
        return 0;
    case 5:
        *n = *need = float_state64(c, w, false);
        return 0;
    case 6:
        *n = *need = 4;
        w[0] = 0xde;
        return 0;
    case 7:
        inner = thread_state64(r, c, w + 2);
        w[0] = 4;
        break;
    case 8:
        inner = float_state64(c, w + 2, false);
        w[0] = 5;
        break;
    case 9:
        inner = 4;
        w[0] = 6;
        w[2] = 0xde;
        break;
    case 11:
        *n = *need = 16;
        return 0;
    case 12:
        inner = 16;
        w[0] = 11;
        break;
    case 17:
        *n = *need = float_state64(c, w, true);
        return 0;
    case 18:
        inner = float_state64(c, w + 2, true);
        w[0] = 17;
        break;
    case 20:
    case 21:
    case 23:
        return KERN_FAILURE;
    default:
        return KERN_INVALID_ARGUMENT;
    }
    w[1] = inner;
    *n = *need = inner + 2;
    return 0;
}

static int32_t set_state(treq *r, int32_t flavor, const uint32_t *w, uint32_t cnt)
{
    rl_ctx *c = ctx_of(r);
    if (flavor == 4 && cnt == 42) {
        rl_x64_regs x;
        rl_x64_regs_get(c, &x);
        for (unsigned i = 0; i < 16; i++)
            x.r[g_order[i]] = get64(w, 2 * i);
        uint64_t pc = get64(w, 32);
        x.rflags = (x.rflags & ~0xcd5ull) | (get64(w, 34) & 0xcd5ull);
        rl_x64_regs_set(c, &x);
        if (r->self) {
            if (pc != c->pc) {
                set_moved(r->e, pc);
            }
        } else if (r->e->created) {
            c->pc = pc;
        } else {
            set_moved(r->e, pc);
        }
        return 0;
    }
    if ((flavor == 5 && cnt == 131) || (flavor == 17 && cnt == 211)) {
        uint8_t b[844];
        memcpy(b, w, 4 * cnt);
        rl_x64_fx_set(c, b + 8);
        if (flavor == 17)
            rl_x64_ymmh_set(c, b + 524 + 64);
        return 0;
    }
    return KERN_INVALID_ARGUMENT;
}

#else

enum { CPSR_USER = 0x1000, TS_FLAGS_NO_PTRAUTH = 1, ESR_SVC = 0x56000080 };

static uint32_t thread_state64(const treq *r, const rl_ctx *c, uint32_t *w)
{
    for (unsigned i = 0; i < 31; i++)
        put64(w, 2 * i, c->x[i]);
    put64(w, 62, c->sp);
    put64(w, 64, r->e->created ? 0 : resume_pc(r, c));
    w[66] = (uint32_t)(c->nzcv[0] & 1) << 31 | (uint32_t)(c->nzcv[1] & 1) << 30 | (uint32_t)(c->nzcv[2] & 1) << 29 |
            (uint32_t)(c->nzcv[3] & 1) << 28 | CPSR_USER;
    w[67] = TS_FLAGS_NO_PTRAUTH;
    return 68;
}

/**
 * @brief The state flavors an arm64 process gets from thread_get_state: the flavor list (0: the four legacy flavors),
 * the unified thread state (1: flavor 6 and count 68 before it), VFP (2: q0 to q15 and FPSCR), thread state 64 (6,
 * 68 words, no pointer authentication), exception state 64 (7) and its second version (10): the SVC syndrome for a
 * thread in a system call, zeros for one that never ran, debug state 64 (15, 130 words, as last set), NEON state 64
 * (17, 132 words), page-in state (27, 1 word, 0). Every other flavor is KERN_INVALID_ARGUMENT.
 */
static int32_t get_state(const treq *r, int32_t flavor, uint32_t *w, uint32_t *n, uint32_t *need)
{
    const rl_ctx *c = ctx_of(r);
    uint32_t esr = r->e->created ? 0 : ESR_SVC;
    switch (flavor) {
    case 0:
        *n = *need = 4;
        w[0] = 1;
        w[1] = 2;
        w[2] = 3;
        w[3] = 4;
        return 0;
    case 1:
        w[0] = 6;
        w[1] = 68;
        thread_state64(r, c, w + 2);
        *n = *need = 70;
        return 0;
    case 2:
        memcpy(w, c->v, 64 * 4);
        w[64] = (uint32_t)rl_mrs_fpsr(c) | (uint32_t)rl_mrs_fpcr(c);
        *n = *need = 65;
        return 0;
    case 6:
        *n = *need = thread_state64(r, c, w);
        return 0;
    case 7:
        w[2] = esr;
        *n = *need = 4;
        return 0;
    case 10:
        w[2] = esr;
        *n = *need = 4;
        return 0;
    case 15:
        memcpy(w, r->e->debug, sizeof r->e->debug);
        *n = *need = 130;
        return 0;
    case 17:
        memcpy(w, c->v, 32 * 16);
        w[128] = (uint32_t)rl_mrs_fpsr(c);
        w[129] = (uint32_t)rl_mrs_fpcr(c);
        *n = *need = 132;
        return 0;
    case 27:
        *n = *need = 1;
        return 0;
    default:
        return KERN_INVALID_ARGUMENT;
    }
}

static int32_t set_state(treq *r, int32_t flavor, const uint32_t *w, uint32_t cnt)
{
    rl_ctx *c = ctx_of(r);
    switch (flavor) {
    case 6: {
        if (cnt != 68)
            return KERN_INVALID_ARGUMENT;
        for (unsigned i = 0; i < 31; i++)
            c->x[i] = get64(w, 2 * i);
        c->sp = get64(w, 62);
        uint64_t pc = get64(w, 64);
        for (unsigned i = 0; i < 4; i++)
            c->nzcv[i] = (w[66] >> (31 - i)) & 1u;
        if (r->e->created)
            c->pc = pc;
        else if (pc != resume_pc(r, c))
            set_moved(r->e, pc);
        return 0;
    }
    case 7:
        return cnt == 4 ? 0 : KERN_INVALID_ARGUMENT;
    case 15:
        if (cnt != 130)
            return KERN_INVALID_ARGUMENT;
        memcpy(r->e->debug, w, sizeof r->e->debug);
        return 0;
    case 17:
        if (cnt != 132)
            return KERN_INVALID_ARGUMENT;
        memcpy(c->v, w, 32 * 16);
        rl_msr_fpsr(c, w[128]);
        rl_msr_fpcr(c, w[129]);
        return 0;
    default:
        return KERN_INVALID_ARGUMENT;
    }
}
#endif

/**
 * @brief thread_get_state and act_get_state (3603, 3601; flavor at 32, count at 36): the flavor's state with the
 * count it fills, KERN_INVALID_ARGUMENT for a count below it. For an x86_64 process Rosetta answers these calls
 * itself: an error comes back as mach_msg's own return code, with no reply, and a reply has the request's bits.
 */
/// coverage: macos/mig 3601 3603
static uint32_t thread_get_state(treq *r)
{
    uint32_t w[STATE_MAX];
    memset(w, 0, 4 * 300);
    int32_t flavor = (int32_t)rd32(&r->q, BODY);
    uint32_t cnt = rd32(&r->q, 36), n = 0, need = 0;
    lock();
    stop_locked(r->e, r->self);
    int32_t kr = ctx_of(r) ? get_state(r, flavor, w, &n, &need) : KERN_FAILURE;
    unstop_locked(r->e, r->self);
    unlock();
    if (!kr && cnt < need)
        kr = KERN_INVALID_ARGUMENT;
#if defined(RL_MAC_X64)
    if (kr) {
        r->mr = (uint32_t)kr;
        return 0;
    }
    uint32_t size = array_reply(&r->q, w, n);
    wr32(&r->q, 0, ROSETTA_BITS);
    return size;
#else
    if (kr)
        return ret_only(&r->q, kr);
    return array_reply(&r->q, w, n);
#endif
}

/**
 * @brief thread_set_state and act_set_state (3604, 3602; flavor at 32, count at 36, the state after): the state is
 * written into the thread's context once it is whole (KERN_INVALID_ARGUMENT for a count that is not the flavor's);
 * the calling thread's takes effect when its trap returns. The status bits beyond NZCV are dropped, as xnu masks a
 * user CPSR.
 */
/// coverage: macos/mig 3602 3604
static uint32_t thread_set_state(treq *r)
{
    uint32_t cnt = rd32(&r->q, 36);
    if (cnt > STATE_MAX || r->q.len != 40 + 4 * cnt)
        return fail(&r->q, MIG_BAD_ARGUMENTS);
    uint32_t *w = calloc(cnt + 1, 4);
    if (!w)
        return ret_only(&r->q, KERN_RESOURCE_SHORTAGE);
    memcpy(w, r->q.b + 40, 4 * cnt);
    lock();
    stop_locked(r->e, r->self);
    int32_t kr = ctx_of(r) ? set_state(r, (int32_t)rd32(&r->q, BODY), w, cnt) : KERN_FAILURE;
    unstop_locked(r->e, r->self);
    unlock();
    free(w);
    uint32_t size = ret_only(&r->q, kr);
#if defined(RL_MAC_X64)
    wr32(&r->q, 0, ROSETTA_BITS);
#endif
    return size;
}

bool mac_thread_exc_action(int type, mac_right *port, int32_t *behavior, int32_t *flavor)
{
    lock();
    thr *e = self_locked();
    mac_right p = { 0, 0 };
    if (e && e->exc.used && type > 0 && type < EXC_TYPES) {
        p = e->exc.port[type];
        *behavior = e->exc.behavior[type];
        *flavor = e->exc.flavor[type];
    }
    unlock();
    *port = p.port ? mac_ipc_right_copy(p) : p;
    return port->port != 0;
}

mac_right mac_thread_self_port(uint64_t *tid)
{
    lock();
    thr *e = self_locked();
    mac_right p = e ? e->port : (mac_right){ 0, 0 };
    *tid = e ? e->tid : 0;
    unlock();
    return mac_ipc_right_copy(p);
}

int32_t mac_thread_exc_state(rl_ctx *c, bool set, int32_t flavor, uint32_t *w, uint32_t *n)
{
    treq r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.self = true;
    r.exc = true;
    lock();
    r.e = self_locked();
    int32_t kr = KERN_FAILURE;
    uint32_t need = 0;
    if (r.e && set)
        kr = set_state(&r, flavor, w, *n);
    else if (r.e)
        kr = get_state(&r, flavor, w, n, &need);
    unlock();
    return kr;
}

/**
 * @brief thread_suspend (3605): one count more. Another thread is kicked and the call waits until it has stopped
 * running guest code (inside a trap, or parked at its next preemption check or trap return), as xnu's thread_wait;
 * the calling thread parks when this very call returns. Either stays until thread_resume takes the count back to 0.
 */
/// coverage: macos/mig 3605
static uint32_t thread_suspend(treq *r)
{
    lock();
    susp_add(r->e, 1);
    if (!r->self && !r->e->created)
        wait_stopped_locked(r->e);
    unlock();
    return ret_only(&r->q, 0);
}

/**
 * @brief thread_resume (3606): KERN_FAILURE at a count of 0. A thread_create thread brought to 0 would start at its
 * state on the Mac; the layer cannot start a thread yet, so it stays put and the start is named.
 */
/// coverage: macos/mig 3606
static uint32_t thread_resume(treq *r)
{
    lock();
    int32_t kr = 0;
    if (!r->e->suspend)
        kr = KERN_FAILURE;
    else
        susp_add(r->e, -1);
    wake_all();
    bool start = !kr && r->e->created && !r->e->suspend;
    unlock();
    if (start)
        rl_report_unknown(0x5448525354415254ull, "macos", "starting a thread_create thread is not answered (it stays put)");
    return ret_only(&r->q, kr);
}

/**
 * @brief thread_terminate (3600): a thread that never ran ends at once (every right to its port becomes a dead name);
 * the calling thread ends when this call returns (the process with it when it was the last, with status 0 as on the
 * Mac); another running thread, a pthread, is KERN_DENIED.
 */
/// coverage: macos/mig 3600
static uint32_t thread_terminate(treq *r)
{
    lock();
    thr *e = r->e;
    if (r->self) {
        if (!e->exit_req)
            mac_thread_pending(1);
        e->exit_req = true;
        unlock();
        return ret_only(&r->q, 0);
    }
    if (!e->created) {
        unlock();
        return ret_only(&r->q, KERN_DENIED);
    }
    e->dead = true;
    struct rl_thread *own = e->own;
    mac_right p = e->port;
    e->own = NULL;
    e->port = (mac_right){ 0, 0 };
    mac_right v = e->voucher;
    e->voucher = (mac_right){ 0, 0 };
    unlock();
    mac_ipc_right_drop(v);
    rl_thread_free(own);
    mac_exc_clear(&e->exc);
    mac_ipc_right_kill(p);
    return ret_only(&r->q, 0);
}

/// coverage: macos/mig 3607 3608
static uint32_t thread_abort(treq *r) { return ret_only(&r->q, 0); }

/// coverage: macos/mig 3609
static uint32_t depress_abort(treq *r) { return ret_only(&r->q, KERN_NOT_DEPRESSED); }

/**
 * @brief thread_get_special_port (3610; which at 32): the kernel port KERN_DENIED, the inspect (2) and read (3) ports
 * a send right each (kernel ports that answer no routine yet), any other KERN_INVALID_ARGUMENT.
 */
/// coverage: macos/mig 3610
static uint32_t get_special(treq *r)
{
    int32_t which = (int32_t)rd32(&r->q, BODY);
    if (which == 1)
        return ret_only(&r->q, KERN_DENIED);
    if (which != 2 && which != 3)
        return ret_only(&r->q, KERN_INVALID_ARGUMENT);
    mac_right *slot = which == 2 ? &r->e->inspect : &r->e->read;
    if (!slot->port)
        *slot = kernel_right(MAC_KO_OPAQUE, (uint64_t)(which == 2 ? OPAQUE_INSPECT : OPAQUE_READ) + (uint64_t)(r->e - g_thr));
    return port_reply(&r->q, mac_ipc_right_copy(*slot));
}

/** @brief thread_set_special_port (3611): no thread port is an ordinary process's to set: the kernel port
 * KERN_NO_ACCESS, every other KERN_INVALID_ARGUMENT. */
/// coverage: macos/mig 3611
static uint32_t set_special(treq *r)
{
    req *q = &r->q;
    if (!(rd32(q, 0) & (uint32_t)BITS_COMPLEX) || q->ndesc != 1 || q->len != 52)
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT)
        return fail(q, MIG_TYPE_ERROR);
    return fail(q, rd32(q, 48) == 1 ? KERN_NO_ACCESS : KERN_INVALID_ARGUMENT);
}

/**
 * @brief The QoS class libpthread and the workqueue gave e (mac_bthread's, 1 maintenance to 6 user interactive; 0 for
 * none). Called without the table's lock: the BSD table has a lock of its own.
 */
static uint32_t qos_of(const thr *e)
{
    const mac_bthread *b = mac_bthread_find((uint64_t)(e - g_thr));
    return b ? b->qos : 0;
}

/**
 * @brief The scheduler priority the Mac gives a thread of QoS class qos in an ordinary process (oracle vsched1.c to
 * vsched6.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta): 4 for maintenance and background, 20 for
 * utility, 31 for default or none, 37 for user initiated and user interactive (a process that is no foreground app).
 * Vouchers change none of it, adopted or carried in messages, and a message gives its receiver no boost.
 */
static uint32_t qos_pri(uint32_t qos)
{
    static const uint8_t pri[7] = { 31, 4, 4, 20, 31, 37, 37 };
    return qos < 7 ? pri[qos] : 31;
}

/** @brief The thread's CPU times in microseconds: the calling thread's from the host, 0 for any other. */
static void times_of(const treq *r, uint64_t *user, uint64_t *sys)
{
    *user = *sys = 0;
    if (r->self && mh_cpu_times(true, user, sys) != 0)
        *user = *sys = 0;
}

/**
 * @brief thread_info (3612; flavor at 32, count at 36): basic (3, 10 words), identifier (4, 6: the id thread_selfid
 * gives, the TSD base as the handle and the dispatch queue slot after it), extended (5, 28: times in nanoseconds,
 * the priorities of the thread's QoS class, the name) and timeshare scheduling (10, 5) as the Mac answers; the round-robin and FIFO flavors (11,
 * 12) KERN_INVALID_POLICY, 6 KERN_NOT_SUPPORTED, any other KERN_INVALID_ARGUMENT. A thread inside a trap is waiting
 * with its stack swapped, as the Mac shows a thread blocked in the kernel; one that never ran is uninterruptible.
 */
/// coverage: macos/mig 3612
static uint32_t thread_info(treq *r)
{
    int32_t flavor = (int32_t)rd32(&r->q, BODY);
    uint32_t cnt = rd32(&r->q, 36), need = 0, n = 0;
    uint32_t w[INFO_MAX];
    memset(w, 0, sizeof w);
    uint64_t user = 0, sys = 0;
    times_of(r, &user, &sys);
    uint32_t pri = qos_pri(qos_of(r->e));
    lock();
    thr *e = r->e;
    bool stopped = atomic_load(&e->in_trap) || e->parked;
    uint32_t run = e->created ? TH_UNINTERRUPTIBLE : (!r->self && stopped) ? TH_WAITING : TH_RUNNING;
    uint32_t flags = run == TH_RUNNING ? 0 : 1, suspend = e->suspend;
    uint64_t tid = e->tid, handle = 0;
    rl_ctx *c = ctx_of(r);
    if (c && !e->created) {
#if defined(RL_MAC_X64)
        handle = c->gs_base;
#else
        handle = c->tpidrro_el0;
#endif
    }
    unlock();
    switch (flavor) {
    case 3:
        need = n = 10;
        w[0] = (uint32_t)(user / 1000000u);
        w[1] = (uint32_t)(user % 1000000u);
        w[2] = (uint32_t)(sys / 1000000u);
        w[3] = (uint32_t)(sys % 1000000u);
        w[5] = 1;
        w[6] = run;
        w[7] = flags;
        w[8] = suspend;
        break;
    case 4:
        need = n = 6;
        put64(w, 0, tid);
        put64(w, 2, handle);
        put64(w, 4, handle ? handle + DISPATCH_QUEUE_OFFSET : 0);
        break;
    case 5:
        need = n = 28;
        put64(w, 0, user * 1000u);
        put64(w, 2, sys * 1000u);
        w[5] = 1;
        w[6] = run;
        w[7] = flags;
        w[9] = pri;
        w[10] = pri;
        w[11] = 63;
        break;
    case 10:
        need = n = 5;
        w[0] = 63;
        w[1] = pri;
        w[2] = pri;
        w[4] = 0xffffffffu;
        break;
    case 11:
    case 12:
        if (cnt < (flavor == 11 ? 5u : 4u))
            return ret_only(&r->q, KERN_INVALID_ARGUMENT);
        return ret_only(&r->q, KERN_INVALID_POLICY);
    case 6:
        return ret_only(&r->q, KERN_NOT_SUPPORTED);
    default:
        return ret_only(&r->q, KERN_INVALID_ARGUMENT);
    }
    if (cnt < need)
        return ret_only(&r->q, KERN_INVALID_ARGUMENT);
    return array_reply(&r->q, w, n);
}

/// coverage: macos/mig 3613
static uint32_t set_exc(treq *r) { return mac_exc_set(&r->q, &r->e->exc, false); }

/// coverage: macos/mig 3614
static uint32_t get_exc(treq *r) { return mac_exc_get(&r->q, &r->e->exc, false); }

/// coverage: macos/mig 3615
static uint32_t swap_exc(treq *r) { return mac_exc_set(&r->q, &r->e->exc, true); }

/// coverage: macos/mig 3630
static uint32_t get_exc_info(treq *r) { return mac_exc_get(&r->q, &r->e->exc, true); }

/** @brief thread_policy_set (3617; flavor at 32, count at 36, the words after): the timeshare flag (1; a missing
 * word means timeshare, as xnu defaults it), the precedence (3) and the latency QoS tier (8) are kept; affinity is
 * KERN_NOT_SUPPORTED; every other flavor or value KERN_INVALID_ARGUMENT for an ordinary process. */
/// coverage: macos/mig 3617
static uint32_t policy_set(treq *r)
{
    req *q = &r->q;
    uint32_t cnt = rd32(q, 36);
    if (cnt > POLICY_MAX || q->len != 40 + 4 * cnt)
        return fail(q, MIG_BAD_ARGUMENTS);
    int32_t flavor = (int32_t)rd32(q, BODY);
    uint32_t a = cnt ? rd32(q, 40) : 1;
    switch (flavor) {
    case 1:
        r->e->timeshare = a ? 1 : 0;
        return ret_only(q, 0);
    case 3:
        if (!cnt)
            return ret_only(q, KERN_INVALID_ARGUMENT);
        r->e->precedence = a;
        return ret_only(q, 0);
    case 4:
        return ret_only(q, KERN_NOT_SUPPORTED);
    case 8:
        if (!cnt || (a != 0 && ((a >> 16) != 0xff || (a & 0xffff) < 1 || (a & 0xffff) > 6)))
            return ret_only(q, KERN_INVALID_ARGUMENT);
        r->e->latency = a;
        return ret_only(q, 0);
    default:
        return ret_only(q, KERN_INVALID_ARGUMENT);
    }
}

/**
 * @brief thread_policy_get (3618; flavor at 32, count at 36, get_default at 40): extended (1), time constraint (2: the
 * kernel's default of 5 ms in 10 ms, preemptible), precedence (3), the QoS tiers (7, 8), the thread QoS (9: legacy for
 * the first thread) and time constraint with priority (10) and the requested-QoS form (11); affinity
 * KERN_NOT_SUPPORTED, 6 KERN_PROTECTION_FAILURE, every other KERN_INVALID_ARGUMENT. The reply carries the count asked
 * for and get_default after the words, as the Mac's.
 */
/// coverage: macos/mig 3618
static uint32_t policy_get(treq *r)
{
    req *q = &r->q;
    int32_t flavor = (int32_t)rd32(q, BODY);
    uint32_t cnt = rd32(q, 36), def = rd32(q, 40), need = 1;
    if (cnt > POLICY_MAX)
        cnt = POLICY_MAX;
    uint32_t w[POLICY_MAX];
    memset(w, 0, sizeof w);
    uint64_t ms = mac_tick_hz() / 1000u;
    uint32_t qos = qos_of(r->e);
    switch (flavor) {
    case 1:
        w[0] = def ? 1 : r->e->timeshare;
        break;
    case 2:
    case 10:
        need = flavor == 2 ? 4 : 5;
        w[1] = (uint32_t)(5 * ms);
        w[2] = (uint32_t)(10 * ms);
        w[3] = 1;
        if (flavor == 10)
            w[4] = 0x61;
        break;
    case 3:
        w[0] = def ? 0 : r->e->precedence;
        break;
    case 7:
    case 8:
        w[0] = def || flavor == 7 ? 0 : r->e->latency;
        break;
    case 9:
        need = 2;
        w[0] = def ? 0 : qos ? qos : r->e->qos;
        break;
    case 11:
        need = 1;
        w[0] = 4;
        break;
    case 4:
        return ret_only(q, KERN_NOT_SUPPORTED);
    case 6:
        return ret_only(q, 2);
    default:
        return ret_only(q, KERN_INVALID_ARGUMENT);
    }
    if (cnt < need)
        return ret_only(q, KERN_INVALID_ARGUMENT);
    uint32_t size = array_reply(q, w, cnt);
    wr32(q, size, def);
    head(q, size + 4, false);
    return size + 4;
}

/// coverage: macos/mig 3616 3624
static uint32_t invalid(treq *r) { return fail(&r->q, KERN_INVALID_ARGUMENT); }

/** @brief Routines the Mac's kernel no longer has: MIG_BAD_ID. */
static uint32_t gone(treq *r) { return fail(&r->q, MIG_BAD_ID); }

/** @brief thread_get_mach_voucher (3625): another send right to the voucher the thread adopted, none when it has none
 * (oracle voucher1.c). */
/// coverage: macos/mig 3625
static uint32_t get_voucher(treq *r)
{
    lock();
    mac_right v = r->e->voucher;
    unlock();
    return port_reply(&r->q, mac_ipc_right_copy(v));
}

/** @brief thread_set_mach_voucher (3626; a port descriptor): the thread adopts the voucher the right is to, keeping a
 * send right to it, in place of the one it had; a right that is no voucher clears it. */
/// coverage: macos/mig 3626
static uint32_t set_voucher(treq *r)
{
    if (!complex_ok(&r->q, 40))
        return fail(&r->q, MIG_BAD_ARGUMENTS);
    mac_right v = r->q.nr ? r->q.r[0] : (mac_right){ 0, 0 };
    r->q.nr = 0;
    if (mac_ipc_right_kobject(v, NULL) != MAC_KO_VOUCHER) {
        mac_ipc_right_drop(v);
        v = (mac_right){ 0, 0 };
    }
    lock();
    mac_right old = r->e->voucher;
    r->e->voucher = v;
    unlock();
    mac_ipc_right_drop(old);
    return ret_only(&r->q, 0);
}

/// coverage: macos/mig 3627
static uint32_t swap_voucher(treq *r) { return fail(&r->q, KERN_NOT_SUPPORTED); }

/**
 * @brief thread_convert_thread_state (3628; direction at 32, flavor at 36, count at 40, the state, the out count
 * last): without pointer authentication the conversion leaves the state as it was; a flavor the thread state calls do
 * not take is KERN_INVALID_ARGUMENT.
 */
/// coverage: macos/mig 3628
static uint32_t convert_state(treq *r)
{
    req *q = &r->q;
    uint32_t cnt = rd32(q, 40);
    if (cnt > STATE_MAX || q->len != 48 + 4 * cnt)
        return fail(q, MIG_BAD_ARGUMENTS);
    int32_t flavor = (int32_t)rd32(q, 36);
#if defined(RL_MAC_X64)
    bool ok = flavor == 4 && cnt >= 42;
#else
    bool ok = flavor == 6 && cnt >= 68;
#endif
    if (!ok || rd32(q, 44 + 4 * cnt) < cnt)
        return ret_only(q, KERN_INVALID_ARGUMENT);
    uint32_t *w = malloc(4 * (size_t)cnt + 4);
    if (!w)
        return ret_only(q, KERN_RESOURCE_SHORTAGE);
    memcpy(w, q->b + 44, 4 * cnt);
    uint32_t size = array_reply(q, w, cnt);
    free(w);
    return size;
}

/// coverage: macos/mig 3631
static uint32_t adopt_handler(treq *r) { return fail(&r->q, KERN_DENIED); }

/** @brief thread_suspend2 (3632): one count more and a token port that thread_resume2 takes back. */
/// coverage: macos/mig 3632
static uint32_t suspend2(treq *r)
{
    lock();
    susp_add(r->e, 1);
    if (!r->self && !r->e->created)
        wait_stopped_locked(r->e);
    unlock();
    return port_reply(&r->q, kernel_right(MAC_KO_OPAQUE, OPAQUE_TOKEN + (uint64_t)(r->e - g_thr)));
}

/** @brief thread_resume2 (3633) on a thread port: only a suspend2 token is resumed. */
/// coverage: macos/mig 3633
static uint32_t resume2(treq *r) { return ret_only(&r->q, KERN_INVALID_ARGUMENT); }

typedef uint32_t handler(treq *r);

typedef struct route {
    handler *fn;
    uint16_t size;
} route;

static const route g_routes[34] = {
    [0] = { thread_terminate, 24 }, [1] = { thread_get_state, 40 }, [2] = { thread_set_state, 0 },
    [3] = { thread_get_state, 40 }, [4] = { thread_set_state, 0 },  [5] = { thread_suspend, 24 },
    [6] = { thread_resume, 24 },    [7] = { thread_abort, 24 },     [8] = { thread_abort, 24 },
    [9] = { depress_abort, 24 },    [10] = { get_special, 36 },     [11] = { set_special, 0 },
    [12] = { thread_info, 40 },     [13] = { set_exc, 0 },          [14] = { get_exc, 36 },
    [15] = { swap_exc, 0 },         [16] = { invalid, 0 },          [17] = { policy_set, 0 },
    [18] = { policy_get, 44 },      [19] = { gone, 0 },             [20] = { gone, 0 },
    [21] = { gone, 0 },             [22] = { gone, 0 },             [23] = { gone, 0 },
    [24] = { invalid, 0 },          [25] = { get_voucher, 36 },     [26] = { set_voucher, 0 },
    [27] = { swap_voucher, 0 },     [28] = { convert_state, 0 },    [29] = { gone, 0 },
    [30] = { get_exc_info, 36 },    [31] = { adopt_handler, 0 },    [32] = { suspend2, 24 },
    [33] = { resume2, 24 },
};

/** @brief thread_resume2 sent to a suspend2 token: the count it took comes back (KERN_SUCCESS once). */
static uint32_t token_resume(req *q, uint64_t kid)
{
    uint64_t i = kid - OPAQUE_TOKEN;
    lock();
    int32_t kr = KERN_INVALID_ARGUMENT;
    if (i < THREADS && g_thr[i].used && g_thr[i].suspend) {
        susp_add(&g_thr[i], -1);
        wake_all();
        kr = 0;
    }
    unlock();
    return ret_only(q, kr);
}

uint32_t mac_mig_thread(rl_ctx *c, uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko,
                        uint64_t kid, uint32_t *mr)
{
    treq r;
    memset(&r, 0, sizeof r);
    *mr = req_begin(&r.q, buf, len, local, id, rcv);
    if (*mr)
        return 0;
    if (ko == MAC_KO_OPAQUE && id == 3633 && kid >= OPAQUE_TOKEN && kid < OPAQUE_TOKEN + THREADS)
        return token_resume(&r.q, kid);
    lock();
    r.e = ko == MAC_KO_THREAD ? by_kobj(kid) : NULL;
    thr *self = r.e ? self_locked() : NULL;
    unlock();
    if (!r.e)
        return fail(&r.q, KERN_INVALID_ARGUMENT);
    r.self = r.e == self;
    r.c = c;
    const route *rt = &g_routes[id - 3600];
    if (rt->size && !simple_ok(&r.q, rt->size))
        return fail(&r.q, MIG_BAD_ARGUMENTS);
    uint32_t size = rt->fn(&r);
    *mr = r.mr;
    return size;
}
