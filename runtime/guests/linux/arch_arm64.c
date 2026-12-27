/**
 * @file arch_arm64.c
 * @brief The Linux layer on aarch64: `svc #0` entry with the number in x8 and
 * the arguments in x0 to x5, the frame the arm64 kernel builds (siginfo,
 * ucontext, and the floating point and SIMD state), a 64-bit initial stack,
 * and a 39-bit guest address space.
 */
#include "arch.h"
#include "sys_proc.h"
#include <relift/arm64/pac.h>
#include "gorder.h"
#include "arm64.h"
#include "gdbstub.h"

#include <string.h>

const char lx_arch_name[] = "aarch64";
const unsigned lx_arch_word = 8;
const bool lx_arch_big = false;
const char lx_arch_platform[] = "aarch64";

enum {
    FRAME_INFO = 0,
    FRAME_UC = L_SIGINFO_BYTES,
    UC_STACK = 16,
    UC_SIGMASK = 40,
    UC_FAULT = L_UCONTEXT_MCONTEXT,
    UC_REGS = UC_FAULT + 8,
    UC_SP = UC_REGS + 31 * 8,
    UC_PC = UC_SP + 8,
    UC_PSTATE = UC_PC + 8,
    UC_RESERVED = UC_PSTATE + 16,
    FRAME_BYTES = L_SIGINFO_BYTES + L_UCONTEXT_MCONTEXT + L_SIGCONTEXT_BYTES
};

#define LX_FPSIMD_MAGIC 0x46508001u
#define LX_FPSIMD_SIZE 0x210u

static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = 39,
    .tick_hz = RL_CNTFRQ,
};

int lx_arch_core_init(void) { return rl_core_init(&linux_guest, rl_arm64_cpu()); }

int lx_arch_vm_init(rl_vm *vm)
{
    unsigned bits = 39;
    if (rl_vm_init(vm, bits, 0) != 0) {
        bits = 36;
        if (rl_vm_init(vm, bits, 0) != 0)
            return -1;
    }
    rl_arm64_set_va_bits(bits);
    return 0;
}

bool lx_arch_has_guarded_pages(const rl_linux_program *p) { return p && (p->hwcap2 >> 17 & 1) != 0; }

void lx_arch_set_guarded(uint64_t addr, uint64_t size, bool on) { rl_arm64_set_guarded(addr, size, on); }

void lx_arch_copy_guarded(uint64_t dst, uint64_t src, uint64_t size)
{
    for (uint64_t off = 0; off < size; off += L_PAGE)
        rl_arm64_set_guarded(dst + off, L_PAGE, rl_arm64_guarded(src + off));
}

void lx_arch_install_hooks(void) { rl_arm64_set_safepoint_hook(lx_safepoint); }

bool lx_arch_trampoline(void) { return rl_arm64_trampoline(); }

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    for (int i = 0; i < 6; i++)
        a[i] = c->x[i];
    *nr = (uint32_t)c->x[8];
}

void lx_arch_sys_result(rl_ctx *c, int64_t r) { c->x[0] = (uint64_t)r; }

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    c->x[0] = a[0];
    c->x[8] = nr;
    rl_clrex(&c->excl);
}

void lx_arch_sys_begin(rl_ctx *c) { rl_clrex(&c->excl); }

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6]) { return lx_dispatch(c, mem, nr, a); }

bool lx_arch_traces_path(uint32_t nr) { return nr == NR_openat || nr == NR_newfstatat || nr == NR_faccessat; }

uint64_t lx_arch_trap_bias(void) { return 4; }

int rl_svc(rl_ctx *c, uint8_t *mem, uint32_t imm)
{
    (void)imm;
    return lx_syscall_entry(c, mem);
}

uint64_t lx_arch_sp(const rl_ctx *c) { return c->sp; }

void lx_arch_set_sp(rl_ctx *c, uint64_t sp) { c->sp = sp; }

uint64_t lx_arch_pc(const rl_ctx *c) { return c->pc; }

void lx_arch_set_pc(rl_ctx *c, uint64_t pc) { c->pc = pc; }

uint64_t lx_arch_after_trap(const rl_ctx *c) { return c->pc + 4; }

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    out[0][0] = L_AT_HWCAP;
    out[0][1] = p->hwcap;
    out[1][0] = L_AT_HWCAP2;
    out[1][1] = p->hwcap2;
    out[2][0] = L_AT_MINSIGSTKSZ;
    out[2][1] = L_MINSIGSTKSZ;
    return 3;
}

int lx_arch_map_extra(void) { return 0; }

uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size; }

uint64_t lx_arch_frame_bytes(void) { return FRAME_BYTES; }

uint64_t lx_arch_frame_place(uint64_t sp) { return (sp - FRAME_BYTES) & ~15ull; }

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    uint8_t *f = mem + frame;
    memset(f, 0, FRAME_BYTES);
    lx_pending_siginfo(p, sig, f + FRAME_INFO);
    uint8_t *uc = f + FRAME_UC;
    int32_t ss_flags = lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE);
    memcpy(uc + UC_STACK, &lx_cur()->altstack_sp, 8);
    memcpy(uc + UC_STACK + 8, &ss_flags, 4);
    memcpy(uc + UC_STACK + 16, &lx_cur()->altstack_size, 8);
    memcpy(uc + UC_SIGMASK, &lx_cur()->blocked, 8);
    memcpy(uc + UC_REGS, c->x, 31 * 8);
    memcpy(uc + UC_SP, &c->sp, 8);
    memcpy(uc + UC_PC, &resume, 8);
    uint32_t hdr[2] = { LX_FPSIMD_MAGIC, LX_FPSIMD_SIZE };
    uint32_t fp[2] = { rl_mrs_fpsr(c), (uint32_t)rl_mrs_fpcr(c) };
    memcpy(uc + UC_RESERVED, hdr, 8);
    memcpy(uc + UC_RESERVED + 8, fp, 8);
    for (int i = 0; i < 32; i++)
        memcpy(uc + UC_RESERVED + 16 + 16 * i, &c->v[i], 16);
    c->x[0] = (uint64_t)sig;
    c->x[1] = frame + FRAME_INFO;
    c->x[2] = frame + FRAME_UC;
    c->x[30] = (act->flags & L_SA_RESTORER) ? act->restorer : 0;
    c->sp = frame;
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    uint8_t *uc = mem + frame + FRAME_UC;
    uint64_t new_pc;
    uint32_t fp[2];
    memcpy(&new_pc, uc + UC_PC, 8);
    memcpy(c->x, uc + UC_REGS, 31 * 8);
    memcpy(&c->sp, uc + UC_SP, 8);
    memcpy(fp, uc + UC_RESERVED + 8, 8);
    rl_msr_fpsr(c, fp[0]);
    rl_msr_fpcr(c, fp[1]);
    for (int i = 0; i < 32; i++)
        memcpy(&c->v[i], uc + UC_RESERVED + 16 + 16 * i, 16);
    memcpy(mask, uc + UC_SIGMASK, 8);
    return new_pc;
}

void lx_arch_redirect(rl_ctx *c, uint64_t resume_from) { c->pc = resume_from; }

int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    memcpy(n->x, c->x, sizeof n->x);
    memcpy(n->v, c->v, sizeof n->v);
    n->fpcr = c->fpcr;
    n->fpsr = c->fpsr;
    n->tpidr_el0 = (flags & L_CLONE_SETTLS) ? a[3] : c->tpidr_el0;
    n->x[0] = 0;
    n->x[30] = 0;
    n->sp = a[1] ? a[1] : c->sp;
    return 0;
}

unsigned lx_arch_clone_ctid_arg(void) { return 4; }

int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    if (flags & L_CLONE_SETTLS)
        c->tpidr_el0 = a[3];
    if (a[1])
        c->sp = a[1];
    return 0;
}

void lx_arch_start_regs(rl_ctx *c, uint64_t sp, uint64_t entry)
{
    (void)entry;
    c->sp = sp;
}

int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_call_guest(c, mem, entry); }

int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_call_guest(c, mem, entry); }

#if defined(RL_DEBUG_STUB)
const struct rl_gdb_cpu *lx_arch_gdb(void) { return rl_arm64_gdb(); }
#endif
int rl_rtcode_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t next)
{
    (void)next;
    c->pc = pc;
    if (code == RL_TRAP_UNDEF)
        return rl_undefined_trap(c, mem);
    if (code & RL_TRAP_BRK)
        return rl_brk(c, mem, code & ~(uint32_t)RL_TRAP_BRK);
    return rl_svc(c, mem, code);
}

enum { PR_PAC_RESET_KEYS_ = 54, PR_SET_TAGGED_ADDR_CTRL_ = 55, PR_GET_TAGGED_ADDR_CTRL_ = 56, PR_PAC_SET_ENABLED_KEYS_ = 60, PR_PAC_GET_ENABLED_KEYS_ = 61 };

static bool pac_addr(void) { return lx.prog && (lx.prog->hwcap >> 30 & 1); }

static bool pac_generic(void) { return lx.prog && (lx.prog->hwcap >> 31 & 1); }

static int64_t pac_reset(uint64_t keys)
{
    if (!pac_addr() && !pac_generic())
        return -L_EINVAL;
    if (keys & ~0x1full)
        return -L_EINVAL;
    if (!keys)
        keys = 0x1f;
    lx_mutex_lock(&lx_big);
    int live = lx.live;
    lx_mutex_unlock(&lx_big);
    if (live > 1) {
        rl_report_unknown(0x4c5850414352ull, "linux", "PR_PAC_RESET_KEYS with %d threads: the keys are the process's, so they are kept", live);
        return 0;
    }
    for (int k = 0; k < 5; k++)
        if (keys >> k & 1) {
            uint64_t v[2];
            if (!rl_host_random(v, sizeof v))
                return -L_EINVAL;
            rl_pac_keys[2 * k] = v[0];
            rl_pac_keys[2 * k + 1] = v[1];
        }
    return 0;
}

int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6])
{
    lx_px *px = lx_px_of(lx_cur());
    switch (option) {
    case PR_PAC_RESET_KEYS_:
        if (a[2] || a[3] || a[4])
            return -L_EINVAL;
        return pac_reset(a[1]);
    case PR_PAC_SET_ENABLED_KEYS_: {
        if (a[3] || a[4] || !pac_addr())
            return -L_EINVAL;
        uint64_t keys = a[1], enabled = a[2];
        if ((keys & ~0xfull) || (enabled & ~keys))
            return -L_EINVAL;
        uint8_t off = (uint8_t)((px->pac_disabled & ~keys) | (keys & ~enabled));
        if (off) {
            rl_report_unknown(0x4c5850414345ull, "linux", "PR_PAC_SET_ENABLED_KEYS disabling keys 0x%x: the lifted code authenticates with every key", off);
            return -L_EINVAL;
        }
        px->pac_disabled = 0;
        return 0;
    }
    case PR_PAC_GET_ENABLED_KEYS_:
        if (a[1] || a[2] || a[3] || a[4] || !pac_addr())
            return -L_EINVAL;
        return 0xf & ~px->pac_disabled;
    case PR_SET_TAGGED_ADDR_CTRL_:
        if (a[2] || a[3] || a[4] || (a[1] & ~1ull))
            return -L_EINVAL;
        px->tagged = (uint8_t)a[1];
        return 0;
    case PR_GET_TAGGED_ADDR_CTRL_:
        if (a[1] || a[2] || a[3] || a[4])
            return -L_EINVAL;
        return px->tagged;
    default: return -L_EINVAL;
    }
}

static uint64_t untag_always(uint64_t a) { return (uint64_t)((int64_t)(a << 8) >> 8); }

static _Thread_local const lx_px *g_untag_as;

void lx_arch_untag_as(const lx_px *px) { g_untag_as = px; }

uint64_t lx_arch_untag(uint64_t a)
{
    if (!(a >> 56))
        return a;
    const lx_px *px = g_untag_as ? g_untag_as : lx_px_of(lx_cur());
    return px->tagged ? untag_always(a) : a;
}

void lx_arch_untag_args(uint32_t nr, uint64_t a[6])
{
    switch (nr) {
    case 215:
    case 216:
    case 226:
    case 227:
    case 228:
    case 229:
    case 232:
    case 233:
    case 284:
    case 454:
    case 455:
    case 462: a[0] = untag_always(a[0]); break;
    case 98: {
        a[0] = untag_always(a[0]);
        uint32_t cmd = (uint32_t)a[1] & 127;
        if (cmd == 3 || cmd == 4 || cmd == 5 || cmd == 12)
            a[4] = untag_always(a[4]);
        break;
    }
    default: break;
    }
}
