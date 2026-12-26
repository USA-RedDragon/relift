/**
 * @file sys_b_workq.c
 * @brief The process's workqueue as xnu-12377's bsd/pthread/pthread_workqueue.c answers libdispatch: workq_open
 * (367), workq_kernreturn (368) and bsdthread_ctl (478).
 *
 * A thread request (WQOPS_QUEUE_REQTHREADS, REQTHREADS2) goes to a parked worker, or makes a new one: a host thread
 * with its own thread port and a stack laid out as libpthread's kext lays it out (a guard page at the bottom, 512 KiB
 * of stack, then the pthread, PTHREAD_T_OFFSET into its page on arm64, tagged VM_MEMORY_STACK). A worker starts at the
 * registered workqueue start with the pthread, its port, the stack's low end, no kevent list, the upcall flags and no
 * kevents in the six argument registers, sp at the pthread (16-byte aligned) and, the first time, the pthread's TSD as
 * its TSD base (WQ_FLAG_THREAD_TSD_BASE_SET). WQOPS_THREAD_RETURN parks it: the call does not return; the worker's
 * guest frames end and it starts again at the workqueue start for the next request (WQ_FLAG_THREAD_REUSE). A worker
 * parked for five seconds (WQ_REDUCE_POOL_WINDOW_USECS) is started once more to end itself: the kevent count -1
 * (WORKQ_EXIT_THREAD_NKEVENT), its QoS lowered to legacy, so libpthread's _pthread_wqthread_exit ends it with
 * bsdthread_terminate; its whole stack allocation goes when its host thread ends, as xnu's workq_destroy_threadstack
 * frees it. Requests are served highest QoS first, overcommit before constrained at one QoS.
 *
 * The answers to calls that do not need a kqueue are the Mac's, read on Mac14,3, macOS 26.4.1 (arm64 and x86_64
 * under Rosetta give the same; tests/bsd_b_cases.h). A kqueue's thread request (sys_b_kworkloop.c) is served like an
 * anonymous one, before anonymous ones of its QoS and the event manager's before all: its worker is bound to it and
 * enters the workqueue start with the kevent list below the pthread in the fourth register, the event count in the
 * sixth and sp below the list (and below a workloop's id). WQOPS_THREAD_KEVENT_RETURN and WORKLOOP_RETURN from a bound
 * worker apply its changes and start it again at once with the next events, or unbind and park it; from an unbound
 * one, events are EINVAL as xnu answers them. SET_SELF with KEVENT_UNBIND unbinds a workqueue kqueue request (EINVAL
 * for a workloop's or the event manager's, EALREADY when unbound).
 */
#include "bsync.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mach_vm.h"

#include <string.h>

enum {
    D_EPERM = 1,
    D_ENOENT = 2,
    D_ESRCH = 3,
    D_EFAULT = 14,
    D_EINVAL = 22,
    D_EALREADY = 37,
    D_ENOTSUP = 45,
    D_EBADMSG = 94,
    D_WQOPS_THREAD_RETURN = 0x004,
    D_WQOPS_QUEUE_NEWSPISUPP = 0x010,
    D_WQOPS_QUEUE_REQTHREADS = 0x020,
    D_WQOPS_QUEUE_REQTHREADS2 = 0x030,
    D_WQOPS_THREAD_KEVENT_RETURN = 0x040,
    D_WQOPS_SET_EVENT_MANAGER_PRIORITY = 0x080,
    D_WQOPS_THREAD_WORKLOOP_RETURN = 0x100,
    D_WQOPS_SHOULD_NARROW = 0x200,
    D_WQOPS_SETUP_DISPATCH = 0x400,
    D_WQ_FLAG_THREAD_PRIO_QOS = 0x00004000,
    D_WQ_FLAG_THREAD_OVERCOMMIT = 0x00010000,
    D_WQ_FLAG_THREAD_REUSE = 0x00020000,
    D_WQ_FLAG_THREAD_NEWSPI = 0x00040000,
    D_WQ_FLAG_THREAD_KEVENT = 0x00080000,
    D_WQ_FLAG_THREAD_TSD_BASE_SET = 0x00200000,
    D_WQ_FLAG_THREAD_WORKLOOP = 0x00400000,
    D_KEVENT_LIST = 16 * 72,
    D_WQ_FLAG_THREAD_COOPERATIVE = 0x01000000,
    D_PP_OVERCOMMIT = (int)0x80000000u,
    D_PP_SCHED_PRI = 0x20000000,
    D_PP_COOPERATIVE = 0x08000000,
    D_PP_OVERRIDE_QOS = 0x00800000,
    D_PP_VALID_OVERRIDE_QOS = 0x003fc000,
    D_PP_EVENT_MANAGER = 0x02000000,
    D_PP_FLAGS_MASK = (int)0xff000000u,
    D_PP_SCHED_PRI_MASK = 0x0000ffff,
    D_CTL_QOS_OVERRIDE_START = 0x40,
    D_CTL_QOS_OVERRIDE_END = 0x80,
    D_CTL_SET_SELF = 0x100,
    D_CTL_QOS_OVERRIDE_RESET = 0x200,
    D_CTL_QOS_OVERRIDE_DISPATCH = 0x400,
    D_CTL_ASYNC_OVERRIDE_ADD = 0x401,
    D_CTL_ASYNC_OVERRIDE_RESET = 0x402,
    D_CTL_QOS_MAX_PARALLELISM = 0x800,
    D_CTL_WORKQ_ALLOW_KILL = 0x1000,
    D_CTL_DISPATCH_APPLY_ATTR = 0x2000,
    D_CTL_WORKQ_ALLOW_SIGMASK = 0x4000,
    D_CTL_SET_QOS = 0x10,
    D_SET_SELF_QOS = 0x01,
    D_SET_SELF_VOUCHER = 0x02,
    D_SET_SELF_FIXEDPRIORITY = 0x04,
    D_SET_SELF_TIMESHARE = 0x08,
    D_SET_SELF_KEVENT_UNBIND = 0x10,
    D_SET_SELF_QOS_OVERRIDE = 0x40,
    D_PARALLELISM_LOGICAL = 0x1,
    D_PARALLELISM_REALTIME = 0x2,
    D_PARALLELISM_CLUSTER = 0x4,
    D_QOS_LEGACY = 4,
    D_QOS_LAST = 7,
    D_VM_MEMORY_STACK = 30,
    D_STACK_SIZE = 512 * 1024,
    D_DISPATCH_CONFIG_SIZE = 24,
    WORKERS = 48,
};

/** @brief The signals a workqueue thread may not keep blocked (xnu's workq_threadmask): ILL, TRAP, EMT, FPE, KILL,
 * BUS, SEGV, SYS, PIPE, STOP and PROF. */
#define D_WORKQ_THREADMASK                                                                                             \
    ((1u << 3) | (1u << 4) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12) |    \
     (1u << 16) | (1u << 26))

#if defined(RL_MAC_X64)
#define D_PTHREAD_T_OFFSET 0
#else
#define D_PTHREAD_T_OFFSET (12 * 1024)
#endif

/** @brief One worker: its stack allocation and pthread, port, record, QoS and kind, and where it stands: running,
 * returning to park (THREAD_RETURN), parked, handed a request, or told to end. */
typedef struct mac_worker {
    mac_kreq *kreq;
    mac_kreq *give;
    bool again;
    int64_t again_n;
    uint32_t again_upcall;
    bool used;
    bool returning;
    bool parked;
    bool handed;
    bool ran;
    bool overcommit;
    bool cooperative;
    bool kill_allowed;
    uint32_t qos;
    uint32_t override;
    uint32_t port;
    uint64_t object;
    uint64_t stackaddr;
    uint64_t size;
    uint64_t self;
} worker;

static mac_lock g_lock = MAC_LOCK_INIT;
static mac_cond g_cond = MAC_COND_INIT;
static bool g_open;
static uint64_t g_serialno_offset;
static uint64_t g_label_offset;
static uint32_t g_mgr_priority;
static uint32_t g_allow_sigmask;
static uint32_t g_pending[D_QOS_LAST][3];
static worker g_w[WORKERS];
static mac_kreq *g_kreqs;
static int64_t g_idle_ns = 5000000000ll;

void mac_workq_reset(void)
{
    mac_lock_take(&g_lock);
    g_open = false;
    g_serialno_offset = g_label_offset = 0;
    g_mgr_priority = 0;
    g_allow_sigmask = 0;
    memset(g_pending, 0, sizeof g_pending);
    memset(g_w, 0, sizeof g_w);
    g_kreqs = NULL;
    g_idle_ns = 5000000000ll;
    mac_lock_drop(&g_lock);
}

void mac_workq_set_idle_ns(int64_t ns)
{
    mac_lock_take(&g_lock);
    g_idle_ns = ns;
    mac_cond_wake(&g_cond);
    mac_lock_drop(&g_lock);
}

uint32_t mac_workq_allowed_sigmask(void)
{
    mac_lock_take(&g_lock);
    uint32_t m = g_allow_sigmask;
    mac_lock_drop(&g_lock);
    return m;
}

uint32_t mac_workq_workers(void)
{
    uint32_t n = 0;
    mac_lock_take(&g_lock);
    for (int i = 0; i < WORKERS; i++)
        n += g_w[i].used;
    mac_lock_drop(&g_lock);
    return n;
}

static uint64_t guard_size(void) { return MAC_PAGE; }

static uint64_t alloc_size(uint32_t pthsize)
{
    uint64_t p = ((uint64_t)pthsize + D_PTHREAD_T_OFFSET + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
    return guard_size() + D_STACK_SIZE + p;
}

/** @brief The kind of a request: 0 constrained, 1 overcommit, 2 cooperative. */
static int kind_of(uint64_t pp, bool cooperative)
{
    if (cooperative)
        return 2;
    return (pp & (uint32_t)D_PP_OVERCOMMIT) ? 1 : 0;
}

/** @brief A request a worker takes: an anonymous one (QoS and kind) or a kqueue's thread request. */
typedef struct job {
    uint32_t qos;
    int kind;
    mac_kreq *k;
} job;

/** @brief Takes the most urgent pending request (the lock held), a kqueue's before an anonymous one of the same QoS
 * and the event manager's first; false when none is pending. */
static bool take_locked(job *j)
{
    mac_kreq **best = NULL;
    for (mac_kreq **pp = &g_kreqs; *pp; pp = &(*pp)->next)
        if (!best || (*pp)->prio > (*best)->prio)
            best = pp;
    int top = 0;
    for (int q = D_QOS_LAST - 1; q >= 1 && !top; q--)
        if (g_pending[q][0] || g_pending[q][1] || g_pending[q][2])
            top = q;
    if (best && (*best)->prio >= top) {
        j->k = *best;
        *best = j->k->next;
        j->k->next = NULL;
        j->qos = j->k->manager ? D_QOS_LAST - 1 : j->k->prio;
        j->kind = j->k->overcommit ? 1 : 0;
        return true;
    }
    if (!top)
        return false;
    for (int k = 1; k <= 3; k++) {
        int kk = k % 3;
        if (g_pending[top][kk]) {
            g_pending[top][kk]--;
            j->qos = (uint32_t)top;
            j->kind = kk;
            j->k = NULL;
            return true;
        }
    }
    return false;
}

/** @brief Puts job j back to be taken again (no worker could be made for it). */
static void untake_locked(const job *j)
{
    if (j->k) {
        j->k->next = g_kreqs;
        g_kreqs = j->k;
    } else {
        g_pending[j->qos][j->kind]++;
    }
}

bool mac_workq_post(mac_kreq *r)
{
    mac_lock_take(&g_lock);
    if (!g_open) {
        mac_lock_drop(&g_lock);
        return false;
    }
    r->next = NULL;
    mac_kreq **pp = &g_kreqs;
    while (*pp)
        pp = &(*pp)->next;
    *pp = r;
    mac_lock_drop(&g_lock);
    return true;
}

static void assign(worker *w, uint32_t qos, int kind)
{
    w->qos = qos;
    w->overcommit = kind == 1;
    w->cooperative = kind == 2;
    w->override = 0;
}

static uint32_t upcall_of(const worker *w)
{
    uint32_t f = D_WQ_FLAG_THREAD_NEWSPI | D_WQ_FLAG_THREAD_PRIO_QOS | w->qos;
    if (w->overcommit)
        f |= D_WQ_FLAG_THREAD_OVERCOMMIT;
    if (w->cooperative)
        f |= D_WQ_FLAG_THREAD_COOPERATIVE;
    return f;
}

/** @brief Sets the worker's registers to enter the workqueue start with upcall flags and kevent count n: a kevent
 * worker's list lies below its pthread and its stack below the list (and below a workloop's id). */
static void set_entry(rl_ctx *c, const worker *w, uint64_t wqthread, uint32_t upcall, int64_t n, uint64_t tsd)
{
    uint64_t bottom = w->stackaddr + guard_size(), list = 0, sp = w->self & ~15ull;
    if (upcall & D_WQ_FLAG_THREAD_KEVENT) {
        list = w->self - D_KEVENT_LIST;
        sp = (list - ((upcall & D_WQ_FLAG_THREAD_WORKLOOP) ? 8 : 0)) & ~15ull;
    }
    const uint64_t a[6] = { w->self, w->port, bottom, list, upcall, (uint64_t)n };
    mac_thread_b_entry(c, wqthread, a, sp, tsd);
}

/** @brief Binds worker w to kqueue request k: the events it gets and the upcall flags for them. */
static uint32_t bind_kreq(worker *w, mac_kreq *k, int64_t *n)
{
    uint32_t kf = 0;
    w->kreq = k;
    *n = mac_kevent_bind(k, w->object ? w->object : UINT64_MAX, w->self, &kf);
    return D_WQ_FLAG_THREAD_NEWSPI | kf;
}

/** @brief A new worker for job j: its stack, port, record and host thread. 1 when made; 0 when it cannot be made
 * (the request then waits for a worker to park); -1 when a kqueue's request was bound and given back to its kqueue,
 * which asks again on its own. */
static int spawn(const job *j)
{
    uint32_t qos = j->qos;
    int kind = j->kind;
    uint64_t wqthread = 0;
    uint32_t tsd_offset = 0, pthsize = 0;
    if (!mac_thread_b_registered(&wqthread, &tsd_offset, &pthsize))
        return 0;
    mac_lock_take(&g_lock);
    worker *w = NULL;
    for (int i = 0; i < WORKERS && !w; i++)
        if (!g_w[i].used) {
            w = &g_w[i];
            memset(w, 0, sizeof *w);
            w->used = true;
        }
    mac_lock_drop(&g_lock);
    if (!w)
        return 0;
    int given = 0;
    uint64_t size = alloc_size(pthsize), at = 0;
    struct rl_thread *rt = NULL;
    if (mac_vm_map(&at, size, MAC_PAGE - 1, 1 | (D_VM_MEMORY_STACK << 24), MAC_VM_NO_OBJECT, 0, false, 3, 7, 1) != 0)
        goto fail;
    mac_vm_protect(at, guard_size(), false, 0);
    w->stackaddr = at;
    w->size = size;
    w->self = at + D_STACK_SIZE + guard_size() + D_PTHREAD_T_OFFSET;
    rt = rl_thread_alloc();
    if (!rt || !mac_thread_adopt(rt, false, &w->port, &w->object))
        goto fail;
    assign(w, qos, kind);
    int64_t n = 0;
    uint32_t upcall = j->k ? bind_kreq(w, j->k, &n) : upcall_of(w);
    uint64_t tsd = 0;
    if (tsd_offset) {
        tsd = w->self + tsd_offset;
        upcall |= D_WQ_FLAG_THREAD_TSD_BASE_SET;
    }
    w->ran = true;
    set_entry(rt->ctx, w, wqthread, upcall, n, tsd);
    if (mac_thread_b_start(rt, w->object, w->port, wqthread, qos, w) != 0) {
        mac_ipc_deallocate(w->port);
        mac_thread_release(w->object);
        goto fail;
    }
    return 1;
fail:
    if (w->kreq) {
        mac_kevent_unbind(w->kreq);
        w->kreq = NULL;
        given = -1;
    }
    if (rt)
        rl_thread_free(rt);
    if (at)
        mac_vm_deallocate(at, size);
    mac_lock_take(&g_lock);
    w->used = false;
    mac_lock_drop(&g_lock);
    return given;
}

static _Thread_local int t_dispatching;

/** @brief Hands pending requests to parked workers, then makes workers for the rest (as many as can be made). Not
 * entered again from a worker's failed start on the same thread. */
static void dispatch_requests(void)
{
    if (t_dispatching)
        return;
    t_dispatching = 1;
    mac_lock_take(&g_lock);
    for (int i = 0; i < WORKERS; i++) {
        worker *w = &g_w[i];
        job j;
        if (w->used && w->parked && !w->handed && take_locked(&j)) {
            assign(w, j.qos, j.kind);
            w->give = j.k;
            w->handed = true;
        }
    }
    mac_cond_wake(&g_cond);
    for (;;) {
        job j;
        if (!take_locked(&j))
            break;
        mac_lock_drop(&g_lock);
        int made = spawn(&j);
        mac_lock_take(&g_lock);
        if (made <= 0) {
            if (made == 0)
                untake_locked(&j);
            break;
        }
    }
    mac_lock_drop(&g_lock);
    t_dispatching = 0;
}

void mac_workq_redrive(void) { dispatch_requests(); }

mac_kreq *mac_workq_self_kreq(void)
{
    mac_bthread *bt = mac_bthread_self();
    worker *w = bt ? bt->worker : NULL;
    return w ? w->kreq : NULL;
}

bool mac_workq_park(rl_ctx *c, mac_bthread *bt, uint64_t *pc)
{
    worker *w = bt ? bt->worker : NULL;
    if (!w)
        return false;
    uint64_t wqthread = 0;
    mac_thread_b_registered(&wqthread, NULL, NULL);
    mac_lock_take(&g_lock);
    if (!w->returning) {
        mac_lock_drop(&g_lock);
        return false;
    }
    w->returning = false;
    int64_t n = 0;
    mac_kreq *give = NULL;
    uint32_t upcall = 0;
    if (w->again) {
        w->again = false;
        n = w->again_n;
        upcall = D_WQ_FLAG_THREAD_NEWSPI | w->again_upcall | D_WQ_FLAG_THREAD_REUSE;
        mac_lock_drop(&g_lock);
        goto enter;
    }
    for (;;) {
        job j;
        if (w->handed) {
            w->handed = false;
            give = w->give;
            w->give = NULL;
            break;
        }
        if (take_locked(&j)) {
            assign(w, j.qos, j.kind);
            give = j.k;
            break;
        }
        w->parked = true;
        int64_t idle = g_idle_ns;
        bool woken = mac_cond_wait(&g_cond, &g_lock, idle);
        w->parked = false;
        if (!woken && !w->handed && idle == g_idle_ns) {
            if (w->qos > D_QOS_LEGACY)
                w->qos = D_QOS_LEGACY;
            w->overcommit = w->cooperative = false;
            n = -1;
            break;
        }
    }
    upcall = upcall_of(w) | D_WQ_FLAG_THREAD_REUSE;
    mac_lock_drop(&g_lock);
    if (give)
        upcall = bind_kreq(w, give, &n) | D_WQ_FLAG_THREAD_REUSE;
enter:;
#if defined(RL_MAC_X64)
    rl_x64_regs x;
    rl_x64_regs_get(c, &x);
    uint64_t tsd = x.gs_base;
#else
    uint64_t tsd = c->tpidrro_el0;
#endif
    set_entry(c, w, wqthread, upcall, n, tsd);
    *pc = wqthread;
    return true;
}

void mac_workq_gone(mac_bthread *bt)
{
    worker *w = bt ? bt->worker : NULL;
    if (!w)
        return;
    mac_lock_take(&g_lock);
    uint64_t at = w->stackaddr, size = w->size;
    memset(w, 0, sizeof *w);
    mac_lock_drop(&g_lock);
    if (at)
        mac_vm_deallocate(at, size);
    dispatch_requests();
}

static worker *self_worker(void)
{
    mac_bthread *bt = mac_bthread_self();
    return bt ? bt->worker : NULL;
}

static int reqthreads(uint64_t count, uint64_t pp, bool cooperative)
{
    uint32_t qos = mac_pp_qos(pp);
    mac_lock_take(&g_lock);
    bool open = g_open;
    if (open && count > 0 && count <= 0xffff && qos)
        g_pending[qos][kind_of(pp, cooperative)] += (uint32_t)count;
    mac_lock_drop(&g_lock);
    if (!open || count == 0 || count > 0xffff || !qos)
        return D_EINVAL;
    dispatch_requests();
    return 0;
}

static int thread_return(rl_ctx *c, uint64_t events, int64_t n, int *pend)
{
    worker *w = self_worker();
    if (!w || !c)
        return D_EINVAL;
    if (events && n && !w->kreq)
        return D_EINVAL;
    if (w->kreq) {
        int64_t more = 0;
        uint32_t kf = 0;
        int err = mac_kevent_return(w->kreq, events, events ? n : 0, w->self, &more, &kf);
        if (err)
            return err;
        if (more) {
            w->again = true;
            w->again_n = more;
            w->again_upcall = kf;
        } else {
            w->kreq = NULL;
        }
    }
    mac_lock_take(&g_lock);
    w->returning = true;
    mac_lock_drop(&g_lock);
    *pend = 1;
    return rl_pend_exit_thread(c), 0;
}

static int mgr_priority(uint64_t pp)
{
    mac_lock_take(&g_lock);
    bool open = g_open;
    mac_lock_drop(&g_lock);
    if (!open)
        return D_EINVAL;
    uint32_t pri = (uint32_t)pp;
    if (pri & D_PP_SCHED_PRI) {
        pri &= D_PP_SCHED_PRI_MASK | D_PP_SCHED_PRI;
    } else {
        if (!mac_pp_policy_ok(pri))
            return D_EINVAL;
        pri &= ~(uint32_t)D_PP_FLAGS_MASK;
    }
    mac_lock_take(&g_lock);
    if (g_mgr_priority < pri)
        g_mgr_priority = pri;
    mac_lock_drop(&g_lock);
    return 0;
}

static int setup_dispatch(uint64_t item, uint64_t size)
{
    uint8_t cfg[D_DISPATCH_CONFIG_SIZE];
    memset(cfg, 0, sizeof cfg);
    uint64_t n = size < sizeof cfg ? size : sizeof cfg;
    if (!mac_copyin(cfg, item, n))
        return D_EFAULT;
    uint32_t version, flags;
    memcpy(&version, cfg, 4);
    memcpy(&flags, cfg + 4, 4);
    if (flags || version < 1)
        return D_ENOTSUP;
    mac_lock_take(&g_lock);
    memcpy(&g_serialno_offset, cfg + 8, 8);
    if (version >= 2)
        memcpy(&g_label_offset, cfg + 16, 8);
    mac_lock_drop(&g_lock);
    return 0;
}

static int kernreturn(rl_ctx *c, const uint64_t a[8], uint64_t r[2], int *pend)
{
    if (!mac_thread_b_registered(NULL, NULL, NULL))
        return D_EINVAL;
    int32_t op = (int32_t)a[0], arg2 = (int32_t)a[2], arg3 = (int32_t)a[3];
    switch (op) {
    case D_WQOPS_QUEUE_NEWSPISUPP:
        mac_lock_take(&g_lock);
        g_serialno_offset = (uint64_t)(int64_t)arg2;
        mac_lock_drop(&g_lock);
        return 0;
    case D_WQOPS_QUEUE_REQTHREADS:
    case D_WQOPS_QUEUE_REQTHREADS2:
        return reqthreads((uint64_t)(int64_t)arg2, (uint32_t)arg3, op == D_WQOPS_QUEUE_REQTHREADS2);
    case D_WQOPS_SET_EVENT_MANAGER_PRIORITY:
        return mgr_priority((uint32_t)arg2);
    case D_WQOPS_THREAD_RETURN:
    case D_WQOPS_THREAD_KEVENT_RETURN:
    case D_WQOPS_THREAD_WORKLOOP_RETURN:
        return thread_return(c, a[1], arg2, pend);
    case D_WQOPS_SHOULD_NARROW: {
        worker *w = self_worker();
        if (!w || w->overcommit || !mac_pp_qos((uint32_t)arg2))
            return D_EINVAL;
        r[0] = 0;
        return 0;
    }
    case D_WQOPS_SETUP_DISPATCH:
        return setup_dispatch(a[1], (uint64_t)(uint32_t)arg2);
    default:
        return D_EINVAL;
    }
}

static bool thread_port(uint32_t port)
{
    uint64_t object = 0;
    return mac_ipc_kobject(port, &object) == MAC_KO_THREAD;
}

static bool has_override_qos(uint64_t pp)
{
    return !(pp & (D_PP_SCHED_PRI | D_PP_EVENT_MANAGER)) && (pp & D_PP_OVERRIDE_QOS) && (pp & D_PP_VALID_OVERRIDE_QOS);
}

static int set_self(uint64_t pp, uint32_t voucher, uint32_t flags)
{
    worker *w = self_worker();
    int unbind = 0, qos_rv = 0, voucher_rv = 0, fixed = 0;
    if (flags & D_SET_SELF_KEVENT_UNBIND) {
        if (!w || (w->kreq && w->kreq->manager))
            unbind = D_EINVAL;
        else if (!w->kreq)
            unbind = D_EALREADY;
        else if (w->kreq->workloop)
            unbind = D_EINVAL;
        else {
            mac_kevent_unbind(w->kreq);
            w->kreq = NULL;
        }
    }
    if (flags & (D_SET_SELF_QOS | D_SET_SELF_QOS_OVERRIDE)) {
        bool coop = pp & D_PP_COOPERATIVE, over = pp & (uint32_t)D_PP_OVERCOMMIT;
        if (!mac_pp_policy_ok(pp))
            qos_rv = D_EINVAL;
        else if ((flags & D_SET_SELF_QOS_OVERRIDE) ? !(has_override_qos(pp) && coop) : has_override_qos(pp))
            qos_rv = D_EINVAL;
        else if (w && ((w->overcommit && coop) || (w->cooperative && !coop) || (!w->overcommit && !w->cooperative && coop)))
            qos_rv = D_EINVAL;
        if (!qos_rv) {
            mac_lock_take(&g_lock);
            if (w) {
                if (!w->overcommit && !w->cooperative && over)
                    w->overcommit = true;
                else if (w->overcommit && !over && !coop)
                    w->overcommit = false;
                w->qos = mac_pp_qos(pp);
            }
            mac_lock_drop(&g_lock);
            mac_bthread_self()->qos = mac_pp_qos(pp);
        }
    }
    if ((flags & D_SET_SELF_VOUCHER) && voucher)
        voucher_rv = D_ENOENT;
    if (!qos_rv && (flags & (D_SET_SELF_FIXEDPRIORITY | D_SET_SELF_TIMESHARE)) && w)
        fixed = D_ENOTSUP;
    if (qos_rv && voucher_rv)
        return D_EBADMSG;
    return unbind ? unbind : qos_rv ? qos_rv : voucher_rv ? voucher_rv : fixed;
}

/** @brief QOS_MAX_PARALLELISM as Mac14,3 answers it: 4 performance and 4 efficiency cores, two clusters; maintenance
 * and background work runs on the efficiency cores only. */
static int max_parallelism(uint64_t qos, uint64_t flags, uint64_t r[2])
{
    if (flags & ~(uint64_t)(D_PARALLELISM_LOGICAL | D_PARALLELISM_REALTIME | D_PARALLELISM_CLUSTER))
        return D_EINVAL;
    if (flags & D_PARALLELISM_REALTIME) {
        if (qos)
            return D_EINVAL;
    } else if (qos == 0 || qos >= D_QOS_LAST) {
        return D_EINVAL;
    }
    if (flags & D_PARALLELISM_CLUSTER)
        r[0] = 2;
    else if (flags & D_PARALLELISM_REALTIME)
        r[0] = 4;
    else
        r[0] = qos <= 2 ? 4 : 8;
    return 0;
}

static int ctl(const uint64_t a[8], uint64_t r[2])
{
    uint64_t cmd = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
    worker *w;
    switch (cmd) {
    case D_CTL_QOS_OVERRIDE_START:
        if (!mac_pp_qos(a2))
            return D_EINVAL;
        return thread_port((uint32_t)a1) ? 0 : D_ESRCH;
    case D_CTL_QOS_OVERRIDE_END:
        if (a3)
            return D_EINVAL;
        return thread_port((uint32_t)a1) ? 0 : D_ESRCH;
    case D_CTL_QOS_OVERRIDE_DISPATCH: {
        uint32_t qos = mac_pp_qos(a2);
        if (!qos)
            return D_EINVAL;
        uint64_t object = 0;
        if (mac_ipc_kobject((uint32_t)a1, &object) != MAC_KO_THREAD)
            return D_ESRCH;
        mac_bthread *t = mac_bthread_find(object);
        w = t ? t->worker : NULL;
        if (!w)
            return D_EPERM;
        mac_lock_take(&g_lock);
        if (w->override < qos)
            w->override = qos;
        mac_lock_drop(&g_lock);
        return 0;
    }
    case D_CTL_QOS_OVERRIDE_RESET:
        w = self_worker();
        if (!w)
            return D_EPERM;
        mac_lock_take(&g_lock);
        w->override = 0;
        mac_lock_drop(&g_lock);
        return 0;
    case D_CTL_SET_SELF:
        return set_self(a1, (uint32_t)a2, (uint32_t)a3);
    case D_CTL_QOS_MAX_PARALLELISM:
        if (a3)
            return D_EINVAL;
        return max_parallelism(a1, a2, r);
    case D_CTL_WORKQ_ALLOW_KILL:
        if (a2 || a3)
            return D_EINVAL;
        w = self_worker();
        if (w) {
            mac_lock_take(&g_lock);
            w->kill_allowed = a1 != 0;
            mac_lock_drop(&g_lock);
        }
        return 0;
    case D_CTL_DISPATCH_APPLY_ATTR:
        return a1 == 1 || a1 == 2 ? 0 : D_EINVAL;
    case D_CTL_WORKQ_ALLOW_SIGMASK:
        if ((uint32_t)a1 & D_WORKQ_THREADMASK)
            return D_EINVAL;
        mac_lock_take(&g_lock);
        g_allow_sigmask |= (uint32_t)a1;
        mac_lock_drop(&g_lock);
        return 0;
    case D_CTL_SET_QOS:
    case D_CTL_ASYNC_OVERRIDE_ADD:
    case D_CTL_ASYNC_OVERRIDE_RESET:
        return D_ENOTSUP;
    default:
        return D_EINVAL;
    }
}

int mac_sys_b_workq(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend)
{
    r[0] = 0;
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 367:
        if (!mac_thread_b_registered(NULL, NULL, NULL))
            return D_EINVAL;
        mac_lock_take(&g_lock);
        g_open = true;
        mac_lock_drop(&g_lock);
        return 0;
    case 368:
        return kernreturn(c, a, r, pend);
    case 478:
        return ctl(a, r);
    default:
        return 78;
    }
    /// coverage:end
}
