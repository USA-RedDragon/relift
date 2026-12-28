/**
 * @file signal.c
 * @brief Signals for one thread: dispositions, the blocked set, queued
 * signals and their delivery after a system call, on the guest stack with
 * the frame the arm64 kernel builds (siginfo, ucontext, and the floating
 * point context in its reserved area), and rt_sigreturn done natively when
 * the handler returns to its restorer.
 *
 * A signal comes from kill, tkill or tgkill on the process, or from a write
 * to a closed pipe. One sent to the process while every thread blocks it
 * waits in the process's own queue, where any thread that unblocks it or
 * takes it (rt_sigtimedwait, a signalfd read) finds it. A fault in guest code (a bad address, an undefined
 * instruction) is not delivered to the guest's handlers: it stops the
 * program with a report. The pc in the context a handler sees is the one
 * after the svc that delivered it, and a handler that changes it continues
 * there when it returns.
 */
#include "arch.h"
#include "compat.h"
#include "hostio.h"
#include "gorder.h"
#include "linux_priv.h"

#include <string.h>

static uint64_t bit(int sig) { return 1ull << (sig - 1); }

/** @brief Signals sent to the process that every thread blocked, by number; g_shared_lock guards them and the dispositions. */
static lx_pending_sig g_shared[L_NSIG + 1];
static lx_mutex g_shared_lock = LX_MUTEX_INIT;
/** @brief How many signals were made pending, for lx_signal_seq. */
static uint64_t g_seq;

uint64_t lx_signal_seq(void) { return __atomic_load_n(&g_seq, __ATOMIC_ACQUIRE); }

static void posted(void) { __atomic_add_fetch(&g_seq, 1, __ATOMIC_ACQ_REL); }

static bool shared_queued(int s) { return __atomic_load_n(&g_shared[s].queued, __ATOMIC_ACQUIRE); }

/** @brief Queues sig on the process and wakes every thread (with lx_big held). */
static void post_shared(int sig, int32_t code, int32_t pid, uint32_t uid)
{
    lx_mutex_lock(&g_shared_lock);
    g_shared[sig] = (lx_pending_sig){ .code = code, .pid = pid, .uid = uid, .queued = false };
    __atomic_store_n(&g_shared[sig].queued, true, __ATOMIC_RELEASE);
    lx_mutex_unlock(&g_shared_lock);
    posted();
    for (lx_thread *t = lx.threads; t; t = t->next)
        if (t->waker) {
            rl_preempt_request(t->rt->ctx);
            hio_waker_kick(t->waker);
        }
}

/** @brief Takes the process's queued sig into *p: false when another thread took it first. */
static bool take_shared(int sig, lx_pending_sig *p)
{
    lx_mutex_lock(&g_shared_lock);
    bool had = g_shared[sig].queued;
    if (had) {
        *p = g_shared[sig];
        g_shared[sig].queued = false;
    }
    lx_mutex_unlock(&g_shared_lock);
    return had;
}

void lx_signal_fork_child(void)
{
    static const lx_mutex fresh = LX_MUTEX_INIT;
    g_shared_lock = fresh;
    memset(g_shared, 0, sizeof g_shared);
}

static uint64_t unblockable(void) { return bit(L_SIGKILL) | bit(L_SIGSTOP); }

void lx_signal_init(void)
{
    memset(lx.sig, 0, sizeof lx.sig);
    memset(g_shared, 0, sizeof g_shared);
}

static void raise_on(lx_thread *t, int sig, int32_t code)
{
    t->pending[sig] = (lx_pending_sig){ .code = code, .pid = lx.pid, .uid = hio_uid(), .queued = false };
    __atomic_store_n(&t->pending[sig].queued, true, __ATOMIC_RELEASE);
    posted();
    if (t != lx_cur()) {
        rl_preempt_request(t->rt->ctx);
        lx_thread_kick(t);
    }
}

void lx_pending_siginfo(const lx_pending_sig *p, int sig, uint8_t info[L_SIGINFO_BYTES])
{
    if (p->full) {
        memcpy(info, p->info, L_SIGINFO_BYTES);
        uint32_t s = lx_g32((uint32_t)sig);
        memcpy(info, &s, 4);
        return;
    }
    memset(info, 0, L_SIGINFO_BYTES);
    int32_t head[3] = { sig, 0, p->code };
    lx_fill_siginfo(info, head, (uint32_t)p->pid, p->uid);
}

static void post_full(int sig, lx_thread *t, const lx_pending_sig *q)
{
    lx_mutex_lock(&lx_big);
    lx_thread *pick = t;
    if (!pick)
        for (lx_thread *x = lx.threads; x; x = x->next)
            if (!(x->blocked & bit(sig))) {
                pick = x;
                break;
            }
    lx_thread *any = lx.threads;
    if (pick) {
        pick->pending[sig] = *q;
        pick->pending[sig].queued = false;
        __atomic_store_n(&pick->pending[sig].queued, true, __ATOMIC_RELEASE);
        posted();
    } else {
        lx_mutex_lock(&g_shared_lock);
        g_shared[sig] = *q;
        g_shared[sig].queued = false;
        __atomic_store_n(&g_shared[sig].queued, true, __ATOMIC_RELEASE);
        lx_mutex_unlock(&g_shared_lock);
        posted();
        for (lx_thread *x = lx.threads; x; x = x->next)
            if (x->waker) {
                rl_preempt_request(x->rt->ctx);
                hio_waker_kick(x->waker);
            }
    }
    lx_mutex_unlock(&lx_big);
    if (pick) {
        rl_preempt_request(pick->rt->ctx);
        lx_thread_kick(pick);
    } else if (any) {
        lx_thread_kick(any);
    }
}

void lx_signal_post_info(lx_thread *t, int sig, const uint8_t info[L_SIGINFO_BYTES])
{
    if (sig < 1 || sig > L_NSIG)
        return;
    lx_pending_sig q = { .full = true };
    memcpy(q.info, info, L_SIGINFO_BYTES);
    uint32_t w[3], pu[2];
    memcpy(w, info, 12);
    memcpy(pu, info + lx_siginfo_union_offset(), 8);
    q.code = (int32_t)lx_g32(w[2]);
    q.pid = (int32_t)lx_g32(pu[0]);
    q.uid = lx_g32(pu[1]);
    post_full(sig, t, &q);
}

void lx_signal_post(int sig, int32_t code, int32_t pid, uint32_t uid)
{
    if (sig < 1 || sig > L_NSIG)
        return;
    lx_mutex_lock(&lx_big);
    lx_thread *pick = NULL;
    for (lx_thread *t = lx.threads; t; t = t->next)
        if (!(t->blocked & bit(sig))) {
            pick = t;
            break;
        }
    lx_thread *any = lx.threads;
    if (pick) {
        pick->pending[sig] = (lx_pending_sig){ .code = code, .pid = pid, .uid = uid, .queued = false };
        __atomic_store_n(&pick->pending[sig].queued, true, __ATOMIC_RELEASE);
        posted();
    } else {
        post_shared(sig, code, pid, uid);
    }
    lx_mutex_unlock(&lx_big);
    if (pick) {
        rl_preempt_request(pick->rt->ctx);
        lx_thread_kick(pick);
    } else if (any) {
        lx_thread_kick(any);
    }
}

void lx_signal_raise(int sig, int32_t code)
{
    if (sig < 1 || sig > L_NSIG)
        return;
    raise_on(lx_cur(), sig, code);
}

/** @brief The thread a signal sent to the process goes to: this one unless it blocks the signal, then the first that does not. */
static lx_thread *receiver(int sig)
{
    lx_thread *me = lx_cur();
    if (!(me->blocked & (1ull << (sig - 1))))
        return me;
    lx_mutex_lock(&lx_big);
    lx_thread *pick = me;
    for (lx_thread *t = lx.threads; t; t = t->next)
        if (!(t->blocked & (1ull << (sig - 1)))) {
            pick = t;
            break;
        }
    lx_mutex_unlock(&lx_big);
    return pick;
}

static bool default_ignores(int sig)
{
    return sig == L_SIGCHLD || sig == L_SIGURG || sig == L_SIGWINCH || sig == L_SIGCONT || sig == L_SIGSTOP || sig == L_SIGTSTP || sig == L_SIGTTIN ||
           sig == L_SIGTTOU;
}

static bool default_ignores(int sig);

static bool queued_for(const lx_thread *t, int s)
{
    return __atomic_load_n(&t->pending[s].queued, __ATOMIC_ACQUIRE) || shared_queued(s);
}

bool lx_signal_queued_for(const lx_thread *t, int sig) { return sig >= 1 && sig <= L_NSIG && queued_for(t, sig); }

static int next_pending(void)
{
    lx_thread *t = lx_cur();
    uint64_t mask = t->blocked & ~unblockable();
    for (int s = 1; s <= L_NSIG; s++)
        if (queued_for(t, s) && !(mask & bit(s)))
            return s;
    return 0;
}

static lx_sigaction disposition(int sig, bool consume)
{
    lx_mutex_lock(&g_shared_lock);
    lx_sigaction act = lx.sig[sig];
    if (consume && (act.flags & L_SA_RESETHAND) && act.handler != L_SIG_DFL && act.handler != L_SIG_IGN)
        lx.sig[sig] = (lx_sigaction){ 0 };
    lx_mutex_unlock(&g_shared_lock);
    return act;
}

static bool does_something(int sig, lx_sigaction act)
{
    return !(act.handler == L_SIG_IGN || (act.handler == L_SIG_DFL && default_ignores(sig)));
}

bool lx_signal_ready(void)
{
    lx_thread *t = lx_cur();
    uint64_t mask = t->blocked & ~unblockable();
    for (int s = 1; s <= L_NSIG; s++)
        if (queued_for(t, s) && !(mask & bit(s)) && does_something(s, disposition(s, false)))
            return true;
    return false;
}

static int take_pending(uint64_t mask, lx_pending_sig *out);

int lx_signal_take(uint64_t mask, int32_t head[3], int32_t *pid, uint32_t *uid)
{
    lx_pending_sig p;
    int sig = take_pending(mask, &p);
    if (!sig)
        return 0;
    head[0] = sig;
    head[1] = 0;
    head[2] = p.code;
    *pid = p.pid;
    *uid = p.uid;
    return sig;
}

int lx_signal_take_info(uint64_t mask, uint8_t info[L_SIGINFO_BYTES])
{
    lx_pending_sig p;
    int sig = take_pending(mask, &p);
    if (sig)
        lx_pending_siginfo(&p, sig, info);
    return sig;
}

static int take_pending(uint64_t mask, lx_pending_sig *out)
{
    lx_thread *t = lx_cur();
    mask &= ~unblockable();
    lx_pending_sig p;
    int sig = 0;
    for (int s = 1; s <= L_NSIG && !sig; s++)
        if ((mask & bit(s)) && __atomic_load_n(&t->pending[s].queued, __ATOMIC_ACQUIRE)) {
            p = t->pending[s];
            __atomic_store_n(&t->pending[s].queued, false, __ATOMIC_RELEASE);
            sig = s;
        }
    for (int s = 1; s <= L_NSIG && !sig; s++)
        if ((mask & bit(s)) && shared_queued(s) && take_shared(s, &p))
            sig = s;
    if (sig)
        *out = p;
    return sig;
}

bool lx_signal_pending_in(uint64_t mask)
{
    lx_thread *t = lx_cur();
    mask &= ~unblockable();
    for (int s = 1; s <= L_NSIG; s++)
        if ((mask & bit(s)) && queued_for(t, s))
            return true;
    return false;
}

int64_t lx_signal_wait_in(uint64_t mask, int64_t timeout_ns)
{
    lx_thread *t = lx_cur();
    int64_t end = timeout_ns < 0 ? 0 : (int64_t)rl_clock_ns() + timeout_ns;
    for (;;) {
        if (lx_signal_pending_in(mask))
            return 1;
        if (lx_signal_ready())
            return -L_EINTR;
        int64_t left = -1;
        if (timeout_ns >= 0) {
            left = end - (int64_t)rl_clock_ns();
            if (left <= 0)
                return 0;
        }
        if (hio_wait(-1, 0, left, t->waker) == -L_EINTR)
            hio_waker_clear(t->waker);
    }
}

int lx_signal_peek(uint64_t *flags)
{
    lx_thread *t = lx_cur();
    uint64_t mask = t->blocked & ~unblockable();
    for (int s = 1; s <= L_NSIG; s++)
        if (queued_for(t, s) && !(mask & bit(s))) {
            lx_sigaction act = disposition(s, false);
            if (!does_something(s, act))
                continue;
            if (act.handler == L_SIG_DFL)
                return 0;
            *flags = act.flags;
            return 1;
        }
    return 0;
}

static int take(int sig, lx_pending_sig *p, bool *ignored, rl_ctx *c, lx_sigaction *action);
static int lx_signal_deliver_from(rl_ctx *c, uint8_t *mem);

static int run_handler(rl_ctx *c, uint8_t *mem, int sig, const lx_pending_sig *p, lx_sigaction act)
{
    uint64_t sp;
    bool on_alt = false;
    if ((act.flags & L_SA_ONSTACK) && lx_cur()->altstack_size && !lx_cur()->on_altstack) {
        sp = lx_cur()->altstack_sp + lx_cur()->altstack_size;
        on_alt = true;
    } else {
        sp = lx_arch_sp(c);
    }
    uint64_t frame = lx_arch_frame_place(sp);
    if (!lx_ok(frame, lx_arch_frame_bytes(), RL_VM_W))
        return rl_guest_fatal(c, "signal", "no room on the stack to deliver signal %d (sp 0x%llx)", sig, (unsigned long long)sp);
    const uint64_t bias = lx_cur()->resume_bias;
    const uint64_t resume = lx_arch_pc(c) + bias;
    if (lx_arch_frame_build(c, mem, frame, sig, p, &act, resume) != 0)
        return rl_guest_fatal(c, "signal", "signal %d cannot be delivered: the handler has no return trampoline", sig);

    uint64_t old_blocked = lx_cur()->blocked;
    bool old_on_alt = lx_cur()->on_altstack;
    lx_cur()->blocked |= act.mask;
    if (!(act.flags & L_SA_NODEFER))
        lx_cur()->blocked |= bit(sig);
    lx_cur()->blocked &= ~unblockable();
    if (on_alt)
        lx_cur()->on_altstack = true;

    int rc = RL_OK;
    for (int more = next_pending(); more; more = next_pending()) {
        lx_pending_sig q;
        bool ignored;
        lx_sigaction selected;
        if (take(more, &q, &ignored, c, &selected) == RL_PENDING)
            return RL_PENDING;
        if (ignored)
            continue;
        rc = run_handler(c, mem, more, &q, selected);
        break;
    }
    if (rc != RL_OK)
        return rc;
    lx_cur()->handlers++;
    rc = lx_arch_call_guest(c, mem, act.handler);
    lx_cur()->handlers--;
    if (rc != RL_OK)
        return rc;

    uint64_t mask;
    uint64_t new_pc = lx_arch_frame_restore(c, mem, frame, &mask);
    lx_cur()->blocked = mask & ~unblockable();
    lx_cur()->on_altstack = old_on_alt;
    (void)old_blocked;
    if (new_pc != resume && !lx_arch_trampoline()) {
        rl_guest_fatal(c, "signal",
                       "a signal handler changed the pc to 0x%llx, which a build with direct returns does not take: "
                       "rebuild with emit.trampoline = true",
                       (unsigned long long)new_pc);
        return RL_PENDING;
    }
    if (new_pc != resume) {
        lx_arch_redirect(c, resume - bias);
        rl_ctx_common *k = rl_common(c);
        k->pend.pc = new_pc;
        k->pend.sp = RL_SP_NONE;
        k->pend.kind = RL_PEND_REDIRECT;
        k->pend.code = 0;
        return RL_PENDING;
    }
    return RL_OK;
}

int64_t lx_sigreturn(rl_ctx *c)
{
    if (lx_cur()->handlers == 0)
        return -L_ENOSYS;
    rl_common(c)->pend.kind = RL_PEND_RETURN;
    return LX_PENDING;
}

/**
 * @brief Takes signal sig off the queue. Sets *ignored when its disposition
 * discards it; returns RL_PENDING when the default action ends the process.
 */
static int take(int sig, lx_pending_sig *p, bool *ignored, rl_ctx *c, lx_sigaction *action)
{
    *ignored = false;
    if (__atomic_load_n(&lx_cur()->pending[sig].queued, __ATOMIC_ACQUIRE)) {
        *p = lx_cur()->pending[sig];
        lx_cur()->pending[sig].queued = false;
    } else if (!take_shared(sig, p)) {
        *ignored = true;
        return RL_OK;
    }
    lx_sigaction act = *action = disposition(sig, true);
    if (act.handler == L_SIG_IGN || (act.handler == L_SIG_DFL && default_ignores(sig))) {
        if (act.handler == L_SIG_DFL && (sig == L_SIGSTOP || sig == L_SIGTSTP || sig == L_SIGTTIN || sig == L_SIGTTOU))
            rl_report_unknown(0x4c58535400ull | (uint64_t)sig, "linux", "signal %d would stop the process; it keeps running", sig);
        *ignored = true;
        return RL_OK;
    }
    if (act.handler == L_SIG_DFL) {
        lx.death_signal = sig;
        rl_pend_exit_process(c, 128u + (uint32_t)sig);
        return RL_PENDING;
    }
    return RL_OK;
}

/**
 * @brief Delivers the queued signals. As the kernel does, the frame of the
 * next deliverable signal is built before the handler of the one before it
 * has run its first instruction, so with two pending the handler of the
 * second runs first (run_handler nests).
 */
int lx_signal_deliver(rl_ctx *c, uint8_t *mem)
{
    lx_cur()->resume_bias = lx_arch_trap_bias();
    return lx_signal_deliver_from(c, mem);
}

static int lx_signal_deliver_from(rl_ctx *c, uint8_t *mem)
{
    for (int sig = next_pending(); sig; sig = next_pending()) {
        lx_pending_sig p;
        bool ignored;
        lx_sigaction selected;
        if (take(sig, &p, &ignored, c, &selected) == RL_PENDING)
            return RL_PENDING;
        if (ignored)
            continue;
        int rc = run_handler(c, mem, sig, &p, selected);
        if (rc != RL_OK)
            return rc;
    }
    return RL_OK;
}

int64_t lx_sigaction_swap(int sig, const lx_sigaction *n, lx_sigaction *old)
{
    if (sig < 1 || sig > L_NSIG)
        return -L_EINVAL;
    if (n && (sig == L_SIGKILL || sig == L_SIGSTOP))
        return -L_EINVAL;
    lx_mutex_lock(&g_shared_lock);
    if (old)
        *old = lx.sig[sig];
    if (!n) {
        lx_mutex_unlock(&g_shared_lock);
        return 0;
    }
    lx_sigaction v = *n;
    v.mask &= ~unblockable();
    lx.sig[sig] = v;
    lx_mutex_unlock(&g_shared_lock);
    if (v.handler == L_SIG_IGN || (v.handler == L_SIG_DFL && default_ignores(sig))) {
        lx_cur()->pending[sig].queued = false;
        lx_pending_sig gone;
        take_shared(sig, &gone);
    }
    return 0;
}

static int64_t sys_rt_sigaction(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int sig = (int)a[0];
    if (a[3] != L_SIGSET_BYTES || sig < 1 || sig > L_NSIG)
        return -L_EINVAL;
    if (a[1] && (sig == L_SIGKILL || sig == L_SIGSTOP))
        return -L_EINVAL;
    lx_sigaction old = disposition(sig, false), n;
    if (a[1]) {
        uint64_t k[4];
        if (!lx_get_sigaction(a[1], k))
            return -L_EFAULT;
        n = (lx_sigaction){ .handler = k[0], .flags = k[1], .restorer = k[2], .mask = k[3] };
    }
    if (a[2]) {
        uint64_t o[4] = { old.handler, old.flags, old.restorer, old.mask };
        if (!lx_put_sigaction(a[2], o))
            return -L_EFAULT;
    }
    return a[1] ? lx_sigaction_swap(sig, &n, NULL) : 0;
}

static int64_t sys_rt_sigprocmask(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[3] != L_SIGSET_BYTES)
        return -L_EINVAL;
    uint64_t old = lx_cur()->blocked;
    if (a[1]) {
        uint64_t set;
        if (!lx_get_sigset(a[1], &set))
            return -L_EFAULT;
        switch ((uint32_t)a[0]) {
        case L_SIG_BLOCK:
            lx_cur()->blocked |= set;
            break;
        case L_SIG_UNBLOCK:
            lx_cur()->blocked &= ~set;
            break;
        case L_SIG_SETMASK:
            lx_cur()->blocked = set;
            break;
        default:
            return -L_EINVAL;
        }
        lx_cur()->blocked &= ~unblockable();
    }
    if (a[2] && !lx_put_sigset(a[2], old))
        return -L_EFAULT;
    return 0;
}

uint64_t lx_signal_pending_set(void)
{
    uint64_t set = 0;
    for (int s = 1; s <= L_NSIG; s++)
        if (queued_for(lx_cur(), s) && (lx_cur()->blocked & bit(s)))
            set |= bit(s);
    return set;
}

void lx_signal_set_blocked(uint64_t set) { lx_cur()->blocked = set & ~unblockable(); }

static int64_t sys_rt_sigpending(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[1] != L_SIGSET_BYTES)
        return -L_EINVAL;
    return lx_put_sigset(a[0], lx_signal_pending_set()) ? 0 : -L_EFAULT;
}

int64_t lx_signal_set_stack(uint64_t sp, int32_t flags, uint64_t size, uint64_t minimum)
{
    if (lx_cur()->on_altstack)
        return -L_EPERM;
    if (flags & ~L_SS_DISABLE)
        return -L_EINVAL;
    if (flags & L_SS_DISABLE) {
        lx_cur()->altstack_sp = 0;
        lx_cur()->altstack_size = 0;
    } else {
        if (size < minimum)
            return -L_ENOMEM;
        lx_cur()->altstack_sp = sp;
        lx_cur()->altstack_size = size;
    }
    return 0;
}

static int64_t sys_sigaltstack(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[1]) {
        int32_t flags = lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE);
        if (!lx_put_stack_t(a[1], lx_cur()->altstack_sp, flags, lx_cur()->altstack_size))
            return -L_EFAULT;
    }
    if (a[0]) {
        uint64_t sp, size;
        int32_t flags;
        if (!lx_get_stack_t(a[0], &sp, &flags, &size))
            return -L_EFAULT;
        return lx_signal_set_stack(sp, flags, size, L_MINSIGSTKSZ);
    }
    return 0;
}

static int64_t send_to(lx_thread *t, int sig, int32_t code)
{
    if (sig < 0 || sig > L_NSIG)
        return -L_EINVAL;
    if (sig)
        raise_on(t, sig, code);
    return 0;
}

lx_thread *lx_signal_find_thread(int32_t tid)
{
    lx_thread *found = NULL;
    lx_mutex_lock(&lx_big);
    for (lx_thread *t = lx.threads; t; t = t->next)
        if (t->tid == tid)
            found = t;
    lx_mutex_unlock(&lx_big);
    return found;
}

static int64_t sys_kill(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t pid = (int32_t)a[0];
    int sig = (int)a[1];
    if (sig < 0 || sig > L_NSIG)
        return -L_EINVAL;
    if (pid != lx.pid && pid != -1)
        return hio_kill(pid, sig);
    if (!sig)
        return 0;
    lx_thread *t = receiver(sig);
    if (!(t->blocked & bit(sig)))
        return send_to(t, sig, L_SI_USER);
    lx_mutex_lock(&lx_big);
    post_shared(sig, L_SI_USER, lx.pid, hio_uid());
    lx_mutex_unlock(&lx_big);
    lx_thread_kick(lx_cur());
    return 0;
}

static int64_t sys_tkill(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((int32_t)a[0] <= 0)
        return -L_EINVAL;
    lx_thread *t = lx_signal_find_thread((int32_t)a[0]);
    return t ? send_to(t, (int)a[1], L_SI_TKILL) : -L_ESRCH;
}

static int64_t sys_tgkill(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((int32_t)a[0] <= 0 || (int32_t)a[1] <= 0)
        return -L_EINVAL;
    if ((int32_t)a[0] != lx.pid)
        return -L_ESRCH;
    lx_thread *t = lx_signal_find_thread((int32_t)a[1]);
    return t ? send_to(t, (int)a[2], L_SI_TKILL) : -L_ESRCH;
}

static int64_t sys_rt_sigtimedwait(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[3] != L_SIGSET_BYTES)
        return -L_EINVAL;
    uint64_t set;
    if (!lx_get_sigset(a[0], &set))
        return -L_EFAULT;
    int64_t timeout = -1;
    if (a[2]) {
        l_timespec ts;
        if (!lx_get_timespec(a[2], &ts))
            return -L_EFAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
            return -L_EINVAL;
        timeout = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : ts.sec * 1000000000ll + ts.nsec;
    }
    for (;;) {
        uint8_t info[L_SIGINFO_BYTES];
        int s = lx_signal_take_info(set, info);
        if (s) {
            if (a[1] && !lx_put(a[1], info, sizeof info))
                return -L_EFAULT;
            return s;
        }
        int64_t w = lx_signal_wait_in(set, timeout);
        if (w == 0)
            return -L_EAGAIN;
        if (w < 0)
            return -L_EINTR;
    }
}

static int64_t sys_rt_sigsuspend(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    if (a[1] != L_SIGSET_BYTES)
        return -L_EINVAL;
    uint64_t set;
    if (!lx_get_sigset(a[0], &set))
        return -L_EFAULT;
    return lx_sigsuspend_mask(c, mem, set);
}

int64_t lx_sigsuspend_mask(rl_ctx *c, uint8_t *mem, uint64_t set)
{
    uint64_t old = lx_cur()->blocked;
    lx_cur()->blocked = set & ~unblockable();
    while (lx_wait(-1, 0, -1) != -L_EINTR) {
    }
    int rc = lx_signal_deliver(c, mem);
    lx_cur()->blocked = old;
    if (rc != RL_OK)
        return LX_PENDING;
    return -L_EINTR;
}

lx_sys_fn *lx_signal_call(uint32_t nr)
{
    /* coverage:region linux/syscalls-arm64 */
    switch (nr) {
    case NR_rt_sigaction: return sys_rt_sigaction;
    case NR_rt_sigprocmask: return sys_rt_sigprocmask;
    case NR_rt_sigpending: return sys_rt_sigpending;
    case NR_rt_sigtimedwait: return sys_rt_sigtimedwait;
    case NR_rt_sigsuspend: return sys_rt_sigsuspend;
    case NR_sigaltstack: return sys_sigaltstack;
    case NR_kill: return sys_kill;
    case NR_tkill: return sys_tkill;
    case NR_tgkill: return sys_tgkill;
    default: return NULL;
    }
    /* coverage:end */
}

int lx_safepoint(rl_ctx *c, uint8_t *mem)
{
    if (!lx_signal_ready())
        return RL_OK;
    lx_cur()->resume_bias = 0;
    return lx_signal_deliver_from(c, mem);
}
