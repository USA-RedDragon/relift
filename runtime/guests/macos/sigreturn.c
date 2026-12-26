#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdlib.h>
#include <string.h>

enum {
    D_EFAULT = 14,
    D_EINVAL = 22,
    UC_TRAD = 1,
    UC_FLAVOR = 30,
    UC_ONSTACK = 1,
    UC_SIZE = 56,
    UC_SIGMASK = 4,
    UC_MCSIZE = 40,
    UC_MCONTEXT = 48,
    MC_THREAD = 16,
#if defined(RL_MAC_X64)
    MC_SIZE = 712,
    MC_AVX_SIZE = 1032,
    MC_YMMH = MC_THREAD + 168 + 524 + 64,
    MC_PC = MC_THREAD + 128,
    MC_RFLAGS = MC_THREAD + 136,
    MC_FXSAVE = MC_THREAD + 168 + 8,
    RFLAGS_USER = 0x00040dd5,
#else
    MC_SIZE = 816,
    MC_SP = MC_THREAD + 31 * 8,
    MC_PC = MC_THREAD + 32 * 8,
    MC_CPSR = MC_THREAD + 33 * 8,
    MC_NEON = 288,
    MC_FPSR = MC_NEON + 32 * 16,
    MC_FPCR = MC_FPSR + 4,
#endif
};

static _Thread_local bool g_on_alt_stack;

bool mac_on_alt_stack(void) { return g_on_alt_stack; }
void mac_set_alt_stack(bool on) { g_on_alt_stack = on; }

bool mac_sigframe_register(const rl_ctx *c, uint64_t uc, uint64_t token)
{
    mac_sigframe *previous = NULL;
    if (mac.sigframe.owner) {
        previous = malloc(sizeof *previous);
        if (!previous)
            return false;
        *previous = mac.sigframe;
    }
    mac.sigframe = (mac_sigframe){ c, uc, token, previous };
    return true;
}

static void pop_frame(void)
{
    mac_sigframe *previous = mac.sigframe.previous;
    mac.sigframe = previous ? *previous : (mac_sigframe){ 0 };
    free(previous);
}

void mac_sigframe_clear(void)
{
    while (mac.sigframe.owner)
        pop_frame();
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}


bool mac_signal_span(uint64_t at, uint64_t size, unsigned perm)
{
    if (!at || !size || !rl_vm_contains(&mac.vm, at, size))
        return false;
    uint64_t last = at + size - 1;
    for (uint64_t page = at & ~(MAC_PAGE - 1);; page += MAC_PAGE) {
        if (!(rl_vm_query(&mac.vm, page).perm & perm))
            return false;
        if (last - page < MAC_PAGE)
            return true;
    }
}

static bool frame_copyin(void *dst, uint64_t at, size_t size)
{
    if (!mac_signal_span(at, size, RL_VM_R))
        return false;
    rl_vm_kernel_read(&mac.vm, dst, at, size);
    return true;
}

static void restore_mcontext(rl_ctx *c, const uint8_t *mc, size_t size, uint64_t pc)
{
#if defined(RL_MAC_X64)
    static const unsigned order[16] = { RL_X64_RAX, RL_X64_RBX, RL_X64_RCX, RL_X64_RDX, RL_X64_RDI, RL_X64_RSI,
                                        RL_X64_RBP, RL_X64_RSP, RL_X64_R8,  RL_X64_R9,  RL_X64_R10, RL_X64_R11,
                                        RL_X64_R12, RL_X64_R13, RL_X64_R14, RL_X64_R15 };
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    for (unsigned i = 0; i < 16; i++)
        r.r[order[i]] = get64(mc + MC_THREAD + i * 8);
    r.rip = pc;
    r.rflags = (r.rflags & ~(uint64_t)RFLAGS_USER) | (get64(mc + MC_RFLAGS) & RFLAGS_USER);

    rl_x64_regs_set(c, &r);
    rl_x64_fx_set(c, mc + MC_FXSAVE);
    if (size == MC_AVX_SIZE)
        rl_x64_ymmh_set(c, mc + MC_YMMH);
#else
    (void)size;
    memcpy(c->x, mc + MC_THREAD, 31 * 8);
    c->sp = get64(mc + MC_SP);
    c->pc = pc;
    uint32_t cpsr = get32(mc + MC_CPSR);
    for (unsigned i = 0; i < 4; i++)
        c->nzcv[i] = (cpsr >> (31 - i)) & 1u;
    memcpy(c->v, mc + MC_NEON, 32 * 16);
    rl_msr_fpsr(c, get32(mc + MC_FPSR));
    rl_msr_fpcr(c, get32(mc + MC_FPCR));
#endif
}

int mac_sigreturn(rl_ctx *c, const uint64_t a[8], int *pend)
{
    uint32_t style = (uint32_t)a[1];
    if (style == MAC_UC_SET_ALT_STACK || style == MAC_UC_RESET_ALT_STACK) {
        g_on_alt_stack = style == MAC_UC_SET_ALT_STACK;
        return 0;
    }
    if ((style != UC_TRAD && style != UC_FLAVOR) || !c || mac.sigframe.owner != c ||
        a[0] != mac.sigframe.ucontext || a[2] != mac.sigframe.token)
        return D_EINVAL;

    uint8_t uc[UC_SIZE];
#if defined(RL_MAC_X64)
    uint8_t mc[MC_AVX_SIZE];
#else
    uint8_t mc[MC_SIZE];
#endif
    if (!frame_copyin(uc, a[0], sizeof uc))
        return D_EFAULT;

    uint64_t size = get64(uc + UC_MCSIZE);
    if (size != MC_SIZE
#if defined(RL_MAC_X64)
        && size != MC_AVX_SIZE
#endif
    )
        return D_EINVAL;
    if (!frame_copyin(mc, get64(uc + UC_MCONTEXT), (size_t)size))
        return D_EFAULT;
    uint64_t pc = get64(mc + MC_PC);
    if (pc >= (UINT64_C(1) << MAC_VA_BITS))
        return D_EINVAL;
#if !defined(RL_MAC_X64)
    if (pc & 3u)
        return D_EINVAL;
#endif


    if (mac_exc_retry(c, a[0], pc)) {
        pop_frame();
        *pend = 1;
        return 0;
    }
    restore_mcontext(c, mc, (size_t)size, pc);
    mac_set_alt_stack((get32(uc) & UC_ONSTACK) != 0);
    mac_signal_restore_mask(get32(uc + UC_SIGMASK));
    pop_frame();
    rl_common(c)->pend = (rl_pending){ .pc = pc, .sp = RL_SP_NONE, .kind = RL_PEND_REDIRECT };
    *pend = 1;
    return 0;
}
