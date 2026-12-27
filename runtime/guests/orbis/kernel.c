/**
 * @file kernel.c
 * @brief The libkernel functions that are not about files or threads: the
 * memory calls (mmap, munmap, madvise), time (sceKernelUsleep, nanosleep,
 * sched_yield), sysconf, signals (sigprocmask, sigaction, raise) and the
 * process's end (_exit). The POSIX wrappers return -1 with errno from
 * __error, as the console's libkernel does.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdio.h>
#include <stdlib.h>

enum { NSIG_GUEST = 128, SIG_DFL_VALUE = 0, SIG_IGN_VALUE = 1 };

enum { FB_SA_RESTART = 2, FB_SA_RESETHAND = 4, FB_SA_NODEFER = 0x10, FB_SA_SIGINFO = 0x40 };

enum { SIGKILL_NUM = 9, SIGSTOP_NUM = 17, SIGURG_NUM = 16, SIGCONT_NUM = 19, SIGCHLD_NUM = 20, SIGWINCH_NUM = 28, SIGINFO_NUM = 29 };

typedef struct sig_entry {
    uint64_t handler;
    uint32_t flags;
    uint32_t mask[4];
} sig_entry;

static sig_entry g_sig[NSIG_GUEST + 1];
static pthread_mutex_t g_sig_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_exit_status;
static bool g_exited;

uint64_t h_mmap(rl_orbis_call *k)
{
    uint64_t out = 0;
    int e = rl_orbis_mmap(k->a[0], k->a[1], (int)k->a[2], (int)k->a[3], (int)k->a[4], (int64_t)k->a[5], &out);
    return e ? rl_orbis_fail(e) : out;
}

uint64_t h_munmap(rl_orbis_call *k)
{
    int e = rl_orbis_munmap(k->a[0], k->a[1]);
    if (e == RL_ORBIS_FIXED_RANGE)
        e = RL_ORBIS_EINVAL;
    if (e == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop("orbis-memory", "munmap: unsupported partial direct view unmap");
    if (e == RL_ORBIS_EIO)
        rl_orbis_stop("orbis-memory", "munmap: could not discard the direct view");
    return e ? rl_orbis_fail(e) : 0;
}

uint64_t h_madvise(rl_orbis_call *k)
{
    int e = rl_orbis_madvise(k->a[0], k->a[1], (int)k->a[2]);
    return e ? rl_orbis_fail(e) : 0;
}

uint64_t h_sceKernelUsleep(rl_orbis_call *k)
{
    rl_sleep_ns((uint64_t)(uint32_t)k->a[0] * 1000ull);
    return 0;
}

uint64_t h_nanosleep(rl_orbis_call *k)
{
    int64_t ts[2];
    if (!rl_orbis_read(k->a[0], ts, sizeof ts))
        return rl_orbis_fail(RL_ORBIS_EFAULT);
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    rl_sleep_ns((uint64_t)ts[0] * 1000000000ull + (uint64_t)ts[1]);
    if (k->a[1]) {
        int64_t zero[2] = { 0, 0 };
        if (!rl_orbis_write(k->a[1], zero, sizeof zero))
            return rl_orbis_fail(RL_ORBIS_EFAULT);
    }
    return 0;
}

uint64_t h_sched_yield(rl_orbis_call *k)
{
    (void)k;
    rl_host_yield();
    return 0;
}

uint64_t h_sysconf(rl_orbis_call *k)
{
    switch ((int)k->a[0]) {
    case 3: return 128;
    case 5: return 1024;
    case 47: return RL_ORBIS_PAGE;
    case 56: return 1024;
    case 57:
    case 58: return RL_ORBIS_CPUS;
    default: return rl_orbis_fail(RL_ORBIS_EINVAL);
    }
}

uint64_t h___error(rl_orbis_call *k)
{
    (void)k;
    rl_orbis_thread *t = rl_orbis_self();
    return t ? rl_orbis_errno_addr(t) : 0;
}

bool rl_orbis_read_sigset(uint64_t addr, uint32_t out[4]) { return rl_orbis_read(addr, out, 16); }

static bool sig_valid(int32_t s) { return s >= 1 && s <= NSIG_GUEST; }

static void set_bit(uint32_t m[4], unsigned sig) { m[(sig - 1) / 32] |= 1u << ((sig - 1) % 32); }
static void clear_bit(uint32_t m[4], unsigned sig) { m[(sig - 1) / 32] &= ~(1u << ((sig - 1) % 32)); }
static bool has_bit(const uint32_t m[4], unsigned sig) { return (m[(sig - 1) / 32] >> ((sig - 1) % 32)) & 1u; }

static bool ignored_by_default(unsigned sig)
{
    return sig == SIGURG_NUM || sig == SIGCONT_NUM || sig == SIGCHLD_NUM || sig == SIGWINCH_NUM || sig == SIGINFO_NUM;
}

static void deliver_one(rl_ctx *c, rl_orbis_thread *t, unsigned sig)
{
    pthread_mutex_lock(&g_sig_lock);
    sig_entry e = g_sig[sig];
    if (e.handler != SIG_DFL_VALUE && e.handler != SIG_IGN_VALUE && (e.flags & FB_SA_RESETHAND))
        g_sig[sig] = (sig_entry){ 0 };
    pthread_mutex_unlock(&g_sig_lock);
    if (e.handler == SIG_IGN_VALUE || (e.handler == SIG_DFL_VALUE && ignored_by_default(sig)))
        return;
    if (e.handler == SIG_DFL_VALUE) {
        fflush(NULL);
        rl_process_exit(128u + sig);
        return;
    }
    uint32_t saved[4];
    memcpy(saved, t->mask, sizeof saved);
    for (int i = 0; i < 4; i++)
        t->mask[i] |= e.mask[i];
    if (!(e.flags & FB_SA_NODEFER))
        set_bit(t->mask, sig);
    uint64_t info = 0, uc = 0;
    if (e.flags & FB_SA_SIGINFO) {
        info = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
        uc = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
        uint32_t si[4] = { sig, 0, 0x10001u, 0 };
        if (!info || !uc || !rl_orbis_write(info, si, sizeof si))
            rl_orbis_stop("orbis-signal", "no memory for the siginfo of signal %u", sig);
    }
    (void)rl_orbis_call_guest(c, e.handler, sig, info, uc);
    memcpy(t->mask, saved, sizeof saved);
    if (info)
        rl_orbis_release(info, RL_ORBIS_PAGE);
    if (uc)
        rl_orbis_release(uc, RL_ORBIS_PAGE);
}

void rl_orbis_signals_deliver(rl_ctx *c)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return;
    for (unsigned s = 1; s <= NSIG_GUEST; s++) {
        if (has_bit(t->pending, s) && !has_bit(t->mask, s) && !rl_orbis_pending(c)) {
            clear_bit(t->pending, s);
            deliver_one(c, t, s);
        }
    }
}

uint64_t h_sigprocmask(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return rl_orbis_fail(RL_ORBIS_ESRCH);
    int how = (int)k->a[0];
    uint32_t set[4] = { 0 };
    if (k->a[1]) {
        if (how < 1 || how > 3)
            return rl_orbis_fail(RL_ORBIS_EINVAL);
        if (!rl_orbis_read_sigset(k->a[1], set))
            return rl_orbis_fail(RL_ORBIS_EFAULT);
    }
    uint32_t old[4];
    memcpy(old, t->mask, sizeof old);
    if (k->a[1]) {
        clear_bit(set, SIGKILL_NUM);
        clear_bit(set, SIGSTOP_NUM);
        for (int i = 0; i < 4; i++)
            t->mask[i] = how == 1 ? (t->mask[i] | set[i]) : how == 2 ? (t->mask[i] & ~set[i]) : set[i];
    }
    if (k->a[2] && !rl_orbis_write(k->a[2], old, sizeof old))
        return rl_orbis_fail(RL_ORBIS_EFAULT);
    if (k->a[1])
        rl_orbis_signals_deliver(k->c);
    return 0;
}

uint64_t h__nanosleep(rl_orbis_call *k) { return h_nanosleep(k); }
uint64_t h__sigprocmask(rl_orbis_call *k) { return h_sigprocmask(k); }

uint64_t h_sigaction(rl_orbis_call *k)
{
    int32_t sig = (int32_t)k->a[0];
    if (!sig_valid(sig))
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    uint8_t in[32];
    if (k->a[1]) {
        if (sig == SIGKILL_NUM || sig == SIGSTOP_NUM)
            return rl_orbis_fail(RL_ORBIS_EINVAL);
        if (!rl_orbis_read(k->a[1], in, sizeof in))
            return rl_orbis_fail(RL_ORBIS_EFAULT);
    }
    pthread_mutex_lock(&g_sig_lock);
    sig_entry old = g_sig[sig];
    pthread_mutex_unlock(&g_sig_lock);
    if (k->a[2]) {
        uint8_t out[32] = { 0 };
        memcpy(out, &old.handler, 8);
        memcpy(out + 8, &old.flags, 4);
        memcpy(out + 16, old.mask, 16);
        if (!rl_orbis_write(k->a[2], out, sizeof out))
            return rl_orbis_fail(RL_ORBIS_EFAULT);
    }
    if (k->a[1]) {
        sig_entry e;
        memcpy(&e.handler, in, 8);
        memcpy(&e.flags, in + 8, 4);
        memcpy(e.mask, in + 16, 16);
        pthread_mutex_lock(&g_sig_lock);
        g_sig[sig] = e;
        pthread_mutex_unlock(&g_sig_lock);
    }
    return 0;
}

uint64_t h_signal(rl_orbis_call *k)
{
    int32_t sig = (int32_t)k->a[0];
    if (!sig_valid(sig) || sig == SIGKILL_NUM || sig == SIGSTOP_NUM)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    pthread_mutex_lock(&g_sig_lock);
    uint64_t old_handler = g_sig[sig].handler;
    g_sig[sig] = (sig_entry){ .handler = k->a[1], .flags = FB_SA_RESTART };
    pthread_mutex_unlock(&g_sig_lock);
    return old_handler;
}

uint64_t h_raise(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    int32_t sig = (int32_t)k->a[0];
    if (!sig_valid(sig))
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    if (!t)
        return rl_orbis_fail(RL_ORBIS_ESRCH);
    set_bit(t->pending, sig);
    rl_orbis_signals_deliver(k->c);
    if (rl_orbis_pending(k->c))
        k->leave = true;
    return 0;
}

bool rl_orbis_exited(int *status)
{
    if (status)
        *status = g_exit_status;
    return g_exited;
}

void rl_orbis_exit_reset(void)
{
    g_exited = false;
    g_exit_status = 0;
}

void rl_orbis_exit(int status)
{
    rl_orbis_thread_dtor_not_run();
    g_exit_status = status;
    g_exited = true;
    fflush(NULL);
    rl_process_exit((uint32_t)status);
}

uint64_t h__exit(rl_orbis_call *k)
{
    rl_orbis_exit((int)k->a[0]);
    (void)rl_pend_exit_process(k->c, (uint32_t)k->a[0]);
    k->leave = true;
    return 0;
}
