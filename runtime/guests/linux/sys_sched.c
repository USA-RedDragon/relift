/**
 * @file sys_sched.c
 * @brief Scheduling: each thread's nice value, policy, real-time priority,
 * deadline parameters, utilization clamps and CPU mask, with the kernel's
 * checks (kernel/sched/syscalls.c, kernel/sys.c). A thread is named by its
 * thread id; another process's id goes to the host while the guest's ids
 * are still relift's own. A thread's values reach its host thread
 * (hostsched_*.c) only as far as they lower its priority or move it between
 * CPUs: the host thread never gets a real-time policy or a nice value below
 * the one relift started with, whatever credentials the guest holds.
 */
#include "abi_i386.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostcred.h"
#include "hostsched.h"
#include "linux_priv.h"
#include "sys_proc.h"

#include <string.h>

enum { P_OTHER = 0, P_FIFO = 1, P_RR = 2, P_BATCH = 3, P_IDLE = 5, P_DEADLINE = 6, P_EXT = 7 };
enum { RESET_ON_FORK = 0x40000000, F_RESET = 1, F_KEEP_POLICY = 8, F_KEEP_PARAMS = 0x10, F_CLAMP_MIN = 0x20, F_CLAMP_MAX = 0x40 };
enum { F_ALL = 0x7f, F_SUGOV = 0x10000000, ATTR_VER0 = 48, ATTR_SIZE = 56, CAP_SYS_NICE = 23 };
enum { RLIMIT_NICE = 13, RLIMIT_RTPRIO = 14, PRIO_PROCESS = 0, PRIO_PGRP = 1, PRIO_USER = 2 };

static bool fair(int p) { return p == P_OTHER || p == P_BATCH || p == P_EXT; }

static bool rt(int p) { return p == P_FIFO || p == P_RR; }

static bool valid(int p) { return fair(p) || rt(p) || p == P_IDLE || p == P_DEADLINE; }

static unsigned cpus(void)
{
    unsigned n = hio_cpu_count();
    return n < 1 ? 1 : n > HSCHED_WORDS * 64 ? HSCHED_WORDS * 64 : n;
}

void lx_px_init(void)
{
    uint64_t r[2][2];
    hsched_rlimits(r);
    lx.rlim[RLIMIT_NICE][0] = r[0][0];
    lx.rlim[RLIMIT_NICE][1] = r[0][1];
    lx.rlim[RLIMIT_RTPRIO][0] = r[1][0];
    lx.rlim[RLIMIT_RTPRIO][1] = r[1][1];
}

static int g_host_nice0;
static bool g_host_nice0_known;

/** @brief The host side of a thread's scheduling state: the nice value never below the one relift started with, and only the fair policies (a real-time or deadline thread runs as SCHED_OTHER on the host), so no guest credential raises the runtime's own priority. */
static void host_apply(lx_px *px)
{
    if (!px->host_known)
        return;
    if (!g_host_nice0_known) {
        g_host_nice0 = hsched_nice(hsched_self());
        g_host_nice0_known = true;
    }
    hsched_set_policy(px->host, px->policy == P_BATCH || px->policy == P_IDLE ? px->policy : P_OTHER, 0, false);
    hsched_set_nice(px->host, px->nice > g_host_nice0 ? px->nice : g_host_nice0);
}

static void push(lx_px *px)
{
    if (!px->host_known)
        return;
    host_apply(px);
    hsched_set_affinity(px->host, px->affinity);
}

void lx_sched_start(lx_thread *t, lx_px *px)
{
    px->util[1] = 1024;
    if (t != lx_cur()) {
        hsched_affinity(hsched_self(), px->affinity);
        return;
    }
    px->host = hsched_self();
    px->host_known = true;
    px->nice = hsched_nice(px->host);
    hsched_policy(px->host, &px->policy, &px->rt_prio);
    hsched_affinity(px->host, px->affinity);
}

void lx_px_start(lx_thread *t)
{
    lx_px *px = lx_px_of(t);
    lx_mutex_lock(&lx_big);
    px->host = hsched_self();
    px->host_known = true;
    push(px);
    lx_mutex_unlock(&lx_big);
}

static void reset_for_fork(lx_px *px)
{
    if (!px->reset_on_fork)
        return;
    if (rt(px->policy) || px->policy == P_DEADLINE) {
        px->policy = P_OTHER;
        px->rt_prio = 0;
    }
    if (px->nice < 0)
        px->nice = 0;
    px->reset_on_fork = false;
}

void lx_px_fork_child(void)
{
    lx_uts_fork_child();
    lx_prctl_fork_child();
    lx_px *px = lx_px_of(lx_cur());
    px->robust_head = 0;
    px->host = hsched_self();
    px->host_known = true;
    if (px->reset_on_fork) {
        reset_for_fork(px);
        host_apply(px);
    }
}

void lx_sched_clone(lx_px *px)
{
    reset_for_fork(px);
    px->host_known = false;
}

/** @brief can_nice: whether the calling thread may take nice value nice (RLIMIT_NICE or CAP_SYS_NICE). */
static bool can_nice(int nice) { return (uint64_t)(20 - nice) <= lx.rlim[RLIMIT_NICE][0] || lx_cred_capable(CAP_SYS_NICE); }

/** @brief The guest thread pid names (0 the caller), with lx_big held; NULL for another process. */
static lx_thread *thread_of(int32_t pid)
{
    if (pid == 0)
        return lx_cur();
    for (lx_thread *t = lx.threads; t; t = t->next)
        if (t->tid == pid)
            return t;
    return NULL;
}

/** @brief Whether a change to another host process may go to the host: only while the guest's effective ids are still relift's own, since the host checks it with relift's ids. */
static bool foreign_ok(void)
{
    uint32_t u[3], g[3];
    hcred_ids(u, g);
    lx_cred *c = lx_cred_cur();
    return c->euid == u[1] && c->egid == g[1];
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void set_nice(lx_px *px, int nice)
{
    px->nice = nice;
    host_apply(px);
}

static int64_t sys_get_priority_max(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int p = (int)(int32_t)a[0];
    return rt(p) ? 99 : valid(p) || p == P_EXT ? 0 : -L_EINVAL;
}

static int64_t sys_get_priority_min(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int p = (int)(int32_t)a[0];
    return rt(p) ? 1 : valid(p) || p == P_EXT ? 0 : -L_EINVAL;
}

/** @brief Runs fn on the scheduling state of pid's thread (lx_big held), or -ESRCH; a pid of another process that exists reads as a SCHED_OTHER thread of nice 0 (other): -ESRCH when it does not exist. */
static int64_t with_thread(int32_t pid, lx_px *other)
{
    if (pid < 0)
        return -L_EINVAL;
    lx_mutex_lock(&lx_big);
    lx_thread *t = thread_of(pid);
    if (t) {
        *other = *lx_px_of(t);
        lx_mutex_unlock(&lx_big);
        return 0;
    }
    lx_mutex_unlock(&lx_big);
    int64_t rc = hsched_pid_exists(pid);
    if (rc < 0)
        return rc;
    memset(other, 0, sizeof *other);
    other->util[1] = 1024;
    hsched_policy((uint64_t)pid, &other->policy, &other->rt_prio);
    hsched_affinity((uint64_t)pid, other->affinity);
    int64_t pr = hsched_getpriority(PRIO_PROCESS, pid);
    other->nice = pr > 0 ? 20 - (int)pr : 0;
    return 0;
}

static int64_t sys_sched_getscheduler(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_px px;
    int64_t rc = with_thread((int32_t)a[0], &px);
    return rc < 0 ? rc : px.policy | (px.reset_on_fork ? RESET_ON_FORK : 0);
}

static int64_t sys_sched_getparam(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!a[1] || (int32_t)a[0] < 0)
        return -L_EINVAL;
    lx_px px;
    int64_t rc = with_thread((int32_t)a[0], &px);
    if (rc < 0)
        return rc;
    return lx_put_u32(a[1], (uint32_t)(rt(px.policy) ? px.rt_prio : 0)) ? 0 : -L_EFAULT;
}

typedef struct attr {
    int policy;
    uint64_t flags;
    int nice;
    int prio;
    uint64_t dl[3];
    uint32_t util[2];
} attr;

/** @brief __sched_setscheduler for the thread pid names: the checks, then the change (on the host too). policy -1 keeps the policy and the reset flag (sched_setparam). */
static int64_t setscheduler(int32_t pid, attr *at, bool use_nice)
{
    lx_mutex_lock(&lx_big);
    lx_thread *t = thread_of(pid);
    if (!t) {
        lx_mutex_unlock(&lx_big);
        int64_t rc = hsched_pid_exists(pid);
        return rc < 0 ? rc : -L_EPERM;
    }
    lx_px *px = lx_px_of(t);
    int64_t rc = 0;
    int policy = at->policy;
    bool reset;
    if (policy < 0) {
        reset = px->reset_on_fork;
        policy = px->policy;
    } else {
        reset = (at->flags & F_RESET) != 0;
        if (!valid(policy) && policy != P_EXT) {
            rc = -L_EINVAL;
            goto out;
        }
    }
    if (at->flags & ~(uint64_t)(F_ALL | F_SUGOV)) {
        rc = -L_EINVAL;
        goto out;
    }
    if (at->prio < 0 || at->prio > 99) {
        rc = -L_EINVAL;
        goto out;
    }
    if (policy == P_DEADLINE) {
        uint64_t run = at->dl[0], dead = at->dl[1], per = at->dl[2] ? at->dl[2] : at->dl[1];
        if (!dead || run < 1024 || run > dead || dead > per || ((dead | per) >> 63)) {
            rc = -L_EINVAL;
            goto out;
        }
    } else if (rt(policy) != (at->prio != 0)) {
        rc = -L_EINVAL;
        goto out;
    }
    if ((at->flags & (F_CLAMP_MIN | F_CLAMP_MAX)) &&
        (((at->flags & F_CLAMP_MIN) && at->util[0] > 1024) || ((at->flags & F_CLAMP_MAX) && at->util[1] > 1024) ||
         ((at->flags & F_CLAMP_MIN) && (at->flags & F_CLAMP_MAX) && at->util[0] > at->util[1]))) {
        rc = -L_EINVAL;
        goto out;
    }
    int nice = use_nice && fair(policy) ? clampi(at->nice, -20, 19) : px->nice;
    bool priv = false;
    if (fair(policy) && nice < px->nice && !can_nice(nice))
        priv = true;
    if (rt(policy)) {
        uint64_t lim = lx.rlim[RLIMIT_RTPRIO][0];
        if (policy != px->policy && !lim)
            priv = true;
        if (at->prio > px->rt_prio && (uint64_t)at->prio > lim)
            priv = true;
    }
    if (policy == P_DEADLINE)
        priv = true;
    if (px->policy == P_IDLE && policy != P_IDLE && !can_nice(px->nice))
        priv = true;
    if (px->reset_on_fork && !reset)
        priv = true;
    if (priv && !lx_cred_capable(CAP_SYS_NICE)) {
        rc = -L_EPERM;
        goto out;
    }
    px->policy = policy;
    px->rt_prio = rt(policy) ? at->prio : 0;
    px->reset_on_fork = reset;
    if (policy == P_DEADLINE)
        memcpy(px->dl, at->dl, sizeof px->dl);
    if (at->flags & F_CLAMP_MIN)
        px->util[0] = at->util[0];
    if (at->flags & F_CLAMP_MAX)
        px->util[1] = at->util[1];
    px->nice = nice;
    host_apply(px);
out:
    lx_mutex_unlock(&lx_big);
    return rc;
}

static int64_t sys_sched_setscheduler(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!a[2] || (int32_t)a[0] < 0)
        return -L_EINVAL;
    uint32_t prio;
    if (!lx_get_u32(a[2], &prio))
        return -L_EFAULT;
    int32_t pol = (int32_t)a[1];
    attr at = { .policy = pol & ~RESET_ON_FORK, .prio = (int)prio };
    if (pol < 0)
        return -L_EINVAL;
    if (pol & RESET_ON_FORK)
        at.flags = F_RESET;
    return setscheduler((int32_t)a[0], &at, false);
}

static int64_t sys_sched_setparam(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!a[1] || (int32_t)a[0] < 0)
        return -L_EINVAL;
    uint32_t prio;
    if (!lx_get_u32(a[1], &prio))
        return -L_EFAULT;
    attr at = { .policy = -1, .prio = (int)prio };
    return setscheduler((int32_t)a[0], &at, false);
}

/** @brief The fair time slice: the kernel's 0.7 ms base slice scaled by 1 + log2 of the CPU count (at most 8). */
static int64_t fair_slice(void)
{
    unsigned n = cpus() < 8 ? cpus() : 8, l = 0;
    while (n >>= 1)
        l++;
    return 700000ll * (1 + l);
}

static int64_t sys_sched_rr_get_interval(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_px px;
    int64_t rc = with_thread((int32_t)a[0], &px);
    if (rc < 0)
        return rc;
    int64_t ns = 0;
    if (px.policy == P_RR)
        ns = 100000000;
    else if (fair(px.policy) || px.policy == P_IDLE)
        ns = fair_slice() / 1000000 * 1000000;
    return lx_put_timespec(a[1], ns / 1000000000, ns % 1000000000) ? 0 : -L_EFAULT;
}

static int64_t sys_sched_getattr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t usize = (uint32_t)a[2];
    if ((int32_t)a[0] < 0 || !a[1] || usize > L_PAGE || usize < ATTR_VER0 || a[3])
        return -L_EINVAL;
    lx_px px;
    int64_t rc = with_thread((int32_t)a[0], &px);
    if (rc < 0)
        return rc;
    uint32_t size = usize < ATTR_SIZE ? usize : ATTR_SIZE;
    uint64_t runtime = px.policy == P_DEADLINE ? px.dl[0] : fair(px.policy) || px.policy == P_IDLE ? (uint64_t)fair_slice() : 0;
    uint32_t w[14] = { size, (uint32_t)px.policy, px.reset_on_fork ? F_RESET : 0, 0, (uint32_t)(fair(px.policy) || px.policy == P_IDLE ? px.nice : 0),
                       (uint32_t)(rt(px.policy) ? px.rt_prio : 0), (uint32_t)runtime, (uint32_t)(runtime >> 32),
                       (uint32_t)(px.policy == P_DEADLINE ? px.dl[1] : 0), (uint32_t)((px.policy == P_DEADLINE ? px.dl[1] : 0) >> 32),
                       (uint32_t)(px.policy == P_DEADLINE ? px.dl[2] : 0), (uint32_t)((px.policy == P_DEADLINE ? px.dl[2] : 0) >> 32),
                       px.util[0], px.util[1] };
    if (lx_guest_big)
        for (int i = 2; i < 12; i += 2) {
            if (i == 4)
                continue;
            uint32_t t = w[i];
            w[i] = w[i + 1];
            w[i + 1] = t;
        }
    if (!lx_put_u32s(a[1], w, size / 4))
        return -L_EFAULT;
    for (uint32_t off = size; off < usize; off++)
        if (!lx_put(a[1] + off, "", 1))
            return -L_EFAULT;
    return 0;
}

static int64_t sys_sched_setattr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!a[1] || (int32_t)a[0] < 0 || a[2])
        return -L_EINVAL;
    uint32_t size;
    if (!lx_get_u32(a[1], &size))
        return -L_EFAULT;
    if (size > L_PAGE)
        goto too_big;
    if (!size)
        size = ATTR_VER0;
    if (size < ATTR_VER0)
        goto too_big;
    uint32_t w[14] = { 0 };
    if (!lx_get_u32s(a[1], w, (size < ATTR_SIZE ? size : ATTR_SIZE) / 4))
        return -L_EFAULT;
    for (uint32_t off = ATTR_SIZE; off < size; off++) {
        uint8_t b;
        if (!lx_get(&b, a[1] + off, 1))
            return -L_EFAULT;
        if (b)
            goto too_big;
    }
    if (lx_guest_big)
        for (int i = 2; i < 12; i += 2) {
            if (i == 4)
                continue;
            uint32_t t = w[i];
            w[i] = w[i + 1];
            w[i + 1] = t;
        }
    attr at = { .policy = (int)w[1], .flags = w[2] | (uint64_t)w[3] << 32, .nice = (int)w[4], .prio = (int)w[5],
                .dl = { w[6] | (uint64_t)w[7] << 32, w[8] | (uint64_t)w[9] << 32, w[10] | (uint64_t)w[11] << 32 }, .util = { w[12], w[13] } };
    if (at.policy < 0)
        return -L_EINVAL;
    if (at.flags & F_KEEP_POLICY)
        at.policy = -1;
    if (at.flags & F_KEEP_PARAMS) {
        lx_px px;
        int64_t rc = with_thread((int32_t)a[0], &px);
        if (rc < 0)
            return rc;
        at.nice = px.nice;
        at.prio = px.rt_prio;
        memcpy(at.dl, px.dl, sizeof at.dl);
    }
    return setscheduler((int32_t)a[0], &at, true);
too_big:
    return lx_put_u32(a[1], ATTR_SIZE) ? -L_E2BIG : -L_EFAULT;
}

/** @brief Whether the calling process is in the target of a PRIO_PGRP or PRIO_USER call. */
static bool ours(int which, int32_t who)
{
    if (which == PRIO_PGRP)
        return who == 0 || who == (int32_t)hio_getpgid(0);
    return who == 0 || (uint32_t)who == lx_cred_cur()->uid;
}

static int64_t sys_getpriority(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int which = (int)(int32_t)a[0];
    int32_t who = (int32_t)a[1];
    if (which < PRIO_PROCESS || which > PRIO_USER)
        return -L_EINVAL;
    if (who < 0)
        return -L_ESRCH;
    if (which == PRIO_PROCESS) {
        lx_mutex_lock(&lx_big);
        lx_thread *t = thread_of(who);
        int64_t r = t ? 20 - lx_px_of(t)->nice : 0;
        lx_mutex_unlock(&lx_big);
        return t ? r : hsched_getpriority(PRIO_PROCESS, who);
    }
    int64_t best = -L_ESRCH;
    if (ours(which, who)) {
        lx_mutex_lock(&lx_big);
        for (lx_thread *t = lx.threads; t; t = t->next) {
            int64_t r = 20 - lx_px_of(t)->nice;
            best = r > best ? r : best;
        }
        lx_mutex_unlock(&lx_big);
    }
    int64_t h = hsched_getpriority(which, who == 0 && which == PRIO_USER ? (int32_t)lx_cred_cur()->uid : who);
    return h > best ? h : best;
}

static int64_t nice_of(lx_thread *t, int nice)
{
    lx_px *px = lx_px_of(t);
    if (nice < px->nice && !can_nice(nice))
        return -L_EACCES;
    set_nice(px, nice);
    return 0;
}

static int64_t sys_setpriority(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int which = (int)(int32_t)a[0];
    int32_t who = (int32_t)a[1];
    int nice = clampi((int)(int32_t)a[2], -20, 19);
    if (which < PRIO_PROCESS || which > PRIO_USER)
        return -L_EINVAL;
    if (who < 0)
        return -L_ESRCH;
    if (which == PRIO_PROCESS) {
        lx_mutex_lock(&lx_big);
        lx_thread *t = thread_of(who);
        int64_t r = t ? nice_of(t, nice) : 0;
        lx_mutex_unlock(&lx_big);
        if (t)
            return r;
        if (!foreign_ok())
            return hsched_pid_exists(who) < 0 ? -L_ESRCH : -L_EPERM;
        return hsched_setpriority(PRIO_PROCESS, who, nice);
    }
    int64_t rc = -L_ESRCH;
    if (ours(which, who)) {
        rc = 0;
        lx_mutex_lock(&lx_big);
        for (lx_thread *t = lx.threads; t; t = t->next) {
            int64_t r = nice_of(t, nice);
            if (r < 0)
                rc = r;
        }
        lx_mutex_unlock(&lx_big);
        if (which == PRIO_USER && who == 0)
            return rc;
        if (which == PRIO_PGRP)
            return rc;
    }
    if (!foreign_ok())
        return rc == -L_ESRCH ? -L_EPERM : rc;
    int64_t h = hsched_setpriority(which, who == 0 && which == PRIO_USER ? (int32_t)lx_cred_cur()->uid : who, nice);
    return rc == -L_ESRCH ? h : rc;
}

static int64_t sys_nice(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int inc = clampi((int)(int32_t)a[0], -40, 40);
    lx_mutex_lock(&lx_big);
    lx_px *px = lx_px_of(lx_cur());
    int nice = clampi(px->nice + inc, -20, 19);
    int64_t rc = 0;
    if (inc < 0 && !can_nice(nice))
        rc = -L_EPERM;
    else
        set_nice(px, nice);
    lx_mutex_unlock(&lx_big);
    return rc;
}

/** @brief get_user_cpu_mask: the first n bytes of a guest mask of longs (the rest zero). */
static bool get_mask(uint64_t addr, uint64_t m[HSCHED_WORDS], size_t n)
{
    uint8_t b[HSCHED_WORDS * 8] = { 0 };
    if (n > sizeof b)
        n = sizeof b;
    if (!lx_get(b, addr, n))
        return false;
    for (size_t i = 0; i < sizeof b; i += lx_arch_word) {
        uint64_t v = 0;
        if (lx_arch_word == 8) {
            memcpy(&v, b + i, 8);
            v = lx_g64(v);
        } else {
            uint32_t h;
            memcpy(&h, b + i, 4);
            v = lx_g32(h);
        }
        m[i / 8] |= lx_arch_word == 8 ? v : v << (32 * ((i / 4) % 2));
    }
    return true;
}

static int64_t sys_sched_setaffinity(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t m[HSCHED_WORDS] = { 0 };
    unsigned n = cpus();
    uint64_t len = a[1];
    uint64_t have = ((uint64_t)n + 8 * lx_arch_word - 1) / (8 * lx_arch_word) * lx_arch_word;
    if (len > have)
        len = have;
    if (len && !get_mask(a[2], m, (size_t)len))
        return -L_EFAULT;
    bool any = false;
    for (unsigned i = 0; i < HSCHED_WORDS * 64; i++) {
        if (i >= n)
            m[i / 64] &= ~(1ull << (i % 64));
        else if ((m[i / 64] >> (i % 64)) & 1)
            any = true;
    }
    int32_t pid = (int32_t)a[0];
    if (pid < 0)
        return -L_ESRCH;
    lx_mutex_lock(&lx_big);
    lx_thread *t = thread_of(pid);
    int64_t rc = 0;
    if (t && !any) {
        rc = -L_EINVAL;
    } else if (t) {
        lx_px *px = lx_px_of(t);
        if (px->host_known)
            rc = hsched_set_affinity(px->host, m);
        if (rc == 0)
            memcpy(px->affinity, m, sizeof m);
    }
    lx_mutex_unlock(&lx_big);
    if (t)
        return rc;
    rc = hsched_pid_exists(pid);
    if (rc < 0)
        return rc;
    if (!any)
        return -L_EINVAL;
    return foreign_ok() ? hsched_set_affinity((uint64_t)pid, m) : -L_EPERM;
}

static int64_t sys_sched_getaffinity(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t len = a[1];
    unsigned n = cpus();
    if (len * 8 < n || (len & (lx_arch_word - 1)))
        return -L_EINVAL;
    lx_px px;
    int64_t rc = with_thread((int32_t)a[0], &px);
    if (rc < 0)
        return rc == -L_EINVAL ? -L_ESRCH : rc;
    uint64_t size = ((uint64_t)n + 8 * lx_arch_word - 1) / (8 * lx_arch_word) * lx_arch_word;
    if (size > len)
        size = len;
    return lx_put_bitmap(a[2], px.affinity, (size_t)size) ? (int64_t)size : -L_EFAULT;
}

static int64_t sys_getcpu(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t cpu, node;
    hsched_getcpu(&cpu, &node);
    if (a[0] && !lx_put_u32(a[0], cpu))
        return -L_EFAULT;
    if (a[1] && !lx_put_u32(a[1], node))
        return -L_EFAULT;
    return 0;
}

lx_px_fn *lx_sched_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64 internal=NR_nice
    switch (nr) {
    case NR_sched_get_priority_max: return sys_get_priority_max;
    case NR_sched_get_priority_min: return sys_get_priority_min;
    case NR_sched_getscheduler: return sys_sched_getscheduler;
    case NR_sched_setscheduler: return sys_sched_setscheduler;
    case NR_sched_getparam: return sys_sched_getparam;
    case NR_sched_setparam: return sys_sched_setparam;
    case NR_sched_rr_get_interval: return sys_sched_rr_get_interval;
    case NR_sched_getattr: return sys_sched_getattr;
    case NR_sched_setattr: return sys_sched_setattr;
    case NR_getpriority: return sys_getpriority;
    case NR_setpriority: return sys_setpriority;
    case NR_nice: return sys_nice;
    case NR_sched_setaffinity: return sys_sched_setaffinity;
    case NR_sched_getaffinity: return sys_sched_getaffinity;
    case NR_getcpu: return sys_getcpu;
    default: return NULL;
    }
    /// coverage:end
}
