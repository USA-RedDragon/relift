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
#include "present.h"
#include "wave_report.h"
#include "relift/mutex.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

enum { NSIG_GUEST = 128, SIG_DFL_VALUE = 0, SIG_IGN_VALUE = 1 };

enum { FB_SA_ONSTACK = 1, FB_SA_RESTART = 2, FB_SA_RESETHAND = 4, FB_SA_NODEFER = 0x10, FB_SA_SIGINFO = 0x40 };

enum { SIGKILL_NUM = 9, SIGSTOP_NUM = 17, SIGURG_NUM = 16, SIGCONT_NUM = 19, SIGCHLD_NUM = 20, SIGWINCH_NUM = 28, SIGINFO_NUM = 29 };

typedef struct sig_entry {
    uint64_t handler;
    uint32_t flags;
    uint32_t mask[4];
} sig_entry;

static sig_entry g_sig[NSIG_GUEST + 1];
static uint32_t g_process_pending[4];
static uint32_t g_timer_pending;
static rl_orbis_thread *g_image_watchers;
enum { TIMER_ALARM_SIGNAL = 14 };
static rl_mutex g_sig_lock = RL_MUTEX_INIT;
static rl_cond g_sig_ready = RL_COND_INIT;
static atomic_int g_exit_status;
static atomic_bool g_exited;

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
    rl_orbis_sleep((uint64_t)(uint32_t)k->a[0] * 1000ull, 0);
    return 0;
}

uint64_t h_nanosleep(rl_orbis_call *k)
{
    int64_t ts[2];
    if (!rl_orbis_read(k->a[0], ts, sizeof ts))
        return rl_orbis_fail(RL_ORBIS_EFAULT);
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    int64_t result = rl_orbis_nanosleep_request(k, ts);
    if (result) {
        rl_orbis_signal_finish(k);
        return rl_orbis_fail((int)-result);
    }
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

static bool sig_ignored(sig_entry e, unsigned sig)
{
    return e.handler == SIG_IGN_VALUE || (e.handler == SIG_DFL_VALUE && ignored_by_default(sig));
}

const char *rl_orbis_process_signal(rl_orbis_call *k, unsigned sig)
{
    rl_mutex_lock(&g_sig_lock);
    const sig_entry e = g_sig[sig];
    if (sig_ignored(e, sig)) {
        rl_mutex_unlock(&g_sig_lock);
        return NULL;
    }
    if (sig > 64 || e.handler == SIG_DFL_VALUE || (e.flags & ~(FB_SA_RESTART | FB_SA_RESETHAND | FB_SA_NODEFER))) {
        rl_mutex_unlock(&g_sig_lock);
        return "kill: requested signal disposition or queueing is not modeled";
    }
    set_bit(g_process_pending, sig);
    rl_cond_broadcast(&g_sig_ready);
    rl_mutex_unlock(&g_sig_lock);
    rl_orbis_signals_deliver(k->c);
    return NULL;
}

void rl_orbis_timer_alarm(unsigned id)
{
    rl_mutex_lock(&g_sig_lock);
    if (!sig_ignored(g_sig[TIMER_ALARM_SIGNAL], TIMER_ALARM_SIGNAL)) {
        g_timer_pending |= UINT32_C(1) << id;
        for (rl_orbis_thread *t = g_image_watchers; t; t = t->image_next) {
            if (!has_bit(t->mask, TIMER_ALARM_SIGNAL))
                t->signal_wake(t->signal_wake_arg);
        }
        rl_cond_broadcast(&g_sig_ready);
    }
    rl_mutex_unlock(&g_sig_lock);
}

void rl_orbis_timer_cancel(unsigned id)
{
    rl_mutex_lock(&g_sig_lock);
    g_timer_pending &= ~(UINT32_C(1) << id);
    rl_mutex_unlock(&g_sig_lock);
}

bool rl_orbis_timer_waiting(unsigned id)
{
    rl_mutex_lock(&g_sig_lock);
    const bool waiting = (g_timer_pending & (UINT32_C(1) << id)) != 0;
    rl_mutex_unlock(&g_sig_lock);
    return waiting;
}

static bool signal_pending(const rl_orbis_thread *t, unsigned sig)
{
    return has_bit(t->pending, sig) || has_bit(g_process_pending, sig) || (sig == TIMER_ALARM_SIGNAL && g_timer_pending);
}

static void signal_remove(rl_orbis_thread *t, unsigned sig)
{
    if (has_bit(t->pending, sig)) {
        clear_bit(t->pending, sig);
        clear_bit(t->pending_lwp, sig);
    } else if (has_bit(g_process_pending, sig))
        clear_bit(g_process_pending, sig);
    else if (sig == TIMER_ALARM_SIGNAL && g_timer_pending)
        g_timer_pending &= g_timer_pending - 1;
}

static int signal_post_locked(rl_orbis_thread *t, int32_t sig, bool peer)
{
    const sig_entry e = g_sig[sig];
    int error = 0;
    if (!sig_ignored(e, (unsigned)sig)) {
        if (peer && (e.handler == SIG_DFL_VALUE ||
                     (e.flags & ~(FB_SA_RESTART | FB_SA_RESETHAND | FB_SA_NODEFER | FB_SA_SIGINFO | FB_SA_ONSTACK)))) {
            error = RL_ORBIS_EOPNOTSUPP;
        } else {
            if (peer && !has_bit(t->pending, (unsigned)sig))
                set_bit(t->pending_lwp, (unsigned)sig);
            set_bit(t->pending, (unsigned)sig);
            rl_cond_broadcast(&g_sig_ready);
            if (t->signal_wake)
                t->signal_wake(t->signal_wake_arg);
        }
    }
    return error;
}

int rl_orbis_signal_post(rl_orbis_thread *t, int32_t sig, bool peer)
{
    if (!sig_valid(sig))
        return RL_ORBIS_EINVAL;
    rl_mutex_lock(&g_sig_lock);
    int error = signal_post_locked(t, sig, peer);
    rl_mutex_unlock(&g_sig_lock);
    return error;
}

const char *rl_orbis_thr_kill2(rl_ctx *c, uint64_t id, int32_t sig, int64_t *result)
{
    const bool peers = id == UINT64_MAX;
    if (!peers && !(uint32_t)id) {
        *result = -RL_ORBIS_ESRCH;
        return NULL;
    }
    const bool invalid = sig && !sig_valid(sig);
    rl_orbis_thread *self = rl_orbis_self();
    rl_orbis_thread *threads = rl_orbis_threads_lock();
    bool deliver = false;
    int error = peers && invalid ? RL_ORBIS_EINVAL : RL_ORBIS_ESRCH;
    rl_mutex_lock(&g_sig_lock);
    for (rl_orbis_thread *t = threads; t; t = t->next) {
        if (t->finished || t->raw_exiting || (peers ? t == self : t->guest_tid != (uint32_t)id))
            continue;
        if (invalid) {
            error = RL_ORBIS_EINVAL;
            break;
        }
        if (sig > 64 && !sig_ignored(g_sig[sig], (unsigned)sig)) {
            error = RL_ORBIS_EOPNOTSUPP;
            break;
        }
        error = sig ? signal_post_locked(t, sig, true) : 0;
        deliver = sig && !error && t == self;
        if (!peers || !sig || error)
            break;
    }
    rl_mutex_unlock(&g_sig_lock);
    rl_orbis_threads_unlock();
    if (error == RL_ORBIS_EOPNOTSUPP)
        return "thr_kill2: requested signal disposition or queueing is not modeled";
    *result = -error;
    if (deliver)
        rl_orbis_signals_deliver(c);
    return NULL;
}

typedef struct {
    uint32_t mask[4];
    uint64_t onstack, registers[15];
    uint32_t trap;
    uint16_t fs, gs;
    uint64_t address;
    uint32_t flags;
    uint16_t es, ds;
    uint64_t error, rip, cs, rflags, rsp, ss, length, format, owner;
    uint8_t fx[512];
    uint64_t fsbase, gsbase, extended, extended_size, spare[4], link, stack, size;
    uint32_t stack_flags, padding, uc_flags, reserved[7];
} signal_context;

_Static_assert(offsetof(signal_context, rip) == 176 && offsetof(signal_context, fx) == 240 &&
               offsetof(signal_context, link) == 816 && sizeof(signal_context) == 880, "amd64 ucontext");

static const unsigned signal_regs[15] = {
    RL_X64_RDI, RL_X64_RSI, RL_X64_RDX, RL_X64_RCX, RL_X64_R8, RL_X64_R9, RL_X64_RAX, RL_X64_RBX,
    RL_X64_RBP, RL_X64_R10, RL_X64_R11, RL_X64_R12, RL_X64_R13, RL_X64_R14, RL_X64_R15
};

enum { FB_SS_ONSTACK = 1, FB_SS_DISABLE = 4, FB_MINSIGSTKSZ = 2048 };

static bool on_altstack(const rl_orbis_thread *t, uint64_t sp)
{
    return t->alt_enabled && sp - t->alt_sp < t->alt_size;
}

static void save_context(signal_context *u, const rl_ctx *c, const rl_orbis_thread *t)
{
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    memcpy(u->mask, t->mask, sizeof u->mask);
    for (size_t i = 0; i < 15; i++)
        u->registers[i] = r.r[signal_regs[i]];
    u->rip = r.rip;
    u->rsp = r.r[RL_X64_RSP];
    u->rflags = r.rflags;
    u->cs = r.cs;
    u->ss = r.ss;
    u->fs = r.fs;
    u->gs = r.gs;
    u->ds = r.ds;
    u->es = r.es;
    u->flags = 3;
    u->fsbase = r.fs_base;
    u->gsbase = r.gs_base;
    u->length = 800;
    u->format = 0x10002;
    u->owner = 0x20001;
    rl_x64_fx_get(c, u->fx);
    u->stack = t->alt_sp;
    u->size = t->alt_size;
    u->onstack = on_altstack(t, u->rsp);
    u->stack_flags = t->alt_enabled ? (u->onstack ? FB_SS_ONSTACK : 0) : FB_SS_DISABLE;
}

static void restore_context(rl_ctx *c, uint64_t addr, const signal_context *original, uint32_t mask[4])
{
    signal_context u;
    if (!rl_orbis_guest_accessible(addr, sizeof u, RL_VM_R) || !rl_orbis_read(addr, &u, sizeof u))
        rl_orbis_stop("orbis-sigreturn", "unreadable saved context");
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    for (size_t i = 0; i < 15; i++) {
        r.r[signal_regs[i]] = u.registers[i];
        u.registers[i] = original->registers[i];
    }
    r.rip = u.rip;
    r.r[RL_X64_RSP] = u.rsp;
    r.rflags = u.rflags;
    memcpy(mask, u.mask, sizeof u.mask);
    clear_bit(mask, SIGKILL_NUM);
    clear_bit(mask, SIGSTOP_NUM);
    memcpy(u.mask, original->mask, sizeof u.mask);
    u.rip = original->rip;
    u.rsp = original->rsp;
    u.rflags = original->rflags;
    if (((r.rflags ^ original->rflags) & ~UINT64_C(0xcd5)) || memcmp(&u, original, sizeof u))
        rl_orbis_stop("orbis-sigreturn", "unsupported change to saved machine state");
    rl_x64_regs_set(c, &r);
}

int64_t rl_orbis_sys_sigaltstack(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return -RL_ORBIS_ESRCH;
    const bool active = on_altstack(t, k->c->r[RL_X64_RSP]);
    const uint64_t old[3] = {
        t->alt_sp, t->alt_size, t->alt_enabled ? (active ? FB_SS_ONSTACK : 0) : FB_SS_DISABLE,
    };
    if (k->a[0]) {
        uint64_t next[3];
        if (!rl_orbis_guest_accessible(k->a[0], sizeof next, RL_VM_R) || !rl_orbis_read(k->a[0], next, sizeof next))
            return -RL_ORBIS_EFAULT;
        if (active)
            return -RL_ORBIS_EPERM;
        const uint32_t flags = (uint32_t)next[2];
        if (flags & ~(uint32_t)FB_SS_DISABLE)
            return -RL_ORBIS_EINVAL;
        if (flags & FB_SS_DISABLE) {
            t->alt_enabled = false;
        } else {
            if (next[1] < FB_MINSIGSTKSZ)
                return -RL_ORBIS_ENOMEM;
            t->alt_sp = next[0];
            t->alt_size = next[1];
            t->alt_enabled = true;
        }
    }
    if (k->a[1] && (!rl_orbis_guest_accessible(k->a[1], sizeof old, RL_VM_W) || !rl_orbis_write(k->a[1], old, sizeof old)))
        return -RL_ORBIS_EFAULT;
    return 0;
}

static void deliver_one(rl_ctx *c, rl_orbis_thread *t, unsigned sig, sig_entry e, const rl_orbis_fault *fault,
                        const uint32_t return_mask[4], bool lwp)
{
    if (sig_ignored(e, sig))
        return;
    if (e.handler == SIG_DFL_VALUE) {
        rl_orbis_wave_exit();
        rl_process_exit(128u + sig);
        return;
    }
    signal_context u = {0};
    save_context(&u, c, t);
    if (return_mask)
        memcpy(u.mask, return_mask, sizeof u.mask);
    if (fault) {
        u.trap = fault->trap;
        u.error = fault->error;
        if (u.trap == 12)
            u.address = fault->address;
    }
    uint32_t saved[4];
    memcpy(saved, u.mask, sizeof saved);
    for (int i = 0; i < 4; i++)
        t->mask[i] |= e.mask[i];
    if (!(e.flags & FB_SA_NODEFER))
        set_bit(t->mask, sig);
    uint64_t info = 0, uc = 0, top = u.rsp;
    if ((e.flags & FB_SA_ONSTACK) && t->alt_enabled && !u.onstack) {
        if (t->alt_sp > UINT64_MAX - t->alt_size)
            rl_orbis_stop("orbis-signal-stack", "invalid alternate stack range for signal %u", sig);
        top = t->alt_sp + t->alt_size;
    }
    if (fault || (e.flags & FB_SA_SIGINFO)) {
        uint32_t si[20] = { sig, 0, fault ? fault->code : 0x10001u, 0 };
        if (fault) {
            memcpy(si + 6, &fault->address, sizeof fault->address);
            si[10] = fault->trap;
        } else if (lwp) {
            si[2] = 0x10007u;
            si[3] = RL_ORBIS_PROC_PID;
            si[4] = RL_ORBIS_PROC_UID;
        }
        uc = (top - 128 - sizeof u) & ~UINT64_C(15);
        info = uc - sizeof si;
        if (top < 128 + sizeof u + sizeof si + 16 || !rl_orbis_guest_accessible(info, sizeof si + sizeof u, RL_VM_W) ||
            !rl_orbis_write(info, si, sizeof si) || !rl_orbis_write(uc, &u, sizeof u))
            rl_orbis_stop("orbis-signal-stack", "cannot write signal %u frame", sig);
        top = info;
    }
    rl_ctx saved_cpu;
    memcpy(&saved_cpu, c, offsetof(rl_ctx, pend));
    c->r[RL_X64_RSP] = top;
    c->df = 0;
    uint64_t outer = t->signal_context, outer_top = t->handler_top, outer_bottom = t->handler_bottom;
    t->handler_top = top;
    t->handler_bottom = top - t->alt_sp <= t->alt_size && t->alt_enabled ? t->alt_sp : 0;
    t->signal_context = uc;
    t->signal_depth++;
    (void)rl_orbis_call_guest(c, e.handler, sig, info, uc);
    t->signal_depth--;
    t->signal_context = outer;
    t->handler_top = outer_top;
    t->handler_bottom = outer_bottom;
    if (!rl_orbis_pending(c)) {
        memcpy(c, &saved_cpu, offsetof(rl_ctx, pend));
        if (uc)
            restore_context(c, uc, &u, saved);
    }
    memcpy(t->mask, saved, sizeof saved);
}

bool rl_orbis_signal_fault(rl_ctx *c, const rl_orbis_fault *fault)
{
    unsigned sig = fault->sig;
    uint64_t address = fault->address;
    rl_orbis_thread *t = rl_orbis_self();
    if (!t || !sig_valid((int)sig))
        return false;
    if (t->signal_depth)
        rl_orbis_stop("orbis-signal-nested", "guest signal %u inside a handler", sig);
    rl_mutex_lock(&g_sig_lock);
    sig_entry e = g_sig[sig];
    bool caught = e.handler > SIG_IGN_VALUE && !has_bit(t->mask, sig);
    if (caught && (e.flags & FB_SA_RESETHAND))
        g_sig[sig] = (sig_entry){0};
    rl_mutex_unlock(&g_sig_lock);
    if (!caught)
        return false;
    bool valid = rl_orbis_image_entry(e.handler);
#if defined(RL_NATIVE_EXEC) && defined(__linux__) && defined(__x86_64__)
    if (!valid && !rl_orbis_is_ps5() && rl_dispatch_find_ctx(c, e.handler) && rl_orbis_guest_accessible(e.handler, 1, RL_VM_X))
        valid = true;
#endif
    if (!valid || (e.flags & ~(FB_SA_ONSTACK | FB_SA_RESTART | FB_SA_RESETHAND | FB_SA_NODEFER | FB_SA_SIGINFO)))
        rl_orbis_stop("orbis-signal", "unsupported handler for guest signal %u", sig);
    if (t->retry_pc == c->pc && t->retry_address == address && t->retry_signal == sig)
        rl_orbis_stop("orbis-signal-unrepaired", "guest signal %u recurred after sigreturn", sig);
    uint64_t pc = c->pc;
    deliver_one(c, t, sig, e, fault, NULL, false);
    t->retry_pc = pc;
    t->retry_address = address;
    t->retry_signal = c->pc == pc ? sig : 0;
    return true;
}
static bool take_signal(rl_orbis_thread *t, rl_orbis_call *k, unsigned first)
{
    for (unsigned sig = first; sig <= NSIG_GUEST; ++sig) {
        if (!signal_pending(t, sig) || has_bit(t->mask, sig))
            continue;
        k->wait_signal.lwp = has_bit(t->pending_lwp, sig);
        signal_remove(t, sig);
        const sig_entry e = g_sig[sig];
        if (sig_ignored(e, sig))
            continue;
        if (e.handler != SIG_DFL_VALUE && (e.flags & FB_SA_RESETHAND))
            g_sig[sig] = (sig_entry){0};
        k->wait_signal.handler = e.handler;
        k->wait_signal.flags = e.flags;
        memcpy(k->wait_signal.mask, e.mask, sizeof e.mask);
        k->wait_signal.number = sig;
        return true;
    }
    return false;
}

bool rl_orbis_signal_take(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t || !k->c || rl_orbis_pending(k->c))
        return false;
    rl_mutex_lock(&g_sig_lock);
    const bool caught = take_signal(t, k, 1);
    rl_mutex_unlock(&g_sig_lock);
    return caught;
}

bool rl_orbis_signal_image_watch(void (*wake)(void *), void *arg)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return false;
    rl_mutex_lock(&g_sig_lock);
    t->signal_wake = wake;
    t->signal_wake_arg = arg;
    bool ready = false;
    if (wake) {
        t->image_next = g_image_watchers;
        g_image_watchers = t;
        ready = g_timer_pending && !has_bit(t->mask, TIMER_ALARM_SIGNAL);
        for (size_t i = 0; i < 4; i++)
            ready |= ((t->pending[i] | g_process_pending[i]) & ~t->mask[i]) != 0;
    } else {
        rl_orbis_thread **link = &g_image_watchers;
        while (*link && *link != t)
            link = &(*link)->image_next;
        if (*link)
            *link = t->image_next;
        t->image_next = NULL;
    }
    rl_mutex_unlock(&g_sig_lock);
    return ready;
}

void rl_orbis_signal_watch(void (*wake)(void *), void *arg)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return;
    rl_mutex_lock(&g_sig_lock);
    t->signal_wake = wake;
    t->signal_wake_arg = arg;
    rl_mutex_unlock(&g_sig_lock);
}

bool rl_orbis_signal_sleep(rl_orbis_call *k, uint64_t duration, uint64_t *remaining)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t) {
        rl_sleep_ns(duration);
        return false;
    }
    const uint64_t start = rl_clock_ns();
    rl_mutex_lock(&g_sig_lock);
    for (;;) {
        const uint64_t elapsed = rl_clock_ns() - start;
        if (elapsed >= duration)
            break;
        *remaining = duration - elapsed;
        if (!rl_orbis_pending(k->c) && take_signal(t, k, 1)) {
            rl_mutex_unlock(&g_sig_lock);
            return true;
        }
        rl_orbis_wait_begin("sleep", k->a[0]);
        (void)rl_cond_wait(&g_sig_ready, &g_sig_lock, (int64_t)*remaining);
        rl_orbis_wait_end();
    }
    rl_mutex_unlock(&g_sig_lock);
    return false;
}

void rl_orbis_wake_event(void)
{
    rl_mutex_lock(&g_sig_lock);
    rl_cond_broadcast(&g_sig_ready);
    rl_mutex_unlock(&g_sig_lock);
}

int64_t rl_orbis_wait_event(rl_orbis_call *k, bool (*probe)(void *, int64_t *, int64_t *), void *arg)
{
    rl_orbis_thread *t = rl_orbis_self();
    int64_t result = 0, delay = -1;
    rl_mutex_lock(&g_sig_lock);
    while (!probe(arg, &result, &delay)) {
        if (t && k->c && take_signal(t, k, 1)) {
            result = k->wait_signal.flags & FB_SA_RESTART ? RL_ORBIS_WAIT_RESTART : -RL_ORBIS_EINTR;
            break;
        }
        (void)rl_cond_wait(&g_sig_ready, &g_sig_lock, delay);
    }
    rl_mutex_unlock(&g_sig_lock);
    return result;
}

void rl_orbis_signal_finish(rl_orbis_call *k)
{
    const unsigned sig = k->wait_signal.number;
    if (sig) {
        sig_entry e = { .handler = k->wait_signal.handler, .flags = k->wait_signal.flags };
        memcpy(e.mask, k->wait_signal.mask, sizeof e.mask);
        k->wait_signal.number = 0;
        const uint32_t *return_mask = k->wait_signal.has_return_mask ? k->wait_signal.return_mask : NULL;
        k->wait_signal.has_return_mask = false;
        deliver_one(k->c, rl_orbis_self(), sig, e, NULL, return_mask, k->wait_signal.lwp);
    }
}

void rl_orbis_signals_deliver(rl_ctx *c)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return;
    rl_orbis_call k = { .c = c };
    for (unsigned first = 1; !rl_orbis_pending(c);) {
        rl_mutex_lock(&g_sig_lock);
        const bool caught = take_signal(t, &k, first);
        rl_mutex_unlock(&g_sig_lock);
        if (!caught)
            break;
        first = k.wait_signal.number + 1;
        rl_orbis_signal_finish(&k);
    }
}

int64_t rl_orbis_sys_sigprocmask(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return -RL_ORBIS_ESRCH;
    const int32_t how = (int32_t)k->a[0];
    uint32_t set[4] = { 0 };
    if (k->a[1]) {
        if (!rl_orbis_guest_accessible(k->a[1], sizeof set, RL_VM_R) || !rl_orbis_read_sigset(k->a[1], set))
            return -RL_ORBIS_EFAULT;
        if (how < 1 || how > 3)
            return -RL_ORBIS_EINVAL;
    }
    uint32_t old[4];
    memcpy(old, t->mask, sizeof old);
    if (k->a[1]) {
        clear_bit(set, SIGKILL_NUM);
        clear_bit(set, SIGSTOP_NUM);
        for (int i = 0; i < 4; i++)
            t->mask[i] = how == 1 ? (t->mask[i] | set[i]) : how == 2 ? (t->mask[i] & ~set[i]) : set[i];
    }
    const bool copy_failed = k->a[2] && (!rl_orbis_guest_accessible(k->a[2], sizeof old, RL_VM_W) ||
                                         !rl_orbis_write(k->a[2], old, sizeof old));
    if (k->a[1])
        rl_orbis_signals_deliver(k->c);
    return copy_failed ? -RL_ORBIS_EFAULT : 0;
}

int64_t rl_orbis_sys_sigsuspend(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return -RL_ORBIS_ESRCH;
    uint32_t temporary[4];
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof temporary, RL_VM_R) ||
        !rl_orbis_read_sigset(k->a[0], temporary))
        return -RL_ORBIS_EFAULT;
    clear_bit(temporary, SIGKILL_NUM);
    clear_bit(temporary, SIGSTOP_NUM);
    rl_mutex_lock(&g_sig_lock);
    memcpy(k->wait_signal.return_mask, t->mask, sizeof t->mask);
    k->wait_signal.has_return_mask = true;
    memcpy(t->mask, temporary, sizeof temporary);
    while (!take_signal(t, k, 1))
        (void)rl_cond_wait(&g_sig_ready, &g_sig_lock, -1);
    rl_mutex_unlock(&g_sig_lock);
    return -RL_ORBIS_EINTR;
}

void rl_orbis_thread_wake_token(rl_orbis_thread *t, bool self)
{
    rl_mutex_lock(&g_sig_lock);
    if (self)
        t->self_wake = true;
    else
        t->peer_wake = true;
    rl_cond_broadcast(&g_sig_ready);
    rl_mutex_unlock(&g_sig_lock);
}

int64_t rl_orbis_sys_thr_suspend(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return -RL_ORBIS_ESRCH;
    const bool timed = k->a[0] != 0;
    uint64_t budget = 0;
    if (timed) {
        const uint64_t addr = k->a[0];
        int64_t ts[2];
        if (!rl_orbis_guest_accessible(addr, sizeof ts, RL_VM_R) || !rl_orbis_read(addr, ts, sizeof ts))
            return -RL_ORBIS_EFAULT;
        if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
            return -RL_ORBIS_EINVAL;
        const uint64_t sec = (uint64_t)ts[0], ns = (uint64_t)ts[1];
        budget = sec > (UINT64_MAX - ns) / 1000000000 ? UINT64_MAX : sec * 1000000000 + ns;
    }
    const uint64_t start = timed ? rl_clock_ns() : 0;
    rl_mutex_lock(&g_sig_lock);
    for (;;) {
        if (t->self_wake || t->peer_wake) {
            if (t->self_wake)
                t->self_wake = false;
            else
                t->peer_wake = false;
            rl_mutex_unlock(&g_sig_lock);
            return 0;
        }
        const uint64_t elapsed = timed ? rl_clock_ns() - start : 0;
        if (timed && elapsed >= budget) {
            rl_mutex_unlock(&g_sig_lock);
            return -RL_ORBIS_ETIMEDOUT;
        }
        if (take_signal(t, k, 1)) {
            const bool restart = !timed && (k->wait_signal.flags & FB_SA_RESTART);
            rl_mutex_unlock(&g_sig_lock);
            if (!restart)
                return -RL_ORBIS_EINTR;
            rl_orbis_signal_finish(k);
            if (rl_orbis_pending(k->c))
                return -RL_ORBIS_EINTR;
            rl_mutex_lock(&g_sig_lock);
            continue;
        }
        const uint64_t left = budget - elapsed;
        const int64_t wait = !timed ? -1 : left > 1000000000 ? 1000000000 : (int64_t)left;
        (void)rl_cond_wait(&g_sig_ready, &g_sig_lock, wait);
    }
}

const char *rl_orbis_sys_sigwait(rl_orbis_call *k, uint32_t nr, int64_t *result)
{
    const bool timed = nr == 345, returns_signal = nr != 429;
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return timed ? "sigtimedwait: no guest thread" : nr == 346 ? "sigwaitinfo: no guest thread" : "sigwait: no guest thread";
    int64_t timeout[2] = { 0 };
    if (timed && k->a[2] && (!rl_orbis_guest_accessible(k->a[2], sizeof timeout, RL_VM_R) ||
                            !rl_orbis_read(k->a[2], timeout, sizeof timeout))) {
        *result = -RL_ORBIS_EFAULT;
        return NULL;
    }
    uint32_t set[4];
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof set, RL_VM_R) || !rl_orbis_read_sigset(k->a[0], set)) {
        *result = returns_signal ? -RL_ORBIS_EFAULT : RL_ORBIS_EFAULT;
        return NULL;
    }
    if (returns_signal && k->a[1])
        return timed ? "sigtimedwait: siginfo is not modeled" : "sigwaitinfo: siginfo is not modeled";
    clear_bit(set, SIGKILL_NUM);
    clear_bit(set, SIGSTOP_NUM);
    const bool deadline = timed && k->a[2];
    const bool valid = timeout[1] >= 0 && timeout[1] < 1000000000;
    uint64_t budget = 0;
    if (valid && timeout[0] >= 0) {
        const uint64_t ns = (uint64_t)timeout[1];
        const uint64_t sec = (uint64_t)timeout[0];
        budget = sec > (UINT64_MAX - ns) / 1000000000 ? UINT64_MAX : sec * 1000000000 + ns;
    }
    const uint64_t start = deadline ? rl_clock_ns() : 0;
    int32_t found = 0;
    rl_mutex_lock(&g_sig_lock);
    for (;;) {
        for (unsigned sig = 1; sig <= NSIG_GUEST; ++sig) {
            if (!signal_pending(t, sig) || sig_ignored(g_sig[sig], sig))
                continue;
            if (has_bit(set, sig)) {
                signal_remove(t, sig);
                found = (int32_t)sig;
                break;
            }
            if (!has_bit(t->mask, sig)) {
                (void)take_signal(t, k, sig);
                break;
            }
        }
        if (found)
            break;
        if (k->wait_signal.number) {
            const bool restart = !deadline && (k->wait_signal.flags & FB_SA_RESTART);
            rl_mutex_unlock(&g_sig_lock);
            if (!restart) {
                *result = returns_signal ? -RL_ORBIS_EINTR : RL_ORBIS_EINTR;
                return NULL;
            }
            rl_orbis_signal_finish(k);
            if (rl_orbis_pending(k->c)) {
                *result = returns_signal ? -RL_ORBIS_EINTR : RL_ORBIS_EINTR;
                return NULL;
            }
            rl_mutex_lock(&g_sig_lock);
            continue;
        }
        int64_t wait = -1;
        if (deadline) {
            const uint64_t elapsed = rl_clock_ns() - start;
            if (!valid || elapsed >= budget) {
                rl_mutex_unlock(&g_sig_lock);
                *result = valid ? -RL_ORBIS_EAGAIN : -RL_ORBIS_EINVAL;
                return NULL;
            }
            const uint64_t remaining = budget - elapsed;
            wait = remaining > 1000000000 ? 1000000000 : (int64_t)remaining;
        }
        (void)rl_cond_wait(&g_sig_ready, &g_sig_lock, wait);
    }
    rl_mutex_unlock(&g_sig_lock);
    if (returns_signal) {
        *result = found;
        return NULL;
    }
    *result = !k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof found, RL_VM_W) ||
                      !rl_orbis_write(k->a[1], &found, sizeof found)
                  ? RL_ORBIS_EFAULT : 0;
    return NULL;
}

void rl_orbis_timer_signal_deliver(rl_ctx *c)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t || rl_orbis_pending(c))
        return;
    rl_mutex_lock(&g_sig_lock);
    const bool ready = g_timer_pending && !has_bit(t->mask, TIMER_ALARM_SIGNAL);
    rl_mutex_unlock(&g_sig_lock);
    if (ready)
        rl_orbis_signals_deliver(c);
}

int64_t rl_orbis_sys_sigpending(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        return -RL_ORBIS_ESRCH;
    uint32_t pending[4];
    rl_mutex_lock(&g_sig_lock);
    for (size_t i = 0; i < sizeof pending / sizeof pending[0]; ++i)
        pending[i] = t->pending[i] | g_process_pending[i];
    if (g_timer_pending)
        set_bit(pending, TIMER_ALARM_SIGNAL);
    rl_mutex_unlock(&g_sig_lock);
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof pending, RL_VM_W) ||
        !rl_orbis_write(k->a[0], pending, sizeof pending))
        return -RL_ORBIS_EFAULT;
    return 0;
}

uint64_t h_sigprocmask(rl_orbis_call *k)
{
    const int64_t result = rl_orbis_sys_sigprocmask(k);
    return result < 0 ? rl_orbis_fail((int)-result) : (uint64_t)result;
}

uint64_t h__nanosleep(rl_orbis_call *k) { return h_nanosleep(k); }
uint64_t h__sigprocmask(rl_orbis_call *k) { return h_sigprocmask(k); }

static bool sigaction_read(uint64_t addr, sig_entry *entry)
{
    uint8_t in[32];
    if (!rl_orbis_guest_accessible(addr, sizeof in, RL_VM_R) || !rl_orbis_read(addr, in, sizeof in))
        return false;
    sig_entry e;
    memcpy(&e.handler, in, sizeof e.handler);
    memcpy(&e.flags, in + 8, sizeof e.flags);
    memcpy(e.mask, in + 12, sizeof e.mask);
    *entry = e;
    return true;
}

static bool sigaction_write(uint64_t addr, sig_entry old)
{
    uint8_t out[32] = { 0 };
    memcpy(out, &old.handler, sizeof old.handler);
    memcpy(out + 8, &old.flags, sizeof old.flags);
    memcpy(out + 12, old.mask, sizeof old.mask);
    return rl_orbis_guest_accessible(addr, sizeof out, RL_VM_W) && rl_orbis_write(addr, out, sizeof out);
}

static bool change_action(unsigned sig, const sig_entry *next, uint64_t copy_before, sig_entry *old)
{
    const bool discard = next && sig_ignored(*next, sig);
    rl_orbis_thread *threads = discard ? rl_orbis_threads_lock() : NULL;
    rl_mutex_lock(&g_sig_lock);
    *old = g_sig[sig];
    const bool ok = !copy_before || sigaction_write(copy_before, *old);
    if (ok && next) {
        g_sig[sig] = *next;
        if (discard) {
            clear_bit(g_process_pending, sig);
            for (rl_orbis_thread *t = threads; t; t = t->next) {
                clear_bit(t->pending, sig);
                clear_bit(t->pending_lwp, sig);
            }
            if (sig == TIMER_ALARM_SIGNAL)
                g_timer_pending = 0;
        }
    }
    rl_mutex_unlock(&g_sig_lock);
    if (discard)
        rl_orbis_threads_unlock();
    return ok;
}

const char *rl_orbis_sys_sigaction(rl_orbis_call *k, int64_t *result)
{
    const int32_t sig = (int32_t)k->a[0];
    const uint64_t in_addr = k->a[1], out_addr = k->a[2];
    sig_entry next = { 0 };
    if (in_addr && !sigaction_read(in_addr, &next)) {
        *result = -RL_ORBIS_EFAULT;
        return NULL;
    }
    if (!sig_valid(sig) || (in_addr && (sig == SIGKILL_NUM || sig == SIGSTOP_NUM) && next.handler != SIG_DFL_VALUE) ||
        (in_addr && next.handler > SIG_IGN_VALUE && (next.flags & ~UINT32_C(0x7f)))) {
        *result = -RL_ORBIS_EINVAL;
        return NULL;
    }
    const uint32_t supported = FB_SA_ONSTACK | FB_SA_RESTART | FB_SA_RESETHAND | FB_SA_NODEFER | FB_SA_SIGINFO;
    if (in_addr && (next.flags & ~supported))
        return "sigaction: requested signal action flags are not modeled";
    clear_bit(next.mask, SIGKILL_NUM);
    clear_bit(next.mask, SIGSTOP_NUM);
    sig_entry old;
    change_action((unsigned)sig, in_addr ? &next : NULL, 0, &old);
    *result = out_addr && !sigaction_write(out_addr, old) ? -RL_ORBIS_EFAULT : 0;
    return NULL;
}

uint64_t h_sigaction(rl_orbis_call *k)
{
    int32_t sig = (int32_t)k->a[0];
    if (!sig_valid(sig))
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    sig_entry next = { 0 };
    if (k->a[1]) {
        if (sig == SIGKILL_NUM || sig == SIGSTOP_NUM)
            return rl_orbis_fail(RL_ORBIS_EINVAL);
        if (!sigaction_read(k->a[1], &next))
            return rl_orbis_fail(RL_ORBIS_EFAULT);
    }
    sig_entry old;
    if (!change_action((unsigned)sig, k->a[1] ? &next : NULL, k->a[2], &old))
        return rl_orbis_fail(RL_ORBIS_EFAULT);
    return 0;
}

uint64_t h_signal(rl_orbis_call *k)
{
    int32_t sig = (int32_t)k->a[0];
    if (!sig_valid(sig) || sig == SIGKILL_NUM || sig == SIGSTOP_NUM)
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    const sig_entry next = { .handler = k->a[1], .flags = FB_SA_RESTART };
    sig_entry old;
    change_action((unsigned)sig, &next, 0, &old);
    return old.handler;
}

uint64_t h_raise(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    int32_t sig = (int32_t)k->a[0];
    if (!sig_valid(sig))
        return rl_orbis_fail(RL_ORBIS_EINVAL);
    if (!t)
        return rl_orbis_fail(RL_ORBIS_ESRCH);
    (void)rl_orbis_signal_post(t, sig, false);
    rl_orbis_signals_deliver(k->c);
    if (rl_orbis_pending(k->c))
        k->leave = true;
    return 0;
}

bool rl_orbis_exited(int *status)
{
    const bool exited = atomic_load_explicit(&g_exited, memory_order_acquire);
    if (status)
        *status = atomic_load_explicit(&g_exit_status, memory_order_relaxed);
    return exited;
}

void rl_orbis_exit_reset(void)
{
    rl_mutex_lock(&g_sig_lock);
    memset(g_process_pending, 0, sizeof g_process_pending);
    g_timer_pending = 0;
    rl_mutex_unlock(&g_sig_lock);
    atomic_store_explicit(&g_exit_status, 0, memory_order_relaxed);
    atomic_store_explicit(&g_exited, false, memory_order_release);
}

void rl_orbis_exit(int status)
{
    rl_orbis_thread_dtor_not_run();
    rl_orbis_queue_shutdown();
    rl_present_finish_capture();
    rl_orbis_wave_exit();
    atomic_store_explicit(&g_exit_status, status, memory_order_relaxed);
    atomic_store_explicit(&g_exited, true, memory_order_release);
    rl_orbis_wake_event();
    rl_process_exit((uint32_t)status);
}

uint64_t h__exit(rl_orbis_call *k)
{
    rl_orbis_exit((int)k->a[0]);
    (void)rl_pend_exit_process(k->c, (uint32_t)k->a[0]);
    k->leave = true;
    return 0;
}
