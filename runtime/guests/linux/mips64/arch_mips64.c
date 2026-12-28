#include "abi_mips64.h"
#include "arch.h"
#include "gorder.h"
#include "../mips/mips_errno.h"
#include "compat.h"
#include "../mips/mips_fcntl.h"
#include "../mips/mips_files.h"
#include "../mips/mips_ioctl.h"
#include "../mips/mips_stat.h"
#include "../mips/mips_mman.h"
#include "../mips/mips_open.h"

#ifndef RL_LINUX_MIPS_BIG
#define RL_LINUX_MIPS_BIG 0
#endif
#ifndef RL_LINUX_MIPS_N32
#define RL_LINUX_MIPS_N32 0
#endif

#if RL_LINUX_MIPS_N32
#define MIPS_ABI LX_MIPS_N32
#define MIPS_NAME "mipsn32"
#define MIPS_SYSCALL_BASE 6000u
#define MIPS_ADDRESS_BITS 32
#define MIPS_WORD 4
#else
#define MIPS_ABI LX_MIPS_N64
#define MIPS_NAME "mips64"
#define MIPS_SYSCALL_BASE 5000u
#define MIPS_ADDRESS_BITS 36
#define MIPS_WORD 8
#endif
#if RL_LINUX_MIPS_BIG
#define MIPS_ENDIAN_SUFFIX ""
#else
#define MIPS_ENDIAN_SUFFIX "el"
#endif

const char lx_arch_name[] = MIPS_NAME MIPS_ENDIAN_SUFFIX;
const char lx_arch_platform[] = MIPS_NAME MIPS_ENDIAN_SUFFIX;
const unsigned lx_arch_word = MIPS_WORD;
const bool lx_arch_big = RL_LINUX_MIPS_BIG != 0;

static bool trampoline;
static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = MIPS_ADDRESS_BITS,
    .tick_hz = 1000000000,
};
static const rl_cpu_desc cpu = {
    .name = MIPS_NAME MIPS_ENDIAN_SUFFIX,
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = offsetof(rl_ctx, pend),
    .code_shift = 2,
};

void rl_mips_set_trampoline(void) { trampoline = true; }
bool lx_arch_trampoline(void) { return trampoline; }
int lx_arch_core_init(void) { return rl_core_init(&linux_guest, &cpu); }
int lx_arch_vm_init(rl_vm *vm) { return rl_vm_init_size(vm, UINT64_C(1) << MIPS_ADDRESS_BITS, 0); }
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
    rl_miss_info m = {c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0};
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
        c->pend = (rl_pending){.pc = to, .sp = RL_SP_NONE, .kind = RL_PEND_REDIRECT};
    }
    return RL_PENDING;
}

int rl_mips_fault(rl_ctx *c, uint8_t *mem, uint32_t cause, uint64_t pc, uint64_t insn)
{
    if ((cause & ~UINT32_C(63)) == UINT32_C(0x2000)) {
        c->pc = pc;
        uint32_t value = cause & 31;
        c->fcr31 = (cause & 32) ? (uint32_t)c->r[value] : (c->fcr31 & ~UINT32_C(0x3f000)) | (value << 12);
        lx_signal_raise(L_SIGFPE, lx_fp_code(c->fcr31));
        int rc = lx_signal_deliver(c, mem);
        if (rc != RL_OK)
            return rc;
        return (int)rl_mips_ret_elsewhere(c, pc, pc);
    }
    return rl_guest_stop_at(c, "MIPS64r2 trap", pc, "unsupported MIPS64r2 exception %u (word 0x%08llx)", cause, (unsigned long long)insn);
}

int rl_mips_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "MIPS64r2 instruction", pc, "unsupported MIPS64r2 instruction (word 0x%08llx)", (unsigned long long)insn);
}

int rl_mips_trap(rl_ctx *c, uint8_t *mem, uint32_t cause)
{
    return cause ? rl_mips_fault(c, mem, cause, c->pc, 0) : lx_syscall_entry(c, mem);
}

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    *nr = (uint32_t)c->r[2];
    memcpy(a, c->r + 4, 6 * sizeof *a);
}

void lx_arch_sys_result(rl_ctx *c, int64_t r)
{
    lx_mips_result result = r < 0 ? lx_mips_error(lx_mips_errno((uint32_t)-r)) : lx_mips_success((uint64_t)r);
    c->r[2] = result.v0;
    c->r[7] = result.a3;
}

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    c->r[2] = nr;
    memcpy(c->r + 4, a, 6 * sizeof *a);
}
void lx_arch_sys_begin(rl_ctx *c) { (void)c; }

enum {
    MIPS_NR_RT_SIGACTION = MIPS_SYSCALL_BASE + 13,
    MIPS_NR_TKILL = MIPS_SYSCALL_BASE + 192,
    MIPS_NR_RT_SIGRETURN = MIPS_SYSCALL_BASE + 211,
    MIPS_NR_SET_THREAD_AREA = MIPS_SYSCALL_BASE + (RL_LINUX_MIPS_N32 ? 246 : 242),
    MIPS_SIGUSR1 = 16,
    MIPS_SA_SIGINFO = 8,
    MIPS_SIGSET_BYTES = 16,
    FRAME_INFO = 24,
    FRAME_UC = 152,
    FRAME_GPRS = FRAME_UC + (RL_LINUX_MIPS_N32 ? 24 : 40),
    FRAME_PC = FRAME_GPRS + 576,
    FRAME_FPRS = FRAME_GPRS + 256,
    FRAME_FCSR = FRAME_PC + 8,
    FRAME_MATH = FRAME_FCSR + 4,
    FRAME_MASK = FRAME_GPRS + 600,
    FRAME_BYTES = FRAME_MASK + MIPS_SIGSET_BYTES,
    MIPS_NR_OPEN = MIPS_SYSCALL_BASE + 2,
    MIPS_NR_CLOSE = MIPS_SYSCALL_BASE + 3,
    MIPS_NR_LSEEK = MIPS_SYSCALL_BASE + 8,
    MIPS_NR_MMAP = MIPS_SYSCALL_BASE + 9,
    MIPS_NR_MPROTECT = MIPS_SYSCALL_BASE + 10,
    MIPS_NR_MUNMAP = MIPS_SYSCALL_BASE + 11,
    MIPS_NR_BRK = MIPS_SYSCALL_BASE + 12,
    MIPS_NR_STAT = MIPS_SYSCALL_BASE + 4,
    MIPS_NR_LSTAT = MIPS_SYSCALL_BASE + 6,
    MIPS_NR_GETPID = MIPS_SYSCALL_BASE + 38,
    MIPS_NR_UNAME = MIPS_SYSCALL_BASE + 61,
    MIPS_NR_FCNTL = MIPS_SYSCALL_BASE + 70,
    MIPS_NR_GETTID = MIPS_SYSCALL_BASE + 178,
    MIPS_NR_CLOCK_GETTIME = MIPS_SYSCALL_BASE + (RL_LINUX_MIPS_N32 ? 226 : 222),
    MIPS_NR_NEWFSTATAT = MIPS_SYSCALL_BASE + (RL_LINUX_MIPS_N32 ? 256 : 252),
#if RL_LINUX_MIPS_N32
    MIPS_NR_FCNTL64 = 6212,
    MIPS_NR_CLOCK_GETTIME64 = 6403,
#endif
    MIPS_NR_IOCTL = MIPS_SYSCALL_BASE + 15,
    MIPS_NR_READV = MIPS_SYSCALL_BASE + 18,
    MIPS_NR_WRITEV = MIPS_SYSCALL_BASE + 19,
    MIPS_NR_OPENAT = MIPS_SYSCALL_BASE + (RL_LINUX_MIPS_N32 ? 251 : 247),
};

static uint64_t vm_word(uint64_t v) { return RL_LINUX_MIPS_N32 ? (uint32_t)v : v; }

static int64_t signal_stop(rl_ctx *c, const char *reason)
{
    rl_guest_stop_at(c, MIPS_NAME " signal", c->pc, "%s", reason);
    return LX_PENDING;
}

static int64_t sys_rt_sigaction(rl_ctx *c, const uint64_t a[6])
{
    if (a[3] != MIPS_SIGSET_BYTES)
        return -L_EINVAL;
    int sig = a[0] == L_SIGFPE ? L_SIGFPE : L_SIGUSR1;
    if (a[0] != MIPS_SIGUSR1 && a[0] != L_SIGFPE)
        return signal_stop(c, "unsupported MIPS rt_sigaction signal number");
    lx_sigaction next = {0};
    uint8_t buf[2 * MIPS_WORD + MIPS_SIGSET_BYTES] = {0};
    if (vm_word(a[1])) {
        if (!lx_get(buf, vm_word(a[1]), sizeof buf))
            return -L_EFAULT;
        uint32_t flags = lx_g32(rl_ld32(buf, 0));
        next.handler = RL_LINUX_MIPS_N32 ? lx_g32(rl_ld32(buf, 4)) : lx_g64(rl_ld64(buf, 8));
        if ((flags != MIPS_SA_SIGINFO && (flags || next.handler > L_SIG_IGN)) ||
            rl_ld64(buf, 2 * MIPS_WORD) || rl_ld64(buf, 2 * MIPS_WORD + 8))
            return signal_stop(c, "unsupported MIPS rt_sigaction flags or signal mask");
        next.flags = flags ? L_SA_SIGINFO : 0;
    }
    if (vm_word(a[2])) {
        lx_sigaction old;
        int64_t rc = lx_sigaction_swap(sig, NULL, &old);
        if (rc < 0)
            return rc;
        memset(buf, 0, sizeof buf);
        rl_st32(buf, 0, lx_g32(old.flags ? MIPS_SA_SIGINFO : 0));
        if (RL_LINUX_MIPS_N32)
            rl_st32(buf, 4, lx_g32((uint32_t)old.handler));
        else
            rl_st64(buf, 8, lx_g64(old.handler));
        if (!lx_put(vm_word(a[2]), buf, sizeof buf))
            return -L_EFAULT;
    }
    return vm_word(a[1]) ? lx_sigaction_swap(sig, &next, NULL) : 0;
}

static int64_t sys_memory(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    uint64_t args[6] = {vm_word(a[0]), vm_word(a[1]), vm_word(a[2]), 0, a[4], a[5]};
    if (nr == MIPS_NR_BRK)
        return lx_dispatch(c, mem, NR_brk, args);
    if (nr == MIPS_NR_MUNMAP)
        return lx_dispatch(c, mem, NR_munmap, args);
    if (!lx_mips_mmap_prot(args[2])) {
        rl_guest_stop_at(c, MIPS_NAME " memory protection", c->pc - 4, "unsupported %s memory protection 0x%llx", MIPS_NAME, (unsigned long long)args[2]);
        return LX_PENDING;
    }
    if (nr == MIPS_NR_MPROTECT)
        return lx_dispatch(c, mem, NR_mprotect, args);
    if (!lx_mips_mmap_flags(vm_word(a[3]), &args[3])) {
        rl_guest_stop_at(c, MIPS_NAME " mmap flags", c->pc - 4, "unsupported %s mmap flags 0x%llx", MIPS_NAME, (unsigned long long)vm_word(a[3]));
        return LX_PENDING;
    }
    return lx_dispatch(c, mem, NR_mmap, args);
}

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    switch (nr) {
    case MIPS_NR_GETPID: return lx_dispatch(c, mem, NR_getpid, a);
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
            return signal_stop(c, "unsupported MIPS tkill signal number");
        const uint64_t translated[6] = {a[0], (uint64_t)sig};
        return lx_dispatch(c, mem, NR_tkill, translated);
    }
    case MIPS_NR_RT_SIGRETURN:
        if (!c->signal_frame || vm_word(c->r[29]) != c->signal_frame)
            return signal_stop(c, "MIPS rt_sigreturn does not name the active frame");
        return lx_dispatch(c, mem, NR_rt_sigreturn, a);
    case MIPS_NR_SET_THREAD_AREA:
        c->userlocal = RL_LINUX_MIPS_N32 ? (uint64_t)(int64_t)(int32_t)a[0] : a[0];
        return 0;
    case MIPS_NR_UNAME: return lx_dispatch(c, mem, NR_uname, (uint64_t[6]){vm_word(a[0])});
#if RL_LINUX_MIPS_N32
    case MIPS_NR_CLOCK_GETTIME64:
#endif
    case MIPS_NR_CLOCK_GETTIME:
        lx_ts32 = RL_LINUX_MIPS_N32 && nr == MIPS_NR_CLOCK_GETTIME;
        return lx_dispatch(c, mem, NR_clock_gettime, (uint64_t[6]){a[0], vm_word(a[1])});
#if RL_LINUX_MIPS_N32
    case MIPS_NR_FCNTL64:
#endif
    case MIPS_NR_FCNTL: return lx_mips_fcntl(c, mem, (uint64_t[6]){a[0], a[1], vm_word(a[2])});
    case MIPS_NR_STAT:
    case MIPS_NR_LSTAT:
        return lx_mips_stat(c, mem, (uint32_t)L_AT_FDCWD, vm_word(a[0]), vm_word(a[1]),
                            nr == MIPS_NR_LSTAT ? L_AT_SYMLINK_NOFOLLOW : 0, false, false);
    case MIPS_NR_NEWFSTATAT:
        return lx_mips_stat(c, mem, a[0], vm_word(a[1]), vm_word(a[2]), (uint32_t)a[3], false, false);
    case MIPS_NR_IOCTL: return lx_mips_ioctl(c, mem, a[0], (uint32_t)a[1], vm_word(a[2]));
    case MIPS_NR_OPEN:
        return lx_mips_openat(c, mem, MIPS_NAME, (uint64_t)(int64_t)L_AT_FDCWD, vm_word(a[0]), (uint32_t)a[1], (uint32_t)a[2]);
    case MIPS_NR_OPENAT:
        return lx_mips_openat(c, mem, MIPS_NAME, (uint32_t)a[0], vm_word(a[1]), (uint32_t)a[2], (uint32_t)a[3]);
    case MIPS_NR_CLOSE:
        return lx_mips_file_result(c, MIPS_NAME, lx_dispatch(c, mem, NR_close, a));
    case MIPS_NR_READV:
    case MIPS_NR_WRITEV: {
        const uint64_t args[6] = {a[0], vm_word(a[1]), vm_word(a[2])};
        return lx_mips_file_result(c, MIPS_NAME, lx_dispatch(c, mem, nr == MIPS_NR_READV ? NR_readv : NR_writev, args));
    }
    case MIPS_NR_LSEEK: {
        uint32_t whence = (uint32_t)a[2];
        if (whence == 3 || whence == 4) {
            rl_guest_stop_at(c, MIPS_NAME " seek", c->pc - 4, "unsupported %s seek whence %u", MIPS_NAME, whence);
            return LX_PENDING;
        }
        const uint64_t args[6] = {a[0], a[1], whence};
        return lx_mips_file_result(c, MIPS_NAME, lx_dispatch(c, mem, NR_lseek, args));
    }
    }
    if (nr >= MIPS_NR_MMAP && nr <= MIPS_NR_BRK)
        return sys_memory(c, mem, nr, a);
    const char *name = "unknown";
    const lx_mips_call call = lx_mips_call_id(MIPS_ABI, nr);
    switch (call) {
    case LX_MIPS_READ:
    case LX_MIPS_WRITE: {
        const uint64_t args[6] = {a[0], RL_LINUX_MIPS_N32 ? (uint32_t)a[1] : a[1], RL_LINUX_MIPS_N32 ? (uint32_t)a[2] : a[2]};
        return lx_dispatch(c, mem, call == LX_MIPS_READ ? NR_read : NR_write, args);
    }
    case LX_MIPS_EXIT: return lx_dispatch(c, mem, NR_exit, a);
    case LX_MIPS_EXIT_GROUP: return lx_dispatch(c, mem, NR_exit_group, a);
    case LX_MIPS_FSTAT64_LAYOUT: return lx_mips_stat(c, mem, a[0], 0, vm_word(a[1]), 0, true, false);
    case LX_MIPS_UNMAPPED: break;
    }
    int64_t result;
    if (mips_files(c, mem, MIPS_ABI, nr, a, &result))
        return result;
    rl_guest_stop_at(c, MIPS_NAME " syscall", c->pc - 4, "unsupported %s syscall %u (%s)", MIPS_NAME, nr, name);
    return LX_PENDING;
}

bool lx_arch_traces_path(uint32_t nr) { (void)nr; return false; }
uint64_t lx_arch_trap_bias(void) { return 0; }
uint64_t lx_arch_sp(const rl_ctx *c) { return RL_LINUX_MIPS_N32 ? (uint32_t)c->r[29] : c->r[29]; }
void lx_arch_set_sp(rl_ctx *c, uint64_t sp) { c->r[29] = RL_LINUX_MIPS_N32 ? (uint64_t)(int64_t)(int32_t)sp : sp; }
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
uint64_t lx_arch_frame_place(uint64_t sp) { return (sp - 32 - FRAME_BYTES) & ~UINT64_C(15); }

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    (void)mem;
    uint32_t signo = sig == L_SIGFPE ? L_SIGFPE : MIPS_SIGUSR1;
    if ((sig != L_SIGFPE && (sig != L_SIGUSR1 || (p->code != L_SI_TKILL && p->code != L_SI_USER))) || p->full || act->flags != L_SA_SIGINFO ||
        lx_cur()->altstack_size || lx_cur()->blocked || c->signal_frame)
        return -1;
    uint8_t out[FRAME_BYTES] = {0};
    rl_st32(out, FRAME_INFO, lx_g32(signo));
    rl_st32(out, FRAME_INFO + 4, lx_g32((uint32_t)p->code));
    if (sig == L_SIGFPE) {
        if (RL_LINUX_MIPS_N32)
            rl_st32(out, FRAME_INFO + 12, lx_g32((uint32_t)resume));
        else
            rl_st64(out, FRAME_INFO + 16, lx_g64(resume));
    } else {
        rl_st32(out, FRAME_INFO + (RL_LINUX_MIPS_N32 ? 12 : 16), lx_g32((uint32_t)p->pid));
        rl_st32(out, FRAME_INFO + (RL_LINUX_MIPS_N32 ? 16 : 20), lx_g32(p->uid));
    }
    rl_st32(out, FRAME_UC + 4 * MIPS_WORD, lx_g32(L_SS_DISABLE));
    rl_st64(out, FRAME_PC, lx_g64(resume));
    for (unsigned i = 1; i < 32; ++i)
        rl_st64(out, FRAME_GPRS + 8 * i, lx_g64(c->r[i]));
    for (unsigned i = 0; i < 32; ++i)
        rl_st64(out, FRAME_FPRS + 8 * i, lx_g64(c->f[i]));
    rl_st32(out, FRAME_MATH, lx_g32(3));
    rl_st32(out, FRAME_FCSR, lx_g32(c->fcr31));
    if (!lx_put(frame, out, sizeof out))
        return -1;
    c->signal_frame = frame;
    c->r[4] = signo;
    lx_arch_set_sp(c, frame);
    c->r[5] = c->r[29] + FRAME_INFO;
    c->r[6] = c->r[29] + FRAME_UC;
    c->r[25] = act->handler;
    c->r[31] = (RL_LINUX_MIPS_N32 ? UINT32_C(0xfffff000) : UINT64_C(0xffffff000));
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    for (unsigned i = 1; i < 32; ++i)
        c->r[i] = lx_g64(rl_ld64(mem, frame + FRAME_GPRS + 8 * i));
    for (unsigned i = 0; i < 32; ++i)
        c->f[i] = lx_g64(rl_ld64(mem, frame + FRAME_FPRS + 8 * i));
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
    uint64_t tls = RL_LINUX_MIPS_N32 ? (uint64_t)(int64_t)(int32_t)a[3] : a[3];
    n->userlocal = (flags & L_CLONE_SETTLS) ? tls : c->userlocal;
    n->signal_frame = 0;
    return 0;
}
unsigned lx_arch_clone_ctid_arg(void) { return 4; }
int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    if (flags & L_CLONE_SETTLS)
        c->userlocal = RL_LINUX_MIPS_N32 ? (uint64_t)(int64_t)(int32_t)a[3] : a[3];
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
    uint64_t frame = c->signal_frame;
    int rc = run(c, mem, entry, c->r[31]);
    if (rc == RL_PENDING && c->pend.kind == RL_PEND_RETURN) {
        c->pend.kind = RL_PEND_NONE;
        rc = RL_OK;
    }
    if (rc == RL_OK && frame &&
        (lx_arch_sp(c) != frame || !lx_ok(frame, FRAME_BYTES, RL_VM_R) ||
         rl_ld64(mem, frame + FRAME_MASK) || rl_ld64(mem, frame + FRAME_MASK + 8)))
        return rl_guest_stop_at(c, "MIPS signal", c->pc, "invalid MIPS signal frame or unsupported restored signal mask");
    return rc;
}
int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return run(c, mem, entry, UINT64_MAX); }
const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }
int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6]) { (void)option; (void)a; return -L_EINVAL; }
uint64_t lx_arch_untag(uint64_t a) { return a; }
void lx_arch_untag_as(const lx_px *px) { (void)px; }
void lx_arch_untag_args(uint32_t nr, uint64_t a[6]) { (void)nr; (void)a; }
