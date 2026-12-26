#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"

#define MAC_SIGINFO_BYTES 104u
#define MAC_UCONTEXT_BYTES 56u
#define MAC_REDZONE 128u
#if defined(RL_MAC_X64)
#define MAC_MCONTEXT_AVX_BYTES 1032u
#else
#define MAC_MCONTEXT_BYTES 816u
#define MAC_SIGFRAME_BYTES (MAC_SIGINFO_BYTES + MAC_UCONTEXT_BYTES + MAC_MCONTEXT_BYTES)
#endif

#include <string.h>
enum {
    NSIG_MAC = 32,
    D_S_ILL = 4,
    D_S_TRAP = 5,
    D_S_KILL = 9,
    D_S_STOP = 17,
    D_S_TSTP = 18,
    D_S_CONT = 19,
    D_S_CHLD = 20,
    D_S_TTIN = 21,
    D_S_TTOU = 22,
    D_SA_ONSTACK = 0x1,
    D_SA_RESTART = 0x2,
    D_SA_DISABLE = 0x4,
    D_SA_RESETHAND = 0x4,
    D_SA_NOCLDSTOP = 0x8,
    D_SA_NODEFER = 0x10,
    D_SA_NOCLDWAIT = 0x20,
    D_SA_SIGINFO = 0x40,
    D_SA_USERSPACE_MASK = 0x7f,
    D_SS_ONSTACK = 0x1,
    D_OLDMINSIGSTKSZ = 8 * 1024,
    D_UC_TRAD = 1,
    D_UC_FLAVOR = 30,
    D_E_PERM = 1,
    D_E_SRCH = 3,
    D_E_INTR = 4,
    D_E_NOMEM = 12,
    D_E_FAULT = 14,
    D_E_INVAL = 22,
    D_E_NOSYS = 78,
};

enum { P_KILL = 1, P_CORE = 2, P_IGNORE = 4, P_STOP = 8, P_CONT = 16 };
static const uint8_t g_prop[NSIG_MAC] = {
    0,
    P_KILL,
    P_KILL,
    P_KILL | P_CORE,
    P_KILL | P_CORE,
    P_KILL | P_CORE,
    P_KILL | P_CORE,
    P_KILL | P_CORE,
    P_KILL | P_CORE,
    P_KILL,
    P_KILL | P_CORE,
    P_KILL | P_CORE,
    P_KILL | P_CORE,
    P_KILL,
    P_KILL,
    P_KILL,
    P_IGNORE,
    P_STOP,
    P_STOP,
    P_IGNORE | P_CONT,
    P_IGNORE,
    P_STOP,
    P_STOP,
    P_IGNORE,
    P_KILL,
    P_KILL,
    P_KILL,
    P_KILL,
    P_IGNORE,
    P_IGNORE,
    P_KILL,
    P_KILL,
};

static uint32_t bit(int sig) { return 1u << (sig - 1); }

#define CANTMASK ((1u << (D_S_KILL - 1)) | (1u << (D_S_STOP - 1)))

static struct {
    bool init;
    uint64_t handler[NSIG_MAC], tramp[NSIG_MAC];
    uint32_t catchmask[NSIG_MAC];
    uint32_t siginfo, sigintr, sigonstack, sigreset, signodefer;
    uint32_t ignore, catch_;
    bool nocldstop, nocldwait;

    int32_t info_pid, info_status, info_code;
    uint32_t info_uid;

    uint32_t list, suspend_mask;
    bool suspended;

    uint64_t ss_sp, ss_size;
    uint32_t ss_flags;
    bool altstack;
} S;

static bool g_ready;

static void ready_update(void) { g_ready = (S.list & ~mac.signal_mask) != 0; }

void mac_signal_restore_mask(uint32_t mask)
{
    mac.signal_mask = mask & ~CANTMASK;
    ready_update();
}

static void signal_init(void)
{
    if (S.init)
        return;
    S.init = true;
    for (int i = 1; i < NSIG_MAC; i++)
        if ((g_prop[i] & P_IGNORE) && i != D_S_CONT)
            S.ignore |= bit(i);
    S.ss_flags = D_SA_DISABLE;
}

void mac_signal_reset(void)
{
    mac_timer_reset(NULL);
    memset(&S, 0, sizeof S);
    mac.signal_mask = 0;
    mac_set_alt_stack(false);
    mac_sigframe_clear();
    signal_init();
    ready_update();
}
static void signal_post(int sig, int32_t pid, uint32_t uid)
{
    signal_init();
    mac_kevent_signal(sig);
    uint32_t m = bit(sig);
    if (S.ignore & m)
        return;
    if (g_prop[sig] & P_CONT)
        S.list &= ~(bit(D_S_STOP) | bit(D_S_TSTP) | bit(D_S_TTIN) | bit(D_S_TTOU));
    if (g_prop[sig] & P_STOP)
        S.list &= ~bit(D_S_CONT);
    if (!(mac.signal_mask & m) && (S.catch_ & m) && sig != D_S_CHLD) {
        S.info_pid = pid;
        S.info_status = sig << 8;
        S.info_uid = uid;
        S.info_code = 0;
    }
    S.list |= m;
    ready_update();
}

static void mac_signal_post(int sig, int32_t pid, uint32_t uid)
{
    if (sig <= 0 || sig >= NSIG_MAC)
        return;
    signal_post(sig, pid, uid);
    if (g_ready)
        mac_timer_kick();
}

static void drain_timer(void)
{
    uint32_t expired = mac_timer_take();
    while (expired) {
        int sig = __builtin_ctz(expired);
        expired &= expired - 1;
        signal_post(sig, 0, 0);
    }
}

bool mac_signal_ready(void)
{
    drain_timer();
    return g_ready;
}

int32_t mac_signal_sleep_until(uint64_t abs)
{
    for (;;) {
        uint32_t seen = mac_timer_kicks();
        drain_timer();
        if (g_ready)
            return 14;
        uint64_t now = mac_abs_now();
        if (abs && now >= abs)
            return 0;
        uint64_t ns = abs ? mac_abs_to_ns(abs - now) : UINT64_MAX;
        mac_timer_nap(ns ? ns : 1, seen);
    }
}

static uint32_t my_uid(void)
{
    mh_identity id;
    return mh_ids(&id) == 0 ? id.ruid : 0;
}

static int redirect(rl_ctx *c, uint64_t pc)
{
    rl_ctx_common *k = rl_common(c);
    k->pend.pc = pc;
    k->pend.sp = RL_SP_NONE;
    k->pend.kind = RL_PEND_REDIRECT;
    k->pend.code = 0;
    return RL_PENDING;
}

static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static uint64_t rd64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static void fill_siginfo(uint8_t si[MAC_SIGINFO_BYTES], int sig, int32_t code, int32_t pid, uint32_t uid,
                         int32_t status, uint64_t addr)
{
    memset(si, 0, MAC_SIGINFO_BYTES);
    wr32(si, (uint32_t)sig);
    wr32(si + 8, (uint32_t)code);
    wr32(si + 12, (uint32_t)pid);
    wr32(si + 16, uid);
    wr32(si + 20, (uint32_t)status);
    wr64(si + 24, addr);
}

static void fill_ucontext(uint8_t uc[MAC_UCONTEXT_BYTES], uint32_t onstack, uint32_t mask, uint64_t ss_sp,
                          uint64_t ss_size, uint64_t mcsize, uint64_t mctx)
{
    memset(uc, 0, MAC_UCONTEXT_BYTES);
    wr32(uc, onstack);
    wr32(uc + 4, mask);
    wr64(uc + 8, ss_sp);
    wr64(uc + 16, ss_size);
    wr32(uc + 24, onstack ? D_SS_ONSTACK : 0);
    wr64(uc + 40, mcsize);
    wr64(uc + 48, mctx);
}

typedef struct sendsig_args {
    uint64_t catcher, tramp;
    int sig;
    uint32_t mask;
    uint32_t infostyle;
    int32_t code, pid, status;
    uint32_t uid;
    bool onstack_sig;
    const mac_fault *fault;
} sendsig_args;

static uint64_t frame_stack(const sendsig_args *g, uint64_t sp, uint64_t *size)
{
    *size = 0;
    if (S.altstack && !(mac_on_alt_stack()) && g->onstack_sig) {
        *size = S.ss_size;
        mac_set_alt_stack(true);
        return S.ss_sp + S.ss_size;
    }
    return sp;
}
#if !defined(RL_MAC_X64)

#define MAC_ESR_SVC80 0x56000080u

#define MAC_CPSR_USER 0x1000u

#define MAC_TS_FLAGS_NO_PTRAUTH 1u

static void mac_mcontext_get(const rl_ctx *c, uint64_t pc, uint8_t m[MAC_MCONTEXT_BYTES], const mac_fault *f)
{
    memset(m, 0, MAC_MCONTEXT_BYTES);
    wr32(m + 8, f ? f->esr : MAC_ESR_SVC80);
    if (f)
        wr64(m, f->fault_addr);
    uint8_t *ss = m + 16;
    memcpy(ss, c->x, 31 * 8);
    wr64(ss + 31 * 8, c->sp);
    wr64(ss + 32 * 8, pc);
    uint32_t cpsr = (uint32_t)(c->nzcv[0] & 1) << 31 | (uint32_t)(c->nzcv[1] & 1) << 30 |
                    (uint32_t)(c->nzcv[2] & 1) << 29 | (uint32_t)(c->nzcv[3] & 1) << 28 | MAC_CPSR_USER;
    wr32(ss + 33 * 8, cpsr);
    wr32(ss + 33 * 8 + 4, MAC_TS_FLAGS_NO_PTRAUTH);
    uint8_t *ns = m + 288;
    memcpy(ns, c->v, 32 * 16);
    wr32(ns + 512, rl_mrs_fpsr((rl_ctx *)c));
    wr32(ns + 516, (uint32_t)rl_mrs_fpcr((rl_ctx *)c));
}
static uint64_t ctx_sp(const rl_ctx *c) { return c->sp; }

static int sendsig(rl_ctx *c, const sendsig_args *g, uint64_t resume)
{
    uint32_t oonstack = mac_on_alt_stack();
    uint64_t token;
    if (!rl_host_random(&token, sizeof token))
        return -1;
    uint64_t size;
    uint64_t sp = frame_stack(g, c->sp, &size);
    sp = (sp - MAC_SIGFRAME_BYTES - MAC_REDZONE) & ~15ull;
    if (!mac_signal_span(sp, MAC_SIGFRAME_BYTES, RL_VM_W))
        return -1;
    uint8_t f[MAC_SIGFRAME_BYTES];
    uint64_t uctx = sp + MAC_SIGINFO_BYTES, mctx = uctx + MAC_UCONTEXT_BYTES;
    fill_siginfo(f, g->sig, g->code, g->pid, g->uid, g->status, g->fault ? g->fault->addr : resume);
    fill_ucontext(f + MAC_SIGINFO_BYTES, oonstack, g->mask, sp, size, MAC_MCONTEXT_BYTES, mctx);
    mac_mcontext_get(c, resume, f + MAC_SIGINFO_BYTES + MAC_UCONTEXT_BYTES, g->fault);
    rl_vm_kernel_write(&mac.vm, sp, f, sizeof f);
    if (!mac_sigframe_register(c, uctx, token))
        return -1;

    c->x[0] = mac_pac_sign(g->catcher, 0, 0);
    c->x[1] = g->infostyle;
    c->x[2] = (uint64_t)g->sig;
    c->x[3] = sp;
    c->x[4] = uctx;
    c->x[5] = token;
    c->nzcv[0] = c->nzcv[1] = c->nzcv[2] = c->nzcv[3] = 0;
    c->sp = sp;
    c->pc = g->tramp;
    return 0;
}

#else
#include "x64.h"

#define MAC_X86_CS 0x2bu
#define MAC_X86_TRAPNO 0xdeu

static void mac_mcontext_get(const rl_ctx *c, uint64_t pc, uint8_t *m, const mac_fault *f)
{
    memset(m, 0, MAC_MCONTEXT_AVX_BYTES);
    m[0] = f ? (uint8_t)f->esr : MAC_X86_TRAPNO;
    if (f) {
        wr32(m + 4, f->err);
        wr64(m + 8, f->fault_addr);
    }
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    static const unsigned order[16] = {RL_X64_RAX, RL_X64_RBX, RL_X64_RCX, RL_X64_RDX, RL_X64_RDI, RL_X64_RSI,
                                       RL_X64_RBP, RL_X64_RSP, RL_X64_R8,  RL_X64_R9,  RL_X64_R10, RL_X64_R11,
                                       RL_X64_R12, RL_X64_R13, RL_X64_R14, RL_X64_R15};
    uint8_t *ss = m + 16;
    for (unsigned i = 0; i < 16; i++)
        wr64(ss + 8 * i, r.r[order[i]]);
    wr64(ss + 128, pc);
    wr64(ss + 136, r.rflags | 0x202u);
    wr64(ss + 144, MAC_X86_CS);
    uint8_t *fs = m + 16 + 168;
    rl_x64_fx_get(c, fs + 8);
    rl_x64_ymmh_get(c, fs + 524 + 64);
}
static uint64_t ctx_sp(const rl_ctx *c) { return c->r[RL_X64_RSP]; }

static int sendsig(rl_ctx *c, const sendsig_args *g, uint64_t resume)
{
    uint32_t oonstack = mac_on_alt_stack();
    uint32_t mcsize = MAC_MCONTEXT_AVX_BYTES;
    uint64_t token;
    if (!rl_host_random(&token, sizeof token))
        return -1;
    uint64_t size;
    uint64_t sp = frame_stack(g, c->r[RL_X64_RSP], &size);
    sp -= MAC_REDZONE;
    sp -= MAC_UCONTEXT_BYTES;
    uint64_t uctx = sp;
    sp -= MAC_SIGINFO_BYTES;
    uint64_t sip = sp;
    sp -= mcsize;
    uint64_t mctx = sp;
    uint64_t fp = ((sp - 16) & ~15ull) - 8;
    if (!mac_signal_span(fp, uctx + MAC_UCONTEXT_BYTES - fp, RL_VM_W))
        return -1;
    uint8_t uc[MAC_UCONTEXT_BYTES], si[MAC_SIGINFO_BYTES], mc[MAC_MCONTEXT_AVX_BYTES];
    fill_ucontext(uc, oonstack, g->mask, fp, size, mcsize, mctx);
    fill_siginfo(si, g->sig, g->code, g->pid, g->uid, g->status, g->fault ? g->fault->addr : resume);
    mac_mcontext_get(c, resume, mc, g->fault);
    rl_vm_kernel_write(&mac.vm, uctx, uc, sizeof uc);
    rl_vm_kernel_write(&mac.vm, mctx, mc, mcsize);
    rl_vm_kernel_write(&mac.vm, sip, si, sizeof si);
    if (!mac_sigframe_register(c, uctx, token))
        return -1;
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    r.rip = g->tramp;
    r.r[RL_X64_RSP] = fp;
    r.rflags = 0x202u;
    r.r[RL_X64_RDI] = g->catcher;
    r.r[RL_X64_RSI] = g->infostyle;
    r.r[RL_X64_RDX] = (uint64_t)g->sig;
    r.r[RL_X64_RCX] = sip;
    r.r[RL_X64_R8] = uctx;
    r.r[RL_X64_R9] = token;
    rl_x64_regs_set(c, &r);
    c->pc = g->tramp;
    return 0;
}
#endif

static int die(rl_ctx *c, int sig)
{
    rl_log(RL_LOG_INFO, "macos", "signal %d ends the process (its default action)", sig);
    mac_die_by_signal(sig);
    return rl_pend_exit_process(c, 128u + (uint32_t)sig), RL_PENDING;
}

static const mac_fault *g_fault;

static int deliver(rl_ctx *c, uint64_t resume)
{
    bool taken = false;
    for (;;) {
        signal_init();
        uint32_t ready = S.list & ~mac.signal_mask;
        if (!ready) {
            ready_update();
            break;
        }
        int sig = __builtin_ctz(ready) + 1;
        uint32_t m = bit(sig);
        S.list &= ~m;
        ready_update();
        uint64_t catcher = S.handler[sig];
        if (catcher == 1 || (S.ignore & m)) {
            continue;
        }
        if (catcher == 0) {
            if (g_prop[sig] & P_IGNORE)
                continue;
            if (g_prop[sig] & P_STOP) {
                rl_report_unknown(0x5349475354000000ull | (uint64_t)sig, "macos",
                                  "signal %d would stop the process; it keeps running", sig);
                continue;
            }
            return die(c, sig);
        }
        sendsig_args g = {.catcher = catcher, .tramp = S.tramp[sig], .sig = sig};
        g.mask = S.suspended ? S.suspend_mask : mac.signal_mask;
        S.suspended = false;
        mac.signal_mask |= S.catchmask[sig];
        if (!(S.signodefer & m))
            mac.signal_mask |= m;
        g.infostyle = (S.siginfo & m) ? D_UC_FLAVOR : D_UC_TRAD;
        g.onstack_sig = (S.sigonstack & m) != 0;
        if (sig != D_S_ILL && sig != D_S_TRAP && (S.sigreset & m)) {
            if (sig != D_S_CONT && (g_prop[sig] & P_IGNORE))
                S.ignore |= m;
            S.handler[sig] = 0;
            S.siginfo &= ~m;
            S.signodefer &= ~m;
        }
        g.pid = S.info_pid;
        g.uid = S.info_uid;
        g.code = S.info_code;
        g.status = (S.info_status >> 8) & 0xff;
        if (g_fault && g_fault->sig == sig) {
            g.fault = g_fault;
            g.pid = 0;
            g.uid = 0;
            g.status = 0;
            g.code = g_fault->code;
            g_fault = NULL;
        }
        S.info_pid = S.info_status = S.info_code = 0;
        S.info_uid = 0;
        ready_update();
        int rc = sendsig(c, &g, resume);
        if (rc != 0) {
            S.handler[D_S_ILL] = 0;
            S.ignore &= ~bit(D_S_ILL);
            S.catch_ &= ~bit(D_S_ILL);
            mac.signal_mask &= ~bit(D_S_ILL);
            rl_log(RL_LOG_ERROR, "macos", "signal %d: no room for its frame below sp 0x%llx", sig,
                   (unsigned long long)ctx_sp(c));
            return die(c, D_S_ILL);
        }
        if (rl_cfg()->trace_os)
            rl_log(RL_LOG_INFO, "macos", "signal %d to its handler 0x%llx through 0x%llx (style %u), resuming 0x%llx",
                   sig, (unsigned long long)g.catcher, (unsigned long long)g.tramp, g.infostyle,
                   (unsigned long long)resume);
        resume = g.tramp;
        taken = true;
    }
    return taken ? redirect(c, resume) : RL_OK;
}

int mac_signal_fault(rl_ctx *c, const mac_fault *f)
{
    signal_init();
    uint32_t m = bit(f->sig);
    if (S.handler[f->sig] <= 1 || (S.ignore & m) || (mac.signal_mask & m))
        return -1;
    S.list |= m;
    ready_update();
    g_fault = f;
    int rc = deliver(c, f->pc);
    g_fault = NULL;
    return rc;
}

int mac_signal_check(rl_ctx *c, uint64_t resume)
{
    bool moved = false;
    int rc = mac_thread_point(c, &resume, &moved);
    if (rc != RL_OK)
        return rc;
    drain_timer();
    rc = g_ready ? deliver(c, resume) : RL_OK;
    return rc == RL_OK && moved ? redirect(c, resume) : rc;
}

static int mac_signal_safepoint(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return mac_signal_check(c, c->pc);
}

void mac_signal_install(void)
{
    mac_signal_reset();
#if defined(RL_MAC_X64)
    rl_x64_set_safepoint_hook(mac_signal_safepoint);
#else
    rl_arm64_set_safepoint_hook(mac_signal_safepoint);
#endif
}

static int do_sigaction(const uint64_t a[8])
{
    int sig = (int)(int32_t)a[0];
    uint64_t nsa = a[1], osa = a[2];
    if (sig <= 0 || sig >= NSIG_MAC || sig == D_S_KILL || sig == D_S_STOP)
        return D_E_INVAL;
    uint8_t n[24];
    uint32_t nflags = 0;
    if (nsa) {
        if (!mac_signal_span(nsa, sizeof n, RL_VM_R))
            return D_E_FAULT;
        rl_vm_kernel_read(&mac.vm, n, nsa, sizeof n);
        nflags = rd32(n + 20);
        nflags &= D_SA_USERSPACE_MASK;
    }
    signal_init();
    uint32_t m = bit(sig);
    if (osa) {
        uint8_t o[16];
        uint32_t flags = 0;
        if (S.sigonstack & m)
            flags |= D_SA_ONSTACK;
        if (!(S.sigintr & m))
            flags |= D_SA_RESTART;
        if (S.siginfo & m)
            flags |= D_SA_SIGINFO;
        if (S.signodefer & m)
            flags |= D_SA_NODEFER;
        if (sig == D_S_CHLD && S.nocldstop)
            flags |= D_SA_NOCLDSTOP;
        if (sig == D_S_CHLD && S.nocldwait)
            flags |= D_SA_NOCLDWAIT;
        wr64(o, S.handler[sig]);
        wr32(o + 8, S.catchmask[sig]);
        wr32(o + 12, flags);
        if (!mac_signal_span(osa, sizeof o, RL_VM_W)) {
            return D_E_FAULT;
        }
        rl_vm_kernel_write(&mac.vm, osa, o, sizeof o);
    }
    if (nsa) {
        uint64_t h = rd64(n);
        S.handler[sig] = h;

        S.tramp[sig] = rd64(n + 8) & ((1ull << MAC_VA_BITS) - 1);
        S.catchmask[sig] = rd32(n + 16) & ~CANTMASK;
#define SETBIT(field, on) (S.field = (on) ? (S.field | m) : (S.field & ~m))
        SETBIT(siginfo, nflags & D_SA_SIGINFO);
        SETBIT(sigintr, !(nflags & D_SA_RESTART));
        SETBIT(sigonstack, nflags & D_SA_ONSTACK);
        SETBIT(sigreset, nflags & D_SA_RESETHAND);
        SETBIT(signodefer, nflags & D_SA_NODEFER);
#undef SETBIT
        if (sig == D_S_CHLD) {
            S.nocldstop = (nflags & D_SA_NOCLDSTOP) != 0;
            S.nocldwait = (nflags & D_SA_NOCLDWAIT) || h == 1;
        }
        if (h == 1 || ((g_prop[sig] & P_IGNORE) && h == 0)) {
            S.list &= ~m;
            if (sig != D_S_CONT)
                S.ignore |= m;
            S.catch_ &= ~m;
        } else {
            S.ignore &= ~m;
            if (h == 0)
                S.catch_ &= ~m;
            else
                S.catch_ |= m;
        }
        ready_update();
    }
    return 0;
}

static int do_sigmask(uint32_t nr, const uint64_t a[8])
{
    uint32_t how = (uint32_t)a[0];
    uint64_t set = a[1], oset = a[2];
    int err = 0;
    signal_init();
    uint32_t old = mac.signal_mask;
    if (set) {
        uint32_t n = 0;
        if (!mac_signal_span(set, 4, RL_VM_R)) {
            err = D_E_FAULT;
        } else {
            rl_vm_kernel_read(&mac.vm, &n, set, 4);
            switch (how) {
            case 1:
                mac.signal_mask |= n & ~CANTMASK;
                break;
            case 2:
                mac.signal_mask &= nr == 329 ? ~n : ~(n & ~CANTMASK);
                break;
            case 3:
                mac.signal_mask = n & ~CANTMASK;
                break;
            default:
                err = D_E_INVAL;
                break;
            }
        }
    }
    ready_update();
    if (!err && oset && mac_signal_span(oset, 4, RL_VM_W))
        rl_vm_kernel_write(&mac.vm, oset, &old, 4);
    return err;
}

static int do_sigaltstack(const uint64_t a[8])
{
    uint64_t nss = a[0], oss = a[1];
    signal_init();
    if (!S.altstack)
        S.ss_flags |= D_SA_DISABLE;
    bool onstack = (mac_on_alt_stack()) != 0;
    int err = 0;
    if (oss) {
        uint8_t o[24] = {0};
        wr64(o, S.ss_sp);
        wr64(o + 8, S.ss_size);
        wr32(o + 16, S.ss_flags | (onstack ? D_SS_ONSTACK : 0));
        if (mac_signal_span(oss, sizeof o, RL_VM_W))
            rl_vm_kernel_write(&mac.vm, oss, o, sizeof o);
        else
            err = D_E_FAULT;
    }
    if (!err && nss) {
        uint8_t n[24];
        if (!mac_signal_span(nss, sizeof n, RL_VM_R)) {
            err = D_E_FAULT;
        } else {
            rl_vm_kernel_read(&mac.vm, n, nss, sizeof n);
            uint64_t sp = rd64(n), size = rd64(n + 8);
            uint32_t flags = rd32(n + 16);
            if (flags & ~(uint32_t)D_SA_DISABLE) {
                err = D_E_INVAL;
            } else if (flags & D_SA_DISABLE) {
                if (mac_on_alt_stack()) {
                    err = D_E_INVAL;
                } else {
                    S.altstack = false;
                    S.ss_flags = flags;
                }
            } else if (onstack) {
                err = D_E_PERM;
            } else if (size < D_OLDMINSIGSTKSZ) {
                err = D_E_NOMEM;
            } else {
                S.altstack = true;
                S.ss_sp = sp;
                S.ss_size = size;
                S.ss_flags = flags;
            }
        }
    }
    return err;
}
static int do_sigsuspend(uint32_t mask)
{
    signal_init();
    S.suspend_mask = mac.signal_mask;
    S.suspended = true;
    mac_signal_restore_mask(mask);
    while (!(S.list & ~mac.signal_mask)) {
        mac_timer_wait();
        drain_timer();
    }
    return D_E_INTR;
}

static int do_sigwait(const uint64_t a[8])
{
    uint32_t set;
    if (!mac_signal_span(a[0], sizeof set, RL_VM_R) || !mac_signal_span(a[1], sizeof set, RL_VM_W))
        return D_E_FAULT;
    rl_vm_kernel_read(&mac.vm, &set, a[0], sizeof set);
    set &= ~CANTMASK;
    for (;;) {
        uint32_t ready = S.list & set;
        if (ready) {
            uint32_t sig = (uint32_t)__builtin_ctz(ready) + 1;
            rl_vm_kernel_write(&mac.vm, a[1], &sig, sizeof sig);
            S.list &= ~bit((int)sig);
            ready_update();
            return 0;
        }
        if (S.list & ~mac.signal_mask)
            return D_E_INTR;
        mac_timer_wait();
        drain_timer();
    }
}

int mac_signal_call(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    (void)c;
    drain_timer();
    r[0] = 0;
    switch (nr) {
    case 46:
        return do_sigaction(a);
    case 48:
    case 329:
        return do_sigmask(nr, a);
    case 52: {
        uint32_t l = S.list & ~CANTMASK;
        if (a[0] && mac_signal_span(a[0], 4, RL_VM_W))
            rl_vm_kernel_write(&mac.vm, a[0], &l, 4);
        return 0;
    }
    case 53:
        return do_sigaltstack(a);
    case 37: {
        int32_t pid = (int32_t)a[0];
        int sig = (int)(int32_t)a[1];
        if ((uint32_t)sig >= NSIG_MAC)
            return D_E_INVAL;
        if (pid <= 0 || (uint32_t)pid != mh_pid()) {
            rl_report_unknown(0x4b494c4c00000000ull | (uint32_t)sig, "macos",
                              "kill of pid %d (another process or a group) is not sent (ENOSYS)", pid);
            return D_E_NOSYS;
        }
        if (sig)
            mac_signal_post(sig, (int32_t)mh_pid(), my_uid());
        return 0;
    }
    case 328: {
        int sig = (int)(int32_t)a[1];

        uint32_t thread = (uint32_t)a[0];
        if (thread != 0x103u && thread != 0x203u)
            return D_E_SRCH;
        if ((uint32_t)sig >= NSIG_MAC)
            return D_E_INVAL;
        if (sig)
            mac_signal_post(sig, (int32_t)mh_pid(), my_uid());
        return 0;
    }
    case 111:
    case 410:
        return do_sigsuspend((uint32_t)a[0]);
    case 330:
    case 422:
        return do_sigwait(a);
    default:
        return D_E_NOSYS;
    }
}
