/**
 * @file spc700.c
 * @brief The SPC700 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss report that names the address of the block that
 * has no lifted code, undefined instruction and trap reports, SLEEP and STOP
 * through the scheduler halt (docs/abi.md section 13), the RESET hook, the
 * internal cycle observer of traced builds, the thread entry and register
 * summaries for crash reports.
 */
#include "spc700.h"

#include <stdio.h>

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

static uint64_t line_bit(uint32_t line) { return line < 64u ? 1ull << line : 0u; }

static uint64_t reset_bit(const rl_ctx *c) { return c->binding ? line_bit(c->binding->line_reset) : 0u; }

static uint64_t wake_bit(const rl_ctx *c) { return c->binding ? line_bit(c->binding->line_wake) : 0u; }

static void end_budget(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_break(k);
    else
        c->time.budget = 0;
}

/** @brief Moves the clock of k on to the end of the halt round the halt since start is in. */
static void whole_rounds(rl_sched_cpu *k, uint64_t start)
{
    uint64_t part = (rl_sched_cycles(k) - start) % RL_SPC700_HALT_ROUND;
    if (part)
        rl_sched_stall(k, RL_SPC700_HALT_ROUND - part);
}

static void halted(rl_ctx *c, const char *what, uint16_t pc)
{
    char summary[160];
    snprintf(summary, sizeof summary, "%s at 0x%04x: the SPC700 is halted and nothing can %s it", what, pc,
             c->state == RL_SPC700_STOP ? "reset" : "wake");
    rl_report_stop(c, "halted", summary, NULL, NULL, 0);
    (void)rl_pend_exit_thread(c);
}

/** @brief Halts c until a line of want is raised; returns 1 then, 0 when nothing can raise one. */
static int halt(rl_ctx *c, rl_sched_cpu *k, uint64_t want)
{
    uint64_t start = rl_sched_cycles(k);
    rl_sched_set_mask(k, want);
    int woke = rl_sched_pending(k) ? 1 : rl_sched_halt(k);
    rl_sched_set_mask(k, reset_bit(c));
    whole_rounds(k, start);
    return woke;
}

void rl_spc700_sleep(rl_ctx *c, uint8_t *mem, uint16_t pc)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k) {
        (void)rl_guest_fatal(c, "spc700", "SLEEP at 0x%04x on a thread without a scheduler clock", pc);
        end_budget(c);
        return;
    }
    c->state = RL_SPC700_SLEEP;
    if (!halt(c, k, reset_bit(c) | wake_bit(c)))
        halted(c, "SLEEP", pc);
    else if (!(rl_sched_pending(k) & reset_bit(c)))
        c->state = RL_SPC700_RUN;
    rl_sched_break(k);
}

void rl_spc700_stop(rl_ctx *c, uint8_t *mem, uint16_t pc)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k) {
        (void)rl_guest_fatal(c, "spc700", "STOP at 0x%04x on a thread without a scheduler clock", pc);
        end_budget(c);
        return;
    }
    c->state = RL_SPC700_STOP;
    if (!halt(c, k, reset_bit(c)))
        halted(c, "STOP", pc);
    rl_sched_break(k);
}

void rl_spc700_idle(rl_ctx *c, uint8_t *mem, uint32_t on)
{
    (void)mem;
    if (c->bus && c->bus->idle)
        c->bus->idle(c->bus->opaque, on & 1u);
}

void rl_spc700_set_bus(rl_ctx *c, const rl_spc700_bus *bus) { c->bus = bus; }

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    (void)next;
    rl_pending *p = &rl_common(c)->pend;
    if (p->kind == RL_PEND_EXIT_PROCESS || p->kind == RL_PEND_EXIT_THREAD)
        return RL_IRQ_REDIRECT;
    rl_sched_cpu *k = clock_of(c);
    uint64_t bit = reset_bit(c);
    if (!k || !bit || !(rl_sched_pending(k) & bit))
        return RL_NO_IRQ;
    const rl_spc700_binding *b = c->binding;
    rl_sched_lower(rl_sched_of(k), b->line_reset);
    c->state = RL_SPC700_RUN;
    uint16_t to = b->reset ? b->reset(b->opaque, c) : b->reset_pc;
    p->kind = RL_PEND_REDIRECT;
    p->pc = to;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_IRQ_REDIRECT;
}

rl_irq_hook *rl_spc700_irq_hook(void) { return irq_enter; }

int rl_spc700_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_spc700_binding *b)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->binding = b;
    rl_sched_set_mask(k, reset_bit(t->ctx));
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, NULL);
    return 0;
}

int rl_spc700_run(rl_ctx *c, uint8_t *mem, uint16_t pc)
{
    c->pc = pc;
    return rl_run_from(c, mem, pc);
}

const char *rl_spc700_flags_str(uint8_t psw, char *buf)
{
    static const char names[8] = {'N', 'V', 'P', 'B', 'H', 'I', 'Z', 'C'};
    for (unsigned i = 0; i < 8; i++)
        buf[i] = psw & (0x80u >> i) ? names[i] : '-';
    buf[8] = 0;
    return buf;
}

const char *rl_spc700_block_str(uint64_t a, char *buf, size_t n)
{
    if (a >> 16)
        snprintf(buf, n, "0x%llx (not a 16-bit address)", (unsigned long long)a);
    else
        snprintf(buf, n, "0x%04x", (unsigned)a);
    return buf;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    static const char *const states[4] = {"", ", halted (SLEEP)", ", halted (STOP)", ""};
    char fl[9], at[40];
    uint8_t psw = rl_spc700_psw(c);
    snprintf(buf, n, "a %02x, x %02x, y %02x, sp %02x, psw %02x %s, pc %s%s", c->a, c->x, c->y, c->sp, psw,
             rl_spc700_flags_str(psw, fl), rl_spc700_block_str(c->pc, at, sizeof at), states[c->state & 3u]);
}

static uint8_t peek(uint32_t a)
{
    uint8_t v = 0;
    return rl_report_peek(a & 0xFFFFu, &v, 1) ? v : 0;
}

/**
 * @brief The call that missed, from the return address it pushed (high byte
 * first, so the low byte is at SP+1): CALL is three bytes, PCALL two and
 * TCALL one before it.
 */
static uint64_t call_site(const rl_ctx *c)
{
    uint32_t lo = peek(0x100u | (uint8_t)(c->sp + 1u));
    uint32_t hi = peek(0x100u | (uint8_t)(c->sp + 2u));
    uint16_t ret = (uint16_t)(lo | hi << 8);
    uint16_t call = (uint16_t)(ret - 3u), pcall = (uint16_t)(ret - 2u), tcall = (uint16_t)(ret - 1u);
    if (peek(call) == 0x3F)
        return call;
    if (peek(pcall) == 0x4F)
        return pcall;
    if ((peek(tcall) & 0x0Fu) == 0x01)
        return tcall;
    return RL_SITE_NONE;
}

static int report_miss(rl_ctx *c, const rl_miss_info *m)
{
    char at[40], what[120];
    rl_spc700_block_str(m->target, at, sizeof at);
    snprintf(what, sizeof what, "no lifted block for %s", at);
    rl_report_stop(c, "missed code", what, m, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

static uint64_t miss_entry(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_miss_info m = rl_core_miss_classify(c, c->pc, 0);
    return (uint64_t)report_miss(c, &m);
}

static rl_fn miss_lookup(rl_ctx *c, uint64_t target)
{
    c->pc = target;
    return miss_entry;
}

/** @brief The registers as ares powers the core on: A, X and Y 0, SP 0xEF, PSW 0x02. */
static void ctx_init(rl_ctx *c)
{
    c->sp = 0xEF;
    c->fz = 1;
    c->state = RL_SPC700_RUN;
}

static const rl_cpu_desc g_spc700 = {
    .name = "spc700",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_SPC700_COMMON_OFFSET,
    .code_shift = RL_SPC700_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_SPC700_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
    .call_site = call_site,
    .miss_lookup = miss_lookup,
};

const rl_cpu_desc *rl_spc700_cpu(void) { return &g_spc700; }

static rl_fn g_miss;

void rl_spc700_set_miss(rl_fn fn) { g_miss = fn; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    if (g_miss)
        RL_MUSTTAIL return g_miss(c, mem);
    rl_miss_info m = rl_core_miss_classify(c, c->pc, RL_HOST_RETURN_ADDRESS());
    return (uint64_t)report_miss(c, &m);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = {c->pc, c->pend.pc, RL_MISS_JUMP, 0};
    c->pend.pc = 0;
    if (g_miss)
        RL_MUSTTAIL return g_miss(c, mem);
    return (uint64_t)report_miss(c, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    char at[40];
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%06x at %s", insn,
                            rl_spc700_block_str(pc, at, sizeof at));
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
