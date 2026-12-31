/**
 * @file mos6502.c
 * @brief The 6502 family CPU layer: the descriptor the core allocates
 * contexts from, the dispatch miss entry, undefined instruction and trap
 * reports, the stops (JAM, WDC STP) and WDC WAI (docs/abi.md section 13), the
 * interrupt entry and return hooks, the thread entry and register summaries
 * for crash reports.
 */
#include "mos6502.h"

#include <stdio.h>

#define LINE_BIT(l) (1u << (l))
#define LINES_ALL (LINE_BIT(RL_MOS6502_LINE_IRQ) | LINE_BIT(RL_MOS6502_LINE_NMI) | LINE_BIT(RL_MOS6502_LINE_RESET))
#define PEND_ALL (RL_MOS6502_PEND_IRQ | RL_MOS6502_PEND_NMI | RL_MOS6502_PEND_RESET)
#define HUC_LINES_ALL (LINES_ALL | LINE_BIT(RL_MOS6502_LINE_TIMER) | LINE_BIT(RL_MOS6502_LINE_IRQ2))
#define HUC_PEND_ALL (PEND_ALL | RL_MOS6502_PEND_TIMER | RL_MOS6502_PEND_IRQ2)

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

static uint8_t pending(const rl_ctx *c)
{
    return c->ints ? (uint8_t)(c->ints->pending(c->ints->opaque) & PEND_ALL) : 0u;
}

static void ack(const rl_ctx *c, uint32_t bit)
{
    if (c->ints && c->ints->ack)
        c->ints->ack(c->ints->opaque, bit);
}

static void end_budget(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_break(k);
    else
        c->time.budget = 0;
}

void rl_mos6502_jam(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->state = RL_MOS6502_JAMMED;
    if (!clock_of(c))
        (void)rl_guest_fatal(c, "mos6502", "JAM on a thread without a scheduler clock");
    end_budget(c);
}

void rl_mos6502_stp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "mos6502", "STP on a thread without a scheduler clock and interrupt inputs");
        end_budget(c);
        return;
    }
    c->state = RL_MOS6502_STOP;
    if (!(pending(c) & RL_MOS6502_PEND_RESET)) {
        rl_sched_set_mask(k, LINE_BIT(RL_MOS6502_LINE_RESET));
        int woke = rl_sched_halt(k);
        rl_sched_set_mask(k, LINES_ALL);
        if (!woke)
            (void)rl_guest_fatal(c, "mos6502", "STP with no RESET that can restart the CPU");
    }
    rl_sched_break(k);
}

void rl_mos6502_wai(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "mos6502", "WAI on a thread without a scheduler clock and interrupt inputs");
        end_budget(c);
        return;
    }
    if (!pending(c)) {
        rl_sched_set_mask(k, LINES_ALL);
        c->state = RL_MOS6502_WAIT;
        int woke = rl_sched_halt(k);
        c->state = RL_MOS6502_RUN;
        if (!woke)
            (void)rl_guest_fatal(c, "mos6502", "WAI with no interrupt that can wake the CPU");
    }
    rl_sched_break(k);
}

void rl_mos6502_poll(rl_ctx *c, uint8_t *mem, uint8_t i)
{
    (void)mem;
    c->ipoll = (uint8_t)(2u | (i & 1u));
    end_budget(c);
}

/** @brief A lifted sync takes the vector with the old frames gone. Hand-written
 * scheduler clients with a returning entry keep the nested-call contract. */
static uint64_t vector(rl_ctx *c, uint64_t pc)
{
    if (!c->lifted_sync)
        return pc;
    end_budget(c);
    rl_mos6502_redirect(c, pc);
    return RL_IRQ_REDIRECT;
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    uint8_t masked = c->ipoll ? (uint8_t)(c->ipoll & 1u) : c->fi;
    c->ipoll = 0;
    rl_pending *p = &rl_common(c)->pend;
    if (c->state == RL_MOS6502_JAMMED && p->kind != RL_PEND_EXIT_PROCESS) {
        uint16_t at = (uint16_t)next;
        (void)rl_guest_stop_at(c, "jam", at, "JAM opcode 0x%02x at guest pc 0x%04x: the CPU stopped", mem[at], at);
    }
    if (p->kind == RL_PEND_EXIT_PROCESS)
        return RL_IRQ_REDIRECT;
    uint8_t pend = pending(c);
    if (pend & RL_MOS6502_PEND_RESET) {
        ack(c, RL_MOS6502_PEND_RESET);
        c->state = RL_MOS6502_RUN;
        c->ret = (uint16_t)next;
        p->kind = RL_PEND_REDIRECT;
        p->pc = RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET;
        p->sp = RL_SP_NONE;
        p->code = 0;
        return RL_IRQ_REDIRECT;
    }
    if (c->state == RL_MOS6502_STOP)
        return RL_NO_IRQ;
    if (pend & RL_MOS6502_PEND_NMI) {
        ack(c, RL_MOS6502_PEND_NMI);
        c->ret = (uint16_t)next;
        return vector(c, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI);
    }
    if (!(pend & RL_MOS6502_PEND_IRQ))
        return RL_NO_IRQ;
    if (masked) {
        rl_sched_cpu *k = clock_of(c);
        if (k)
            rl_sched_break(k);
        return RL_NO_IRQ;
    }
    ack(c, RL_MOS6502_PEND_IRQ);
    c->ret = (uint16_t)next;
    return vector(c, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ);
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    uint8_t lo = mem[0x100u | (uint8_t)(c->s - 1u)];
    uint8_t hi = mem[0x100u | c->s];
    return (uint64_t)lo | (uint64_t)hi << 8;
}

rl_irq_hook *rl_mos6502_irq_hook(void) { return irq_enter; }

uint64_t rl_huc6280_irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    uint8_t masked = c->ipoll ? (uint8_t)(c->ipoll & 1u) : c->fi;
    c->ipoll = 0;
    rl_pending *p = &rl_common(c)->pend;
    if (p->kind == RL_PEND_EXIT_PROCESS)
        return RL_IRQ_REDIRECT;
    uint8_t pend = c->ints ? (uint8_t)(c->ints->pending(c->ints->opaque) & HUC_PEND_ALL) : 0u;
    if (pend & RL_MOS6502_PEND_RESET) {
        ack(c, RL_MOS6502_PEND_RESET);
        c->ret = (uint16_t)next;
        p->kind = RL_PEND_REDIRECT;
        p->pc = RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET;
        p->sp = RL_SP_NONE;
        p->code = 0;
        return RL_IRQ_REDIRECT;
    }
    if (pend & RL_MOS6502_PEND_NMI) {
        ack(c, RL_MOS6502_PEND_NMI);
        c->ret = (uint16_t)next;
        return vector(c, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI);
    }
    static const struct {
        uint8_t bit;
        uint8_t entry;
    } order[3] = {{RL_MOS6502_PEND_TIMER, RL_MOS6502_ENTRY_TIMER},
                  {RL_MOS6502_PEND_IRQ, RL_MOS6502_ENTRY_IRQ},
                  {RL_MOS6502_PEND_IRQ2, RL_MOS6502_ENTRY_IRQ2}};
    for (unsigned i = 0; i < 3; i++) {
        if (!(pend & order[i].bit))
            continue;
        if (masked) {
            rl_sched_cpu *k = clock_of(c);
            if (k)
                rl_sched_break(k);
            return RL_NO_IRQ;
        }
        ack(c, order[i].bit);
        c->ret = (uint16_t)next;
        return vector(c, RL_MOS6502_ENTRY + order[i].entry);
    }
    return RL_NO_IRQ;
}

uint64_t rl_huc6280_irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    uint8_t lo = mem[rl_huc6280_phys(c, (uint16_t)(0x2100u | (uint8_t)(c->s - 1u)))];
    uint8_t hi = mem[rl_huc6280_phys(c, (uint16_t)(0x2100u | c->s))];
    return (uint64_t)lo | (uint64_t)hi << 8;
}

int rl_huc6280_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_mos6502_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, HUC_LINES_ALL);
    rl_sched_set_irq(k, rl_huc6280_irq_enter);
    rl_sched_set_irq_return(k, rl_huc6280_irq_return);
    return 0;
}

int rl_mos6502_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_mos6502_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, LINES_ALL);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    return 0;
}

int rl_mos6502_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    return rl_run_from(c, mem, pc);
}

const char *rl_mos6502_flags_str(uint8_t p, char *buf)
{
    static const char names[8] = {'N', 'V', '1', 'B', 'D', 'I', 'Z', 'C'};
    for (unsigned i = 0; i < 8; i++)
        buf[i] = p & (0x80u >> i) ? names[i] : '-';
    buf[8] = 0;
    return buf;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    static const char *const states[4] = {"", ", waiting (WAI)", ", stopped (STP)", ", jammed"};
    char fl[9];
    uint8_t p = rl_mos6502_p(c);
    snprintf(buf, n, "a %02x, x %02x, y %02x, s %02x, p %02x %s, ret %04x, pc %04llx%s", c->a, c->x, c->y, c->s, p,
             rl_mos6502_flags_str(p, fl), c->ret, (unsigned long long)c->pc, states[c->state & 3u]);
}

/** @brief JSR pushed the address of its last byte: the call is the 3-byte JSR two bytes before it. */
static uint64_t call_site(const rl_ctx *c)
{
    uint8_t b[2], op;
    if (!rl_report_peek(0x100u | (uint8_t)(c->s + 1u), &b[0], 1) || !rl_report_peek(0x100u | (uint8_t)(c->s + 2u), &b[1], 1))
        return RL_SITE_NONE;
    uint16_t site = (uint16_t)((b[0] | b[1] << 8) - 2u);
    if (rl_report_peek(site, &op, 1) && op == 0x20)
        return site;
    return RL_SITE_NONE;
}

static void ctx_init(rl_ctx *c)
{
    c->fi = 1;
    c->state = RL_MOS6502_RUN;
}

static const rl_cpu_desc g_mos6502 = {
    .name = "mos6502",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_MOS6502_COMMON_OFFSET,
    .code_shift = RL_MOS6502_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_MOS6502_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
    .call_site = call_site,
};

const rl_cpu_desc *rl_mos6502_cpu(void) { return &g_mos6502; }

static rl_fn g_miss;

void rl_mos6502_set_miss(rl_fn fn) { g_miss = fn; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    if (g_miss)
        RL_MUSTTAIL return g_miss(c, mem);
    return rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS());
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = {c->pc, c->pend.pc, RL_MISS_JUMP, 0};
    c->pend.pc = 0;
    if (g_miss)
        RL_MUSTTAIL return g_miss(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%06x at guest pc 0x%04llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
