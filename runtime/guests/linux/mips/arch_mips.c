#include "abi_mips.h"
#include "arch.h"
#include "gorder.h"
#include "mips_errno.h"
#include "compat.h"
#include "mips_fcntl.h"
#include "mips_files.h"
#include "mips_ioctl.h"
#include "mips_stat.h"
#include "mips_mman.h"
#include "mips_open.h"

#ifndef RL_LINUX_MIPS_BIG
#define RL_LINUX_MIPS_BIG 0
#endif

#if RL_LINUX_MIPS_BIG
#define MIPS_NAME "mips"
#else
#define MIPS_NAME "mipsel"
#endif

const char lx_arch_name[] = MIPS_NAME;
const char lx_arch_platform[] = MIPS_NAME;
const unsigned lx_arch_word = 4;
const bool lx_arch_big = RL_LINUX_MIPS_BIG != 0;

#define MIPS_SIGRETURN UINT32_C(0xfffff000)
enum {
    MIPS_SIGUSR1 = 16,
    MIPS_SA_SIGINFO = 8,
    MIPS_SIGSET_BYTES = 16,
    MIPS_SIGACTION_WORDS = 6,
    MIPS_NR_OPEN = 4005,
    MIPS_NR_CLOSE = 4006,
    MIPS_NR_LSEEK = 4019,
    MIPS_NR_GETPID = 4020,
    MIPS_NR_FCNTL = 4055,
    MIPS_NR_STAT = 4106,
    MIPS_NR_LSTAT = 4107,
    MIPS_NR_FSTAT = 4108,
    MIPS_NR_UNAME = 4122,
    MIPS_NR_STAT64 = 4213,
    MIPS_NR_LSTAT64 = 4214,
    MIPS_NR_FCNTL64 = 4220,
    MIPS_NR_CLOCK_GETTIME = 4263,
    MIPS_NR_FSTATAT64 = 4293,
    MIPS_NR_CLOCK_GETTIME64 = 4403,
    MIPS_NR_IOCTL = 4054,
    MIPS_NR_LLSEEK = 4140,
    MIPS_NR_READV = 4145,
    MIPS_NR_WRITEV = 4146,
    MIPS_NR_BRK = 4045,
    MIPS_NR_MUNMAP = 4091,
    MIPS_NR_MPROTECT = 4125,
    MIPS_NR_MMAP = 4090,
    MIPS_NR_MMAP2 = 4210,
    MIPS_NR_RT_SIGRETURN = 4193,
    MIPS_NR_RT_SIGACTION = 4194,
    MIPS_NR_GETTID = 4222,
    MIPS_NR_TKILL = 4236,
    MIPS_NR_OPENAT = 4288,
    FRAME_INFO = 24,
    FRAME_UC = 152,
    FRAME_PC = 184,
    FRAME_GPRS = 192,
    FRAME_HI = 728,
    FRAME_LO = 736,
    FRAME_FPRS = FRAME_GPRS + 256,
    FRAME_FCSR = FRAME_FPRS + 260,
    FRAME_MATH = FRAME_FCSR + 8,
    FRAME_MASK = 768,
    FRAME_BYTES = FRAME_MASK + MIPS_SIGSET_BYTES,
};

static bool trampoline;
static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = 32,
    .tick_hz = 1000000000,
};
static const rl_cpu_desc cpu = {
    .name = MIPS_NAME,
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = offsetof(rl_ctx, pend),
    .code_shift = 2,
};

void rl_mips_set_trampoline(void) { trampoline = true; }
bool lx_arch_trampoline(void) { return trampoline; }
int lx_arch_core_init(void) { return rl_core_init(&linux_guest, &cpu); }
int lx_arch_vm_init(rl_vm *vm) { return rl_vm_init_size(vm, UINT64_C(1) << 32, 0); }
void lx_arch_install_hooks(void) {}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = rl_core_miss_classify(c, c->pc, RL_HOST_RETURN_ADDRESS());
    rl_fn f = rl_core_miss_load(c, &m, 0);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    bool call = c->pend.code == RL_CALL_MARK;
    rl_miss_info m = { c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0 };
    c->pend.code = 0;
    c->pend.pc = 0;
    rl_fn f = rl_core_miss_load(c, &m, 0);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }

uint64_t rl_mips_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = pc;
        c->pend = (rl_pending){ .pc = to, .sp = RL_SP_NONE, .kind = RL_PEND_REDIRECT };
    }
    return RL_PENDING;
}

int rl_mips_fault(rl_ctx *c, uint8_t *mem, uint32_t cause, uint64_t pc, uint64_t insn)
{
    if ((cause & ~UINT32_C(63)) == UINT32_C(0x2000)) {
        c->pc = pc;
        c->excl.armed = false;
        uint32_t value = cause & 31;
        c->fcr31 = (cause & 32) ? (uint32_t)c->r[value] : (c->fcr31 & ~UINT32_C(0x3f000)) | (value << 12);
        lx_signal_raise(L_SIGFPE, lx_fp_code(c->fcr31));
        int rc = lx_signal_deliver(c, mem);
        if (rc != RL_OK)
            return rc;
        return (int)rl_mips_ret_elsewhere(c, pc, pc);
    }
    if (cause == UINT32_C(0x100d)) {
        unsigned code = (insn & UINT64_C(0xfc000000)) ? 0 : (unsigned)(insn >> 6) & 1023u;
        if (code == 0 || code == 7) {
            c->pc = pc;
            c->excl.armed = false;
            lx_signal_raise(code == 7 ? L_SIGFPE : L_SIGTRAP, code == 7 ? 1 : 128);
            int rc = lx_signal_deliver(c, mem);
            if (rc != RL_OK)
                return rc;
            return (int)rl_mips_ret_elsewhere(c, pc, pc);
        }
    }
    if ((cause & ~UINT32_C(0x100)) == UINT32_C(0x100c))
        return rl_guest_stop_at(c, "MIPS32 integer overflow", pc, "MIPS32r2 signed integer overflow (word 0x%08llx)", (unsigned long long)insn);
    return rl_guest_stop_at(c, "MIPS32 trap", pc, "unsupported MIPS32 exception %u (word 0x%08llx)", cause, (unsigned long long)insn);
}

int rl_mips_division_by_zero(rl_ctx *c, uint64_t pc)
{
    return rl_guest_stop_at(c, "MIPS32 division", pc, "MIPS32r2 divide by zero is outside the userspace profile");
}

int rl_mips_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "MIPS32 instruction", pc, "unsupported MIPS32 instruction (word 0x%08llx)", (unsigned long long)insn);
}

int rl_mips_trap(rl_ctx *c, uint8_t *mem, uint32_t cause)
{
    if (cause != 0)
        return rl_mips_fault(c, mem, cause, c->pc, 0);
    return lx_syscall_entry(c, mem);
}

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    *nr = c->r[2];
    for (unsigned i = 0; i < 4; ++i)
        a[i] = c->r[4 + i];
    a[4] = a[5] = 0;
}

void lx_arch_sys_result(rl_ctx *c, int64_t r)
{
    lx_mips_result result = r < 0 ? lx_mips_error(lx_mips_errno((uint32_t)-r)) : lx_mips_success((uint64_t)r);
    c->r[2] = (uint32_t)result.v0;
    c->r[7] = (uint32_t)result.a3;
}

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    c->r[2] = nr;
    for (unsigned i = 0; i < 4; ++i)
        c->r[4 + i] = (uint32_t)a[i];
}
void lx_arch_sys_begin(rl_ctx *c) { c->excl.armed = false; }

static int64_t signal_stop(rl_ctx *c, const char *reason)
{
    rl_guest_stop_at(c, "MIPS o32 signal", c->pc, "%s", reason);
    return LX_PENDING;
}

static int64_t sys_rt_sigaction(rl_ctx *c, const uint64_t a[6])
{
    if (a[3] != MIPS_SIGSET_BYTES)
        return -L_EINVAL;
    int sig = a[0] == MIPS_SIGUSR1 ? L_SIGUSR1 : (int)a[0];
    if (a[0] != MIPS_SIGUSR1 && a[0] != L_SIGTRAP && a[0] != L_SIGFPE)
        return signal_stop(c, "unsupported MIPS o32 rt_sigaction signal number");
    lx_sigaction next = {0};
    if (a[1]) {
        uint32_t in[MIPS_SIGACTION_WORDS];
        if (!lx_get_u32s(a[1], in, MIPS_SIGACTION_WORDS))
            return -L_EFAULT;
        if ((in[0] != MIPS_SA_SIGINFO && (in[0] || in[1] > L_SIG_IGN)) ||
            in[2] || in[3] || in[4] || in[5])
            return signal_stop(c, "unsupported MIPS o32 rt_sigaction flags or signal mask");
        next.handler = in[1];
        next.flags = in[0] ? L_SA_SIGINFO : 0;
    }
    if (a[2]) {
        lx_sigaction old;
        lx_sigaction_swap(sig, NULL, &old);
        const uint32_t out[MIPS_SIGACTION_WORDS] = {
            old.flags ? MIPS_SA_SIGINFO : 0, (uint32_t)old.handler,
        };
        if (!lx_put_u32s(a[2], out, MIPS_SIGACTION_WORDS))
            return -L_EFAULT;
    }
    return a[1] ? lx_sigaction_swap(sig, &next, NULL) : 0;
}

static int64_t sys_mips_mmap(rl_ctx *c, uint8_t *mem, const uint64_t a[6], bool pages)
{
    uint64_t flags;
    if (!lx_mips_mmap_flags(a[3], &flags)) {
        rl_guest_stop_at(c, "MIPS o32 mmap2 flags", c->pc - 4, "unsupported MIPS o32 mmap2 flags 0x%llx", (unsigned long long)a[3]);
        return LX_PENDING;
    }
    if (!lx_mips_mmap_prot(a[2])) {
        rl_guest_stop_at(c, "MIPS o32 mmap2 protection", c->pc - 4, "unsupported MIPS o32 mmap2 protection 0x%llx", (unsigned long long)a[2]);
        return LX_PENDING;
    }
    uint32_t stack[2];
    if (!lx_get_u32s((uint64_t)c->r[29] + 16, stack, 2))
        return -L_EFAULT;
    const uint64_t args[6] = {a[0], a[1], a[2], flags, stack[0], (uint64_t)stack[1] << (pages ? 12 : 0)};
    return lx_dispatch(c, mem, NR_mmap, args);
}

static int64_t sys_seek(rl_ctx *c, uint8_t *mem, const uint64_t a[6], bool wide)
{
    uint32_t whence = (uint32_t)a[2];
    if (wide && !lx_get_u32s((uint64_t)c->r[29] + 16, &whence, 1))
        return -L_EFAULT;
    if (whence == 3 || whence == 4) {
        rl_guest_stop_at(c, "MIPS o32 seek", c->pc - 4, "unsupported MIPS o32 seek whence %u", whence);
        return LX_PENDING;
    }
    uint64_t offset = wide ? (a[1] << 32) | a[2] : (uint64_t)(int64_t)(int32_t)a[1];
    const uint64_t args[6] = {a[0], offset, whence};
    int64_t r = lx_mips_file_result(c, "MIPS o32", lx_dispatch(c, mem, NR_lseek, args));
    if (r < 0)
        return r;
    if (wide)
        return lx_put_u64(a[3], (uint64_t)r) ? 0 : -L_EFAULT;
    return r <= INT32_MAX ? r : -L_EOVERFLOW;
}

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    if (nr == LX_MIPS_O32_SET_THREAD_AREA) {
        c->userlocal = (uint32_t)a[0];
        return 0;
    }
    switch (nr) {
    case MIPS_NR_GETPID: return lx_dispatch(c, mem, NR_getpid, a);
    case MIPS_NR_UNAME: return lx_dispatch(c, mem, NR_uname, a);
    case MIPS_NR_CLOCK_GETTIME:
    case MIPS_NR_CLOCK_GETTIME64:
        lx_ts32 = nr == MIPS_NR_CLOCK_GETTIME;
        return lx_dispatch(c, mem, NR_clock_gettime, a);
    case MIPS_NR_FCNTL:
    case MIPS_NR_FCNTL64: return lx_mips_fcntl(c, mem, a);
    case MIPS_NR_FSTAT: return lx_mips_stat(c, mem, a[0], 0, a[1], 0, true, true);
    case MIPS_NR_STAT:
    case MIPS_NR_LSTAT:
    case MIPS_NR_STAT64:
    case MIPS_NR_LSTAT64:
        return lx_mips_stat(c, mem, (uint32_t)L_AT_FDCWD, a[0], a[1],
                            nr == MIPS_NR_LSTAT || nr == MIPS_NR_LSTAT64 ? L_AT_SYMLINK_NOFOLLOW : 0,
                            false, nr == MIPS_NR_STAT || nr == MIPS_NR_LSTAT);
    case MIPS_NR_FSTATAT64: return lx_mips_stat(c, mem, a[0], a[1], a[2], (uint32_t)a[3], false, false);
    case MIPS_NR_IOCTL: return lx_mips_ioctl(c, mem, a[0], (uint32_t)a[1], a[2]);
    case MIPS_NR_OPEN: return lx_mips_openat(c, mem, "MIPS o32", (uint64_t)(int64_t)L_AT_FDCWD, a[0], a[1], a[2]);
    case MIPS_NR_OPENAT: return lx_mips_openat(c, mem, "MIPS o32", a[0], a[1], a[2], a[3]);
    case MIPS_NR_CLOSE: return lx_mips_file_result(c, "MIPS o32", lx_dispatch(c, mem, NR_close, a));
    case MIPS_NR_LSEEK: return sys_seek(c, mem, a, false);
    case MIPS_NR_LLSEEK: return sys_seek(c, mem, a, true);
    case MIPS_NR_READV:
    case MIPS_NR_WRITEV:
        return lx_mips_file_result(c, "MIPS o32", lx_dispatch(c, mem, nr == MIPS_NR_READV ? NR_readv : NR_writev, a));
    case MIPS_NR_BRK: return lx_dispatch(c, mem, NR_brk, a);
    case MIPS_NR_MUNMAP: return lx_dispatch(c, mem, NR_munmap, a);
    case MIPS_NR_MPROTECT:
        if (!lx_mips_mmap_prot(a[2])) {
            rl_guest_stop_at(c, "MIPS o32 mprotect protection", c->pc - 4, "unsupported MIPS o32 mprotect protection 0x%llx", (unsigned long long)a[2]);
            return LX_PENDING;
        }
        return lx_dispatch(c, mem, NR_mprotect, a);
    case MIPS_NR_MMAP: return sys_mips_mmap(c, mem, a, false);
    case MIPS_NR_MMAP2: return sys_mips_mmap(c, mem, a, true);
    case MIPS_NR_RT_SIGACTION: {
        lx_mutex_lock(&lx_big);
        int64_t result = sys_rt_sigaction(c, a);
        lx_mutex_unlock(&lx_big);
        return result;
    }
    case MIPS_NR_GETTID: return lx_dispatch(c, mem, NR_gettid, a);
    case MIPS_NR_TKILL: {
        int sig = mips_signal_number((uint32_t)a[1]);
        if (sig <= 0)
            return signal_stop(c, "unsupported MIPS o32 tkill signal number");
        const uint64_t translated[6] = {a[0], (uint64_t)sig};
        return lx_dispatch(c, mem, NR_tkill, translated);
    }
    case MIPS_NR_RT_SIGRETURN:
        if (!c->signal_frame || c->r[29] != c->signal_frame)
            return signal_stop(c, "MIPS o32 rt_sigreturn does not name the active frame");
        return lx_dispatch(c, mem, NR_rt_sigreturn, a);
    default: break;
    }
    switch (lx_mips_call_id(LX_MIPS_O32, nr)) {
    case LX_MIPS_READ: return lx_dispatch(c, mem, NR_read, a);
    case LX_MIPS_WRITE: return lx_dispatch(c, mem, NR_write, a);
    case LX_MIPS_EXIT: return lx_dispatch(c, mem, NR_exit, a);
    case LX_MIPS_EXIT_GROUP: return lx_dispatch(c, mem, NR_exit_group, a);
    case LX_MIPS_FSTAT64_LAYOUT: return lx_mips_stat(c, mem, a[0], 0, a[1], 0, true, false);
    case LX_MIPS_UNMAPPED: break;
    }
    int64_t result;
    if (mips_files(c, mem, LX_MIPS_O32, nr, a, &result))
        return result;
    rl_guest_stop_at(c, "MIPS o32 syscall", c->pc - 4, "unsupported MIPS o32 syscall %u (unknown)", nr);
    return LX_PENDING;
}

bool lx_arch_traces_path(uint32_t nr) { (void)nr; return false; }
uint64_t lx_arch_trap_bias(void) { return 0; }
uint64_t lx_arch_sp(const rl_ctx *c) { return c->r[29]; }
void lx_arch_set_sp(rl_ctx *c, uint64_t sp) { c->r[29] = (uint32_t)sp; }
uint64_t lx_arch_pc(const rl_ctx *c) { return c->pc; }
void lx_arch_set_pc(rl_ctx *c, uint64_t pc) { c->pc = pc; }
uint64_t lx_arch_after_trap(const rl_ctx *c) { return c->pc; }

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    out[0][0] = L_AT_HWCAP;
    out[0][1] = p->hwcap;
    return 1;
}

int lx_arch_map_extra(void) { return 0; }
uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size; }
uint64_t lx_arch_frame_bytes(void) { return FRAME_BYTES; }
uint64_t lx_arch_frame_place(uint64_t sp) { return (sp - 32 - FRAME_BYTES) & ~UINT64_C(7); }

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    (void)mem;
    bool fault = sig == L_SIGTRAP || sig == L_SIGFPE;
    uint32_t signo = fault ? (uint32_t)sig : MIPS_SIGUSR1;
    if ((!fault && (sig != L_SIGUSR1 || (p->code != L_SI_TKILL && p->code != L_SI_USER))) || p->full || act->flags != L_SA_SIGINFO ||
        lx_cur()->altstack_size || lx_cur()->blocked || c->signal_frame)
        return -1;
    uint8_t out[FRAME_BYTES] = {0};
    rl_st32(out, FRAME_INFO, lx_g32(signo));
    rl_st32(out, FRAME_INFO + 4, lx_g32((uint32_t)p->code));
    if (sig == L_SIGFPE) {
        rl_st32(out, FRAME_INFO + 12, lx_g32((uint32_t)resume));
    } else if (!fault) {
        rl_st32(out, FRAME_INFO + 12, lx_g32((uint32_t)p->pid));
        rl_st32(out, FRAME_INFO + 16, lx_g32(p->uid));
    }
    rl_st32(out, FRAME_UC + 16, lx_g32(L_SS_DISABLE));
    rl_st64(out, FRAME_PC, lx_g64(resume));
    for (unsigned i = 1; i < 32; ++i)
        rl_st64(out, FRAME_GPRS + 8 * i, lx_g64(c->r[i]));
    rl_st64(out, FRAME_HI, lx_g64(c->hi));
    rl_st64(out, FRAME_LO, lx_g64(c->lo));
    for (unsigned i = 0; i < 32; i += 2) {
        uint64_t pair = c->f[i] | ((uint64_t)c->f[i + 1] << 32);
        rl_st64(out, FRAME_FPRS + 8 * i, lx_g64(pair));
    }
    rl_st32(out, FRAME_MATH, lx_g32(1));
    rl_st32(out, FRAME_FCSR, lx_g32(c->fcr31));
    if (!lx_put(frame, out, sizeof out))
        return -1;
    c->signal_frame = (uint32_t)frame;
    c->r[4] = signo;
    c->r[5] = (uint32_t)frame + FRAME_INFO;
    c->r[6] = (uint32_t)frame + FRAME_UC;
    c->r[25] = (uint32_t)act->handler;
    c->r[29] = (uint32_t)frame;
    c->r[31] = MIPS_SIGRETURN;
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    for (unsigned i = 1; i < 32; ++i)
        c->r[i] = (uint32_t)lx_g64(rl_ld64(mem, frame + FRAME_GPRS + 8 * i));
    c->hi = (uint32_t)lx_g64(rl_ld64(mem, frame + FRAME_HI));
    c->lo = (uint32_t)lx_g64(rl_ld64(mem, frame + FRAME_LO));
    for (unsigned i = 0; i < 32; i += 2) {
        uint64_t pair = lx_g64(rl_ld64(mem, frame + FRAME_FPRS + 8 * i));
        c->f[i] = (uint32_t)pair;
        c->f[i + 1] = (uint32_t)(pair >> 32);
    }
    c->fcr31 = lx_g32(rl_ld32(mem, frame + FRAME_FCSR));
    c->signal_frame = 0;
    *mask = 0;
    return lx_g64(rl_ld64(mem, frame + FRAME_PC));
}

void lx_arch_redirect(rl_ctx *c, uint64_t resume) { c->pc = resume; }
int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    memcpy(n->r, c->r, sizeof n->r);
    memcpy(n->f, c->f, sizeof n->f);
    n->fcr31 = c->fcr31;
    n->r[2] = 0;
    n->r[7] = 0;
    n->pc = c->pc;
    lx_arch_set_sp(n, a[1] ? a[1] : lx_arch_sp(c));
    n->hi = c->hi;
    n->lo = c->lo;
    n->excl.armed = false;
    n->userlocal = (flags & L_CLONE_SETTLS) ? (uint32_t)a[3] : c->userlocal;
    n->signal_frame = 0;
    return 0;
}
unsigned lx_arch_clone_ctid_arg(void) { return 4; }
int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    if (flags & L_CLONE_SETTLS)
        c->userlocal = (uint32_t)a[3];
    if (a[1])
        lx_arch_set_sp(c, a[1]);
    return 0;
}
bool lx_arch_has_guarded_pages(const rl_linux_program *p) { (void)p; return false; }
void lx_arch_set_guarded(uint64_t addr, uint64_t size, bool on) { (void)addr; (void)size; (void)on; }
void lx_arch_copy_guarded(uint64_t dst, uint64_t src, uint64_t size) { (void)dst; (void)src; (void)size; }
void lx_arch_start_regs(rl_ctx *c, uint64_t sp, uint64_t entry)
{
    lx_arch_set_sp(c, sp);
    c->pc = entry;
    c->userlocal = 0;
    c->signal_frame = 0;
}

static int run(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t ret)
{
    while (pc != ret) {
        pc = rl_indirect(c, pc)(c, mem);
        if (pc != RL_PENDING || c->pend.kind == RL_PEND_NONE)
            continue;
        if (c->pend.kind != RL_PEND_REDIRECT)
            return RL_PENDING;
        pc = c->pend.pc;
        c->pend.kind = RL_PEND_NONE;
    }
    return RL_OK;
}

int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry)
{
    uint32_t frame = c->signal_frame;
    int rc = run(c, mem, entry, c->r[31]);
    if (rc == RL_PENDING && c->pend.kind == RL_PEND_RETURN) {
        c->pend.kind = RL_PEND_NONE;
        rc = RL_OK;
    }
    if (rc == RL_OK && frame &&
        (c->r[29] != frame || !lx_ok(frame, FRAME_BYTES, RL_VM_R) ||
         rl_ld64(mem, frame + FRAME_MASK) || rl_ld64(mem, frame + FRAME_MASK + 8)))
        return rl_guest_stop_at(c, "MIPS o32 signal", c->pc, "invalid MIPS o32 signal frame or unsupported restored signal mask");
    return rc;
}
int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return run(c, mem, entry, UINT64_MAX); }
const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }
int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6]) { (void)option; (void)a; return -L_EINVAL; }
uint64_t lx_arch_untag(uint64_t a) { return a; }
void lx_arch_untag_as(const lx_px *px) { (void)px; }
void lx_arch_untag_args(uint32_t nr, uint64_t a[6]) { (void)nr; (void)a; }
