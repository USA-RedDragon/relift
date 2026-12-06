/**
 * @file r3000a.c
 * @brief The R3000A CPU layer: the descriptor the core allocates contexts
 * from, COP0 exception entry and RFE, the interrupt line, the load in
 * flight, the return address stack of lifted calls, the run loop, dispatch
 * misses and register summaries for crash reports.
 */
#include "r3000a.h"

#include <stdio.h>

static rl_r3000a_stats g_stats;
static rl_r3000a_lookup_hook *g_lookup_hook;

rl_r3000a_stats *rl_r3000a_get_stats(void) { return &g_stats; }

void rl_r3000a_set_lookup_hook(rl_r3000a_lookup_hook *hook) { g_lookup_hook = hook; }

const char *rl_r3000a_exc_name(uint32_t code)
{
    static const char *const names[32] = {
        [0] = "Int", [4] = "AdEL", [5] = "AdES", [6] = "IBE", [7] = "DBE",
        [8] = "Sys", [9] = "Bp",   [10] = "RI",  [11] = "CpU", [12] = "Ov",
    };
    const char *n = code < 32 ? names[code] : NULL;
    return n ? n : "???";
}

void rl_r3000a_land_load(rl_ctx *c)
{
    if (c->load_reg) {
        c->r[c->load_reg & 31u] = c->load_val;
        c->r[0] = 0;
        c->load_reg = 0;
    }
}

uint32_t rl_r3000a_exception(rl_ctx *c, uint32_t code, uint32_t pc, bool in_delay, uint32_t ce)
{
    g_stats.exceptions++;
    rl_r3000a_land_load(c);
    /* coverage: ps1/modes cop0.cause */
    uint32_t cause = c->cp0_cause & ~(uint32_t)(RL_R3000A_CAUSE_EXC | RL_R3000A_CAUSE_CE | RL_R3000A_CAUSE_BD);
    cause |= (code & 31u) << 2 | (ce & 3u) << 28;
    if (in_delay)
        cause |= RL_R3000A_CAUSE_BD;
    c->cp0_epc = in_delay ? pc - 4u : pc;
    c->cp0_cause = cause;
    uint32_t sr = c->cp0_status;
    c->cp0_status = (sr & ~(uint32_t)RL_R3000A_SR_STACK) | ((sr << 2) & (uint32_t)RL_R3000A_SR_STACK);
    /* coverage: ps1/modes cop0.vector */
    return (sr & RL_R3000A_SR_BEV) ? RL_R3000A_VECTOR_ROM : RL_R3000A_VECTOR_RAM;
}

void rl_r3000a_rfe(rl_ctx *c)
{
    uint32_t sr = c->cp0_status;
    c->cp0_status = (sr & ~0xFu) | ((sr >> 2) & 0xFu);
}

uint32_t rl_r3000a_reset(rl_ctx *c)
{
    c->cp0_status = RL_R3000A_SR_BEV;
    c->cp0_cause = 0;
    c->load_reg = 0;
    c->load_val = 0;
    return RL_R3000A_RESET_VECTOR;
}

bool rl_r3000a_irq_pending(const rl_ctx *c)
{
    /* coverage: ps1/modes cop0.sr */
    if (!(c->cp0_status & RL_R3000A_SR_IEC))
        return false;
    return (c->cp0_cause & c->cp0_status & RL_R3000A_CAUSE_IP) != 0;
}

/** @brief Gives the scheduler the hardware line Status lets in. */
static void irq_mask(rl_ctx *c)
{
    uint32_t st = c->cp0_status;
    bool on = (st & RL_R3000A_SR_IEC) != 0;
    rl_set_irq_mask(c, on ? (st >> 8) & 0x4u : 0u);
}

static void end_budget(rl_ctx *c)
{
    c->time.deadline = c->time.deadline - (uint64_t)c->time.budget;
    c->time.budget = 0;
}

void rl_r3000a_cp0_sync(rl_ctx *c)
{
    irq_mask(c);
    if (rl_r3000a_irq_pending(c))
        end_budget(c);
}

static void set_line(rl_ctx *c, uint32_t ip)
{
    c->cp0_cause = (c->cp0_cause & ~(uint32_t)RL_R3000A_CAUSE_IP2) | (ip & 4u) << 8;
}

void rl_r3000a_set_ip(rl_ctx *c, uint32_t ip)
{
    set_line(c, ip);
    rl_r3000a_cp0_sync(c);
}

/** @brief The frame stack entry of an interrupt entry: its return address with bit 0 set. */
static uint64_t irq_frame(uint64_t next) { return next | 1u; }

uint64_t rl_r3000a_irq_enter(rl_ctx *c, uint64_t next, uint32_t ip)
{
    set_line(c, ip);
    if (!rl_r3000a_irq_pending(c))
        return RL_NO_IRQ;
    g_stats.interrupts++;
    c->time.budget -= 1;
    uint32_t v = rl_r3000a_exception(c, RL_R3000A_EXC_INT, (uint32_t)next, false, 0);
    rl_r3000a_call(c, irq_frame(next));
    c->irq_open++;
    return v;
}

uint32_t rl_r3000a_bad_vaddr(const rl_ctx *c, uint32_t insn)
{
    uint32_t base = c->r[(insn >> 21) & 31u];
    uint32_t off = (uint32_t)(int32_t)(int16_t)(uint16_t)insn;
    return base + off;
}

uint64_t rl_r3000a_guard(rl_ctx *c, uint32_t code, uint32_t pc, uint32_t insn, uint32_t addr)
{
    bool in_delay = (code & RL_R3000A_GUARD_IN_DELAY) != 0;
    uint32_t exc = (code & ~(uint32_t)RL_R3000A_GUARD_IN_DELAY) - RL_R3000A_GUARD_EXC;
    uint32_t ce = exc == RL_R3000A_EXC_CPU ? (insn >> 26) & 3u : 0u;
    if (exc == RL_R3000A_EXC_ADEL || exc == RL_R3000A_EXC_ADES)
        c->cp0_bad_vaddr = addr;
    return rl_r3000a_exception(c, exc, pc, in_delay, ce);
}

uint64_t rl_r3000a_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->depth--;
    g_stats.returns++;
    return RL_OK;
}

uint64_t rl_r3000a_irq_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->depth--;
    c->irq_open--;
    g_stats.returns++;
    return RL_OK;
}

uint64_t rl_r3000a_pending(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_PENDING;
}

int rl_r3000a_redirect(rl_ctx *c, uint64_t pc)
{
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_REDIRECT;
    p->pc = pc;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_PENDING;
}

static int enter(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    rl_fn fn = rl_dispatch_find(pc);
    return fn ? fn(c, mem) : rl_dispatch_miss(c, mem);
}

int rl_r3000a_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    for (;;) {
        c->depth = 0;
        c->irq_open = 0;
        int r = enter(c, mem, pc);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        g_stats.redirects++;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    int k = snprintf(buf, n, "status %08x cause %08x (%s) epc %08x badvaddr %08x", c->cp0_status, c->cp0_cause,
                     rl_r3000a_exc_name(c->cp0_cause >> 2 & 31u), c->cp0_epc, c->cp0_bad_vaddr);
    for (unsigned i = 1; i < 32 && k > 0 && (size_t)k < n; i++)
        k += snprintf(buf + k, n - (size_t)k, ", r%u %08x", i, c->r[i]);
    if (k > 0 && (size_t)k < n)
        snprintf(buf + k, n - (size_t)k, ", hi %08x, lo %08x, pc %08llx, frames %u", c->hi, c->lo,
                 (unsigned long long)c->pc, c->depth);
}

static void ctx_init(rl_ctx *c) { rl_r3000a_reset(c); }

static rl_fn miss_lookup(rl_ctx *c, uint64_t pc) { return g_lookup_hook ? g_lookup_hook(c, pc) : NULL; }

static const rl_cpu_desc g_r3000a = {
    .name = "r3000a",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_R3000A_COMMON_OFFSET,
    .code_shift = RL_R3000A_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_R3000A_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
    .miss_lookup = miss_lookup,
};

const rl_cpu_desc *rl_r3000a_cpu(void) { return &g_r3000a; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_fn f = g_lookup_hook ? g_lookup_hook(c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    g_stats.misses++;
    return rl_core_miss(c, mem, c->pc, (uintptr_t)__builtin_return_address(0));
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_fn f = g_lookup_hook ? g_lookup_hook(c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    g_stats.misses++;
    rl_miss_info m = {c->pc, c->pend.pc, RL_MISS_JUMP, 0};
    c->pend.pc = 0;
    return rl_core_miss_at(c, mem, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc 0x%08llx", insn,
                            (unsigned long long)pc);
}
