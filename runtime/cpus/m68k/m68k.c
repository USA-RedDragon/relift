/**
 * @file m68k.c
 * @brief The 68000 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entries, undefined instruction and trap reports,
 * the interrupt input and the entry and return hooks (docs/abi.md section
 * 13), STOP, RESET and TAS, exceptions the machine raises, the thread entry
 * and register summaries for crash reports, for every m68k variant (a row of
 * RL_M68K_VARIANTS; rl_ctx.variant picks it). It has no interpreter: every
 * instruction, exception and interrupt entry runs as lifted code, and a
 * block the program lacks stops the guest with a report. The entries the core
 * calls by their shared names (rl_dispatch_miss, rl_dispatch_jump_miss,
 * rl_undefined, rl_trap) are the file's last block.
 */
#include "m68k.h"

#include <stdio.h>

static uint32_t addr_mask(const rl_ctx *c) { return (uint32_t)rl_m68k_naming_of(c->variant)->addr_mask; }

static uint64_t entry_of(const rl_ctx *c, uint32_t vector) { return rl_m68k_entry(c->variant, vector); }

static uint64_t halt_of(const rl_ctx *c) { return rl_m68k_halt_at(c->variant); }

static rl_sched_cpu *clock_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->clock : NULL;
}

uint64_t rl_m68k_lines_at(uint8_t base, uint8_t ipl, uint8_t nmi_edge)
{
    if (base > RL_M68K_LINE_BASE_MAX)
        return 0;
    uint64_t m = 0;
    for (uint32_t n = (uint32_t)ipl + 1u; n <= 6u; n++)
        m |= 1ull << RL_M68K_LINE(n);
    if (ipl < 7u || nmi_edge)
        m |= 1ull << RL_M68K_LINE(7);
    return m << base;
}

uint64_t rl_m68k_lines(uint8_t ipl, uint8_t nmi_edge) { return rl_m68k_lines_at(0, ipl, nmi_edge); }

static uint64_t wake_mask(const rl_ctx *c, uint8_t ipl)
{
    return rl_m68k_lines_at(c->line_base, ipl, c->nmi_edge) |
           (c->ints ? c->ints->reset_wake_mask : 0);
}

static void update_mask(rl_ctx *c, uint8_t ipl)
{
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_set_mask(k, wake_mask(c, ipl));
}

static void route_lines(rl_sched_cpu *k, uint8_t base)
{
    rl_sched *s = rl_sched_of(k);
    for (uint32_t n = 1; n <= 7u; n++)
        rl_sched_route(s, RL_M68K_LINE_AT(base, n), rl_sched_index(k));
}

int rl_m68k_set_line_base(rl_ctx *c, uint32_t base)
{
    if (base > RL_M68K_LINE_BASE_MAX)
        return -1;
    rl_sched_cpu *k = clock_of(c);
    if (base == c->line_base)
        return 0;
    if (k) {
        rl_sched *s = rl_sched_of(k);
        if (c->irq_level)
            rl_sched_lower(s, RL_M68K_LINE_AT(c->line_base, c->irq_level));
        if (base)
            route_lines(k, (uint8_t)base);
    }
    c->line_base = (uint8_t)base;
    update_mask(c, c->ipl);
    if (k && c->irq_level)
        rl_sched_raise(rl_sched_of(k), RL_M68K_LINE_AT(base, c->irq_level));
    return 0;
}

static int deliverable(const rl_ctx *c, uint8_t ipl)
{
    return c->irq_level > ipl || (c->irq_level == 7u && c->nmi_edge);
}

void rl_m68k_irq(rl_ctx *c, uint32_t level, uint32_t vector)
{
    level &= 7u;
    if (level == 7u && c->irq_level != 7u)
        c->nmi_edge = 1;
    c->irq_level = (uint8_t)level;
    c->irq_vector = vector;
    rl_sched_cpu *k = clock_of(c);
    if (!k)
        return;
    rl_sched *s = rl_sched_of(k);
    for (uint32_t n = 1; n <= 7u; n++)
        if (n != level)
            rl_sched_lower(s, RL_M68K_LINE_AT(c->line_base, n));
    update_mask(c, c->ipl);
    if (level)
        rl_sched_raise(s, RL_M68K_LINE_AT(c->line_base, level));
}

void rl_m68k_stop(rl_ctx *c, uint8_t *mem, uint8_t mask)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k) {
        (void)rl_guest_fatal(c, "m68k", "STOP on a thread without a scheduler clock");
        return;
    }
    mask &= 7u;
    if (deliverable(c, mask)) {
        rl_sched_break(k);
        return;
    }
    rl_sched_set_mask(k, wake_mask(c, mask));
    c->pstate = 1;
    int woke = rl_sched_halt(k);
    if (!woke) {
        (void)rl_guest_fatal(c, "m68k", "STOP with no interrupt that can end it (mask %u)", mask);
        return;
    }
    c->pstate = 0;
    rl_sched_break(k);
}

void rl_m68k_reset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const rl_m68k_ints *m = c->ints;
    if (m && m->reset)
        m->reset(m->opaque);
}

uint8_t rl_m68k_tas(rl_ctx *c, uint8_t *mem, uint32_t addr)
{
    const rl_m68k_ints *m = c->ints;
    addr &= addr_mask(c);
    if (m && m->tas)
        return m->tas(m->opaque, addr);
    uint8_t v = mem[addr];
    mem[addr] = (uint8_t)(v | 0x80u);
    return v;
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    const rl_m68k_ints *m = c->ints;
    if (m && m->reset_requested && m->reset_requested(m->opaque)) {
        c->pstate = c->nmi_edge = 0;
        c->ipl = 7;
        update_mask(c, c->ipl);
        c->pc = entry_of(c, 0);
        c->pend = (rl_pending){.kind = RL_PEND_REDIRECT, .pc = c->pc, .sp = RL_SP_NONE};
        return RL_IRQ_REDIRECT;
    }
    if (!deliverable(c, c->ipl)) {
        update_mask(c, c->ipl);
        return RL_NO_IRQ;
    }
    uint32_t level = c->irq_level;
    if (level == 7u)
        c->nmi_edge = 0;
    uint32_t v = m && m->ack ? m->ack(m->opaque, level) : c->irq_vector;
    if (v == RL_M68K_AUTOVECTOR)
        v = RL_M68K_AUTOVECTOR_BASE + level;
    c->ret = (uint32_t)next;
    c->level = (uint8_t)level;
    c->pstate = 0;
    update_mask(c, (uint8_t)level);
    return entry_of(c, v);
}

static uint32_t popped_pc(const rl_ctx *c, const uint8_t *mem)
{
    uint32_t m = addr_mask(c), a = c->isp - 4u, v = 0;
    for (uint32_t i = 0; i < 4; i++)
        v = v << 8 | mem[(a + i) & m];
    return v & m;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    update_mask(c, c->ipl);
    return popped_pc(c, mem);
}

uint64_t rl_m68k_take(rl_ctx *c, uint8_t *mem)
{
    uint64_t at = c->pc;
    rl_fn fn = rl_dispatch_find_ctx(c, at);
    int r = fn ? (int)fn(c, mem) : rl_core_miss(c, mem, at, 0);
    if (r != RL_OK)
        return RL_PENDING;
    uint64_t to = popped_pc(c, mem);
    c->pc = to;
    fn = rl_dispatch_find_ctx(c, to);
    if (!fn)
        return (uint64_t)rl_core_miss(c, mem, to, 0);
    RL_MUSTTAIL return fn(c, mem);
}

int rl_m68k_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_m68k_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    if (t->ctx->line_base)
        route_lines(k, t->ctx->line_base);
    update_mask(t->ctx, t->ctx->ipl);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    return 0;
}

int rl_m68k_exception(rl_ctx *c, uint8_t *mem, uint32_t vector, uint32_t ret)
{
    c->ret = ret;
    c->level = c->ipl;
    return rl_m68k_run(c, mem, entry_of(c, vector));
}

int rl_m68k_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    return rl_run_from(c, mem, pc);
}

const char *rl_m68k_flags_str(uint16_t sr, char *buf)
{
    static const char names[5] = {'X', 'N', 'Z', 'V', 'C'};
    for (unsigned i = 0; i < 5; i++)
        buf[i] = sr & (0x10u >> i) ? names[i] : '-';
    buf[5] = 0;
    return buf;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    char fl[6];
    uint16_t sr = rl_m68k_sr(c);
    snprintf(buf, n,
             "d0 %08x d1 %08x d2 %08x d3 %08x d4 %08x d5 %08x d6 %08x d7 %08x, a0 %08x a1 %08x a2 %08x a3 %08x a4 %08x "
             "a5 %08x a6 %08x, usp %08x ssp %08x, sr %04x %s, irq %u%s%s",
             c->d0, c->d1, c->d2, c->d3, c->d4, c->d5, c->d6, c->d7, c->a0, c->a1, c->a2, c->a3, c->a4, c->a5, c->a6,
             c->usp, c->isp, sr, rl_m68k_flags_str(sr, fl), c->irq_level, c->pstate == 1 ? ", stopped" : "",
             c->pstate == 2 ? ", halted" : "");
}

static void ctx_init(rl_ctx *c);

#define DESC_ROW(variant, nm, mask, entry, site, xsite)                                                                \
    [variant] = {                                                                                                      \
        .name = nm,                                                                                                    \
        .ctx_size = sizeof(rl_ctx),                                                                                    \
        .ctx_align = _Alignof(rl_ctx),                                                                                 \
        .common_offset = RL_M68K_COMMON_OFFSET,                                                                        \
        .code_shift = RL_M68K_CODE_SHIFT,                                                                              \
        .big_endian = true,                                                                                            \
        .time_offset = RL_M68K_TIME_OFFSET,                                                                            \
        .ctx_init = ctx_init,                                                                                          \
        .describe = describe,                                                                                          \
    },
static const rl_cpu_desc g_desc[] = {RL_M68K_VARIANTS(DESC_ROW)};
#undef DESC_ROW

#define VARIANT_COUNT (sizeof g_desc / sizeof g_desc[0])

static void ctx_init(rl_ctx *c)
{
    c->sr = RL_M68K_SR_S;
    c->ipl = 7;
    const rl_cpu_desc *d = rl_core_cpu();
    for (uint32_t v = 0; v < VARIANT_COUNT; v++)
        if (d == &g_desc[v])
            c->variant = (uint8_t)v;
}

const rl_cpu_desc *rl_m68k_cpu_of(uint32_t variant) { return variant < VARIANT_COUNT ? &g_desc[variant] : NULL; }

const rl_cpu_desc *rl_m68k_cpu(void) { return &g_desc[RL_M68K_VARIANT_68000]; }

const rl_cpu_desc *rl_m68070_cpu(void) { return &g_desc[RL_M68K_VARIANT_68070]; }

const rl_cpu_desc *rl_m68008_cpu(void) { return &g_desc[RL_M68K_VARIANT_68008]; }

int rl_m68k_halt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->pstate = 2;
    return rl_guest_fatal(c, "m68k", "the CPU halted: a fault while it stacked an address or bus error frame");
}

static const char *miss_reason(const rl_ctx *c)
{
    return c->ints && c->ints->miss_reason ? c->ints->miss_reason(c->ints->opaque, c->pc) : NULL;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    if (c->pc == halt_of(c))
        return (uint64_t)rl_m68k_halt(c, mem);
    const char *reason = miss_reason(c);
    if (reason) {
        rl_miss_info m = rl_core_miss_classify(c, c->pc, RL_HOST_RETURN_ADDRESS());
        return (uint64_t)rl_pend_exit_process(c, rl_stop_code_miss(c, "missed code", &m, "%s", reason));
    }
    return rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS());
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    if (c->pc == halt_of(c)) {
        c->pend.pc = 0;
        return (uint64_t)rl_m68k_halt(c, mem);
    }
    rl_miss_info m = {c->pc, c->pend.pc, RL_MISS_JUMP, 0};
    c->pend.pc = 0;
    const char *reason = miss_reason(c);
    if (reason)
        return (uint64_t)rl_pend_exit_process(c, rl_stop_code_miss(c, "missed code", &m, "%s", reason));
    return rl_core_miss_at(c, mem, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc 0x%06llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
