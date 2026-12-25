/**
 * @file sys_sig.c
 * @brief Queued signals with a siginfo the caller fills (rt_sigqueueinfo,
 * rt_tgsigqueueinfo, pidfd_send_signal) with the kernel's checks
 * (kernel/signal.c), and the i386 calls on the old 32-bit signal set
 * (signal, sigaction, sgetmask, ssetmask, sigsuspend, sigpending,
 * sigprocmask). A signal for the program's own threads goes through the
 * signal queue with its whole siginfo; one for another process goes to the
 * host (hostsig_*.c).
 */
#include "abi_i386.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostsig.h"
#include "linux_priv.h"
#include "sys_proc.h"

#include <string.h>

enum { SI_TKILL = -6, PIDFD_SIGNAL_THREAD = 1, PIDFD_SIGNAL_THREAD_GROUP = 2, PIDFD_SIGNAL_PROCESS_GROUP = 4 };

int32_t (*lx_pidfd_lookup)(int fd, uint32_t *flags);

static int32_t info_word(const uint8_t *info, unsigned off)
{
    uint32_t v;
    memcpy(&v, info + off, 4);
    return (int32_t)lx_g32(v);
}

static void set_signo(uint8_t *info, int sig)
{
    uint32_t v = lx_g32((uint32_t)sig);
    memcpy(info, &v, 4);
}

/** @brief The si_value of a guest siginfo, pointer sized. */
static uint64_t info_value(const uint8_t *info)
{
    unsigned off = lx_siginfo_union_offset() + 8;
    if (lx_arch_word == 4)
        return (uint32_t)info_word(info, off);
    uint64_t v;
    memcpy(&v, info + off, 8);
    return lx_g64(v);
}

static bool forged(const uint8_t *info, int32_t target)
{
    int32_t code = info_word(info, 8);
    return (code >= 0 || code == SI_TKILL) && target != lx_cur()->tid;
}

/** @brief Sends sig with info to the program's own process (t NULL) or thread t, after the signal number check; 0 only checks. */
static int64_t send_local(lx_thread *t, int sig, uint8_t *info)
{
    if (sig < 0 || sig > L_NSIG)
        return -L_EINVAL;
    if (!sig)
        return 0;
    set_signo(info, sig);
    lx_signal_post_info(t, sig, info);
    return 0;
}

static int64_t send_host(int32_t tgid, int32_t tid, int sig, const uint8_t *info)
{
    if (sig < 0 || sig > L_NSIG) {
        int64_t e = hio_kill(tgid, 0);
        return e == -L_ESRCH ? e : -L_EINVAL;
    }
    unsigned u = lx_siginfo_union_offset();
    return hsig_queue(tgid, tid, sig, info_word(info, 8), info_word(info, u), (uint32_t)info_word(info, u + 4), info_value(info));
}

/** @brief kill_proc_info: a process-directed queued signal to pid (a thread id of the program names its process). */
static int64_t queue_process(int32_t pid, int sig, uint8_t *info)
{
    if (pid <= 0)
        return -L_ESRCH;
    if (pid == lx.pid || lx_signal_find_thread(pid))
        return send_local(NULL, sig, info);
    return send_host(pid, 0, sig, info);
}

/** @brief do_send_specific: a queued signal to thread tid of process tgid (tgid 0: any process). */
static int64_t queue_thread(int32_t tgid, int32_t tid, int sig, uint8_t *info)
{
    if (tgid == lx.pid || tgid <= 0) {
        lx_thread *t = lx_signal_find_thread(tid);
        if (t)
            return send_local(t, sig, info);
        if (tgid == lx.pid)
            return -L_ESRCH;
    }
    return send_host(tgid > 0 ? tgid : tid, tid, sig, info);
}

static int64_t sys_rt_sigqueueinfo(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint8_t info[L_SIGINFO_BYTES];
    if (!lx_get(info, a[2], sizeof info))
        return -L_EFAULT;
    int32_t pid = (int32_t)a[0];
    if (forged(info, pid))
        return -L_EPERM;
    return queue_process(pid, (int)(int32_t)a[1], info);
}

static int64_t sys_rt_tgsigqueueinfo(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint8_t info[L_SIGINFO_BYTES];
    if (!lx_get(info, a[3], sizeof info))
        return -L_EFAULT;
    int32_t tgid = (int32_t)a[0], tid = (int32_t)a[1];
    if (tgid <= 0 || tid <= 0)
        return -L_EINVAL;
    if (forged(info, tid))
        return -L_EPERM;
    return queue_thread(tgid, tid, (int)(int32_t)a[2], info);
}

static int64_t sys_pidfd_send_signal(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)(PIDFD_SIGNAL_THREAD | PIDFD_SIGNAL_THREAD_GROUP | PIDFD_SIGNAL_PROCESS_GROUP))
        return -L_EINVAL;
    if (flags & (flags - 1))
        return -L_EINVAL;
    uint32_t fdflags = 0;
    int32_t pid = lx_pidfd_lookup ? lx_pidfd_lookup((int)(int32_t)a[0], &fdflags) : -L_EBADF;
    if (pid < 0)
        return pid;
    bool thread = flags ? (flags & PIDFD_SIGNAL_THREAD) != 0 : (fdflags & LX_PIDFD_THREAD) != 0;
    bool group = (flags & PIDFD_SIGNAL_PROCESS_GROUP) != 0;
    int sig = (int)(int32_t)a[1];
    uint8_t info[L_SIGINFO_BYTES];
    memset(info, 0, sizeof info);
    if (a[2]) {
        if (!lx_get(info, a[2], sizeof info))
            return -L_EFAULT;
        if (info_word(info, 0) != sig)
            return -L_EINVAL;
        int32_t code = info_word(info, 8);
        if ((pid != lx_cur()->tid || group) && (code >= 0 || code == SI_TKILL))
            return -L_EPERM;
    } else {
        int32_t head[3] = { sig, 0, L_SI_USER };
        lx_fill_siginfo(info, head, (uint32_t)lx.pid, lx_cred_cur()->uid);
    }
    if (group) {
        if (sig < 0 || sig > L_NSIG)
            return -L_EINVAL;
        return hio_kill(-pid, sig);
    }
    if (!a[2] && !thread && pid != lx.pid && !lx_signal_find_thread(pid)) {
        if (sig < 0 || sig > L_NSIG)
            return -L_EINVAL;
        return hio_kill(pid, sig);
    }
    return thread ? queue_thread(0, pid, sig, info) : queue_process(pid, sig, info);
}

lx_px_fn *lx_sig_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_rt_sigqueueinfo: return sys_rt_sigqueueinfo;
    case NR_rt_tgsigqueueinfo: return sys_rt_tgsigqueueinfo;
    case NR_pidfd_send_signal: return sys_pidfd_send_signal;
    default: return NULL;
    }
    /// coverage:end
}

static int64_t old_sigaction(int sig, uint64_t act, uint64_t oact)
{
    lx_sigaction n, o;
    if (act) {
        uint32_t w[4];
        if (!lx_get_u32s(act, w, 4))
            return -L_EFAULT;
        n = (lx_sigaction){ .handler = w[0], .mask = w[1], .flags = w[2], .restorer = w[3] };
    }
    int64_t rc = lx_sigaction_swap(sig, act ? &n : NULL, &o);
    if (rc || !oact)
        return rc;
    uint32_t w[4] = { (uint32_t)o.handler, (uint32_t)o.mask, (uint32_t)o.flags, (uint32_t)o.restorer };
    return lx_put_u32s(oact, w, 4) ? 0 : -L_EFAULT;
}

static int64_t old_sigprocmask(uint32_t how, uint64_t set, uint64_t oset)
{
    uint64_t old = lx_cur()->blocked;
    if (set) {
        uint32_t v;
        if (!lx_get_u32(set, &v))
            return -L_EFAULT;
        uint64_t nb = old;
        switch (how) {
        case L_SIG_BLOCK: nb |= v; break;
        case L_SIG_UNBLOCK: nb &= ~(uint64_t)v; break;
        case L_SIG_SETMASK: nb = (nb & ~0xffffffffull) | v; break;
        default: return -L_EINVAL;
        }
        lx_signal_set_blocked(nb);
    }
    if (oset && !lx_put_u32(oset, (uint32_t)old))
        return -L_EFAULT;
    return 0;
}

int64_t lx_i386_sig(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    switch (nr) {
    case I386_signal: {
        lx_sigaction n = { .handler = (uint32_t)a[1], .flags = L_SA_RESETHAND | L_SA_NODEFER }, o;
        int64_t rc = lx_sigaction_swap((int)(int32_t)a[0], &n, &o);
        return rc ? rc : (int64_t)(uint32_t)o.handler;
    }
    case I386_sigaction: return old_sigaction((int)(int32_t)a[0], (uint32_t)a[1], (uint32_t)a[2]);
    case I386_sgetmask: return (uint32_t)lx_cur()->blocked;
    case I386_ssetmask: {
        uint32_t old = (uint32_t)lx_cur()->blocked;
        lx_signal_set_blocked((uint32_t)a[0]);
        return old;
    }
    case I386_sigsuspend: return lx_sigsuspend_mask(c, mem, (uint32_t)a[2]);
    case I386_sigpending: return lx_put_u32((uint32_t)a[0], (uint32_t)lx_signal_pending_set()) ? 0 : -L_EFAULT;
    case I386_sigprocmask: return old_sigprocmask((uint32_t)a[0], (uint32_t)a[1], (uint32_t)a[2]);
    default: return -L_ENOSYS;
    }
}
