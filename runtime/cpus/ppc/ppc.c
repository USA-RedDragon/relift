/**
 * @file ppc.c
 * @brief The PowerPC CPU layer: the descriptor the core allocates contexts
 * from, the host entry into lifted code and its return check, dispatch
 * misses, traps and guard slow paths through the guest layer's hook, the
 * time base, the reservation generations and register summaries for crash
 * reports. Guest-neutral: what differs between the Linux guest and the
 * consoles comes in through ppc.h's hooks.
 */
#include "ppc.h"
#include <relift/finish.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t rl_ppc_excl_gen[RL_PPC_EXCL_GENS];

static rl_ppc_trap_hook *g_trap;
static rl_ppc_miss_hook *g_miss;
static rl_ppc_timebase_hook *g_timebase;
static uint64_t g_timebase_hz = 512000000u;
static int (*g_safepoint)(rl_ctx *c, uint8_t *mem);
static rl_ppc_sup_hook *g_sup;
static rl_ppc_stats g_stats;
static int g_trampoline;

void rl_ppc_set_trampoline(int on) { g_trampoline = on != 0; }

bool rl_ppc_trampoline(void) { return g_trampoline != 0; }

void rl_ppc_set_trap_hook(rl_ppc_trap_hook *hook) { g_trap = hook; }

void rl_ppc_set_miss_hook(rl_ppc_miss_hook *hook) { g_miss = hook; }

void rl_ppc_set_timebase_hook(rl_ppc_timebase_hook *hook) { g_timebase = hook; }

void rl_ppc_set_timebase_hz(uint64_t hz) { g_timebase_hz = hz ? hz : 1u; }

void rl_ppc_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem)) { g_safepoint = hook; }

void rl_ppc_set_sup_hook(rl_ppc_sup_hook *hook) { g_sup = hook; }

uint64_t rl_ppc_sup(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a, unsigned cond)
{
    if (!cond)
        return 0;
    if (!g_sup) {
        /* A read gives a value the lifted code goes on with, so there is no
         * pending exit to take here: stop the process. */
        rl_log(RL_LOG_ERROR, "ppc", "supervisor operation %u at guest pc 0x%016llx with no guest layer to take it", op,
               (unsigned long long)c->pc);
        rl_stop("ppc", "supervisor operation %u at guest pc 0x%016llx with no guest layer to take it", op,
                (unsigned long long)c->pc);
    }
    return g_sup(c, mem, op, a);
}

rl_ppc_stats *rl_ppc_get_stats(void) { return &g_stats; }

uint32_t rl_ppc_cr(const rl_ctx *c)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 32; i++)
        v |= (uint32_t)(c->cr[i] & 1u) << (31 - i);
    return v;
}

void rl_ppc_set_cr(rl_ctx *c, uint32_t cr)
{
    for (unsigned i = 0; i < 32; i++)
        c->cr[i] = (uint8_t)(cr >> (31 - i) & 1u);
}

uint32_t rl_ppc_xer(const rl_ctx *c)
{
    return (uint32_t)(c->so & 1u) << 31 | (uint32_t)(c->ov & 1u) << 30 | (uint32_t)(c->ca & 1u) << 29 | (c->xerbc & 0x7Fu);
}

void rl_ppc_set_xer(rl_ctx *c, uint32_t xer)
{
    c->so = xer >> 31 & 1u;
    c->ov = xer >> 30 & 1u;
    c->ca = xer >> 29 & 1u;
    c->xerbc = xer & 0x7Fu;
}

static void ctx_init(rl_ctx *c) { c->time.budget = INT64_MAX; }

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n, "pc 0x%016llx, r1 0x%016llx, lr 0x%016llx", (unsigned long long)c->pc, (unsigned long long)c->r[1],
             (unsigned long long)c->lr);
}

static void regs(const rl_ctx *c, char *buf, size_t n)
{
    size_t k = 0;
    for (int i = 0; i < 32 && k < n; i++) {
        int w = snprintf(buf + k, n - k, "r%-2d %016llx%s", i, (unsigned long long)c->r[i], i % 4 == 3 ? "\n" : "  ");
        if (w < 0)
            break;
        k += (size_t)w;
    }
    if (k < n)
        snprintf(buf + k, n - k, "pc %016llx  lr %016llx  ctr %016llx  cr %08x  xer %08x  fpscr %08x\n",
                 (unsigned long long)c->pc, (unsigned long long)c->lr, (unsigned long long)c->ctr, rl_ppc_cr(c),
                 rl_ppc_xer(c), c->fpscr);
}

/** @brief A computed call (bctrl, blrl) left its return address in LR: the call is the word before it. */
static uint64_t call_site(const rl_ctx *c) { return c->lr >= 4 ? c->lr - 4 : RL_SITE_NONE; }

static const rl_cpu_desc g_ppc = {
    .name = "ppc",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_PPC_COMMON_OFFSET,
    .code_shift = RL_PPC_CODE_SHIFT,
    .big_endian = true,
    .time_offset = offsetof(rl_ctx, time),
    .ctx_init = ctx_init,
    .describe = describe,
    .regs = regs,
    .call_site = call_site,
};

const rl_cpu_desc *rl_ppc_cpu(void) { return &g_ppc; }

int rl_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry)
{
    uint64_t ra = c->lr;
    uint64_t pc = entry;
    uint64_t outer_ra = c->entry_ra;
    uint64_t outer_set = c->entry_set;
    c->entry_ra = ra;
    c->entry_set = 1;
    int result = RL_OK;
    for (;;) {
        c->pc = pc;
        uint64_t to = rl_lookup(c, pc)(c, mem);
        if (to == RL_PENDING && c->pend.kind != RL_PEND_NONE) {
            if (c->pend.kind == RL_PEND_RETURN) {
                c->pend.kind = RL_PEND_NONE;
                break;
            }
            if (c->pend.kind != RL_PEND_REDIRECT) {
                result = RL_PENDING;
                break;
            }
            to = c->pend.pc;
            c->pend.kind = RL_PEND_NONE;
        }
        if (to == ra)
            break;
        pc = to;
    }
    c->pc = ra;
    c->entry_ra = outer_ra;
    c->entry_set = outer_set;
    return result;
}

uint64_t rl_ppc_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        g_stats.elsewhere++;
        c->pc = pc;
        c->pend.pc = to;
        c->pend.code = 0;
        c->pend.sp = RL_SP_NONE;
        c->pend.kind = RL_PEND_REDIRECT;
    }
    return RL_PENDING;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_fn h = g_miss ? g_miss(c, c->pc) : NULL;
    if (h)
        RL_MUSTTAIL return h(c, mem);
    g_stats.misses++;
    rl_miss_info m = rl_core_miss_classify(c, c->pc, RL_HOST_RETURN_ADDRESS());
    rl_fn f = rl_core_miss_load(c, &m, c->fpscr);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    const uint32_t call = c->pend.code == RL_CALL_MARK;
    c->pend.code = 0;
    if (c->entry_set && c->pc == c->entry_ra)
        return c->pc;
    rl_fn h = g_miss ? g_miss(c, c->pc) : NULL;
    if (h) {
        c->pend.pc = 0;
        RL_MUSTTAIL return h(c, mem);
    }
    g_stats.misses++;
    rl_miss_info m = { c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0 };
    c->pend.pc = 0;
    rl_fn f = rl_core_miss_load(c, &m, c->fpscr);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

/** @brief A trap's name for reports. */
static const char *trap_name(uint32_t code)
{
    switch (code) {
    case RL_PPC_TRAP_SC: return "sc";
    case RL_PPC_TRAP_PROGRAM: return "a trap instruction whose condition holds";
    case RL_PPC_TRAP_FP_UNKNOWN: return "an estimate whose value is not known for this CPU";
    case RL_PPC_TRAP_ILLEGAL: return "an instruction illegal in the CPU's state";
    case RL_PPC_TRAP_ALIGNMENT: return "the alignment interrupt";
    case RL_PPC_TRAP_FP_UNAVAILABLE: return "floating-point unavailable";
    default: return "an unknown trap";
    }
}

/** @brief Delivers trap code of the instruction word insn to the guest layer, or stops the guest when it has none. */
static int deliver(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn)
{
    g_stats.traps++;
    rl_clrex(&c->excl);
    if (g_trap)
        return g_trap(c, mem, code, insn);
    return rl_guest_fatal(c, "trap", "%s (0x%x, word 0x%08x) at guest pc 0x%016llx with no guest layer to take it",
                          trap_name(code), code, insn, (unsigned long long)c->pc);
}

int rl_ppc_trap(rl_ctx *c, uint8_t *mem, uint32_t code) { return deliver(c, mem, code, 0); }

int rl_ppc_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint64_t insn)
{
    c->pc = pc;
    return deliver(c, mem, code, (uint32_t)insn);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "unliftable instruction 0x%08x at guest pc 0x%016llx",
                            (uint32_t)insn, (unsigned long long)pc);
}

uint64_t rl_ppc_timebase(rl_ctx *c)
{
    if (g_timebase)
        return g_timebase(c);
    uint64_t ns = rl_guest_clock_ns();
    return (uint64_t)((unsigned __int128)ns * g_timebase_hz / 1000000000u);
}

uint64_t rl_ppc_preempt_resume(rl_ctx *c, uint8_t *mem)
{
    rl_preempt_clear(c);
    uint64_t pc = c->pc;
    if (g_safepoint && g_safepoint(c, mem) != RL_OK)
        return RL_PENDING;
    RL_JUMP(pc, pc);
}