/**
 * @file m6809.c
 * @brief The 6809 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entry, undefined instruction and trap reports, the
 * waits of CWAI and SYNC (docs/abi.md section 13), the interrupt entry and
 * return hooks, the thread entry and register summaries for crash reports.
 */
#include "m6809.h"

#include <stdio.h>

#define LINE_BIT(l) (1u << (l))
#define LINES_ALL                                                                                                  \
    (LINE_BIT(RL_M6809_LINE_IRQ) | LINE_BIT(RL_M6809_LINE_FIRQ) | LINE_BIT(RL_M6809_LINE_NMI) |                   \
     LINE_BIT(RL_M6809_LINE_RESET))
#define PEND_ALL (RL_M6809_PEND_IRQ | RL_M6809_PEND_FIRQ | RL_M6809_PEND_NMI | RL_M6809_PEND_RESET)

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

/** @brief The inputs the CPU takes now: RESET and NMI always, FIRQ while F is clear, IRQ while I is clear. */
static uint8_t takeable(const rl_ctx *c, uint8_t pend)
{
    uint8_t ok = RL_M6809_PEND_RESET | RL_M6809_PEND_NMI;
    if (!c->ff)
        ok |= RL_M6809_PEND_FIRQ;
    if (!c->fi)
        ok |= RL_M6809_PEND_IRQ;
    return pend & ok;
}

static uint64_t lines_of(uint8_t pend_mask)
{
    uint64_t m = 0;
    if (pend_mask & RL_M6809_PEND_IRQ)
        m |= LINE_BIT(RL_M6809_LINE_IRQ);
    if (pend_mask & RL_M6809_PEND_FIRQ)
        m |= LINE_BIT(RL_M6809_LINE_FIRQ);
    if (pend_mask & RL_M6809_PEND_NMI)
        m |= LINE_BIT(RL_M6809_LINE_NMI);
    if (pend_mask & RL_M6809_PEND_RESET)
        m |= LINE_BIT(RL_M6809_LINE_RESET);
    return m;
}

/** @brief Waits until an input in want is asserted; 0 when nothing can raise one. */
static int wait_for(rl_ctx *c, rl_sched_cpu *k, uint8_t want)
{
    rl_sched_set_mask(k, lines_of(want));
    int woke = 1;
    while (!(pending(c) & want)) {
        if (!rl_sched_halt(k)) {
            woke = 0;
            break;
        }
    }
    rl_sched_set_mask(k, LINES_ALL);
    return woke;
}

uint16_t rl_m6809_wait_cwai(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "m6809", "CWAI on a thread without a scheduler clock and interrupt inputs");
        end_budget(c);
        return RL_M6809_VEC_RESET;
    }
    uint8_t want = (uint8_t)(takeable(c, PEND_ALL));
    c->state = RL_M6809_CWAITING;
    int woke = wait_for(c, k, want);
    c->state = RL_M6809_RUN;
    end_budget(c);
    if (!woke) {
        (void)rl_guest_fatal(c, "m6809", "CWAI with no interrupt that can wake the CPU");
        return RL_M6809_VEC_RESET;
    }
    uint8_t got = pending(c) & want;
    uint32_t bit;
    uint16_t vec;
    if (got & RL_M6809_PEND_RESET) {
        bit = RL_M6809_PEND_RESET;
        vec = RL_M6809_VEC_RESET;
        c->dp = 0;
    } else if (got & RL_M6809_PEND_NMI) {
        bit = RL_M6809_PEND_NMI;
        vec = RL_M6809_VEC_NMI;
    } else if (got & RL_M6809_PEND_FIRQ) {
        bit = RL_M6809_PEND_FIRQ;
        vec = RL_M6809_VEC_FIRQ;
    } else {
        bit = RL_M6809_PEND_IRQ;
        vec = RL_M6809_VEC_IRQ;
    }
    ack(c, bit);
    return vec;
}

void rl_m6809_wait_sync(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "m6809", "SYNC on a thread without a scheduler clock and interrupt inputs");
        end_budget(c);
        return;
    }
    c->state = RL_M6809_SYNCING;
    int woke = wait_for(c, k, PEND_ALL);
    c->state = RL_M6809_RUN;
    if (!woke)
        (void)rl_guest_fatal(c, "m6809", "SYNC with no interrupt that can wake the CPU");
    end_budget(c);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    rl_pending *p = &rl_common(c)->pend;
    if (p->kind == RL_PEND_EXIT_PROCESS)
        return RL_IRQ_REDIRECT;
    uint8_t pend = pending(c);
    if (pend & RL_M6809_PEND_RESET) {
        ack(c, RL_M6809_PEND_RESET);
        c->state = RL_M6809_RUN;
        c->pc = (uint16_t)next;
        p->kind = RL_PEND_REDIRECT;
        p->pc = RL_M6809_ENTRY + RL_M6809_ENTRY_RESET;
        p->sp = RL_SP_NONE;
        p->code = 0;
        return RL_IRQ_REDIRECT;
    }
    if (pend & RL_M6809_PEND_NMI) {
        ack(c, RL_M6809_PEND_NMI);
        c->pc = (uint16_t)next;
        return RL_M6809_ENTRY + RL_M6809_ENTRY_NMI;
    }
    if ((pend & RL_M6809_PEND_FIRQ) && !c->ff) {
        ack(c, RL_M6809_PEND_FIRQ);
        c->pc = (uint16_t)next;
        return RL_M6809_ENTRY + RL_M6809_ENTRY_FIRQ;
    }
    if ((pend & RL_M6809_PEND_IRQ) && !c->fi) {
        ack(c, RL_M6809_PEND_IRQ);
        c->pc = (uint16_t)next;
        return RL_M6809_ENTRY + RL_M6809_ENTRY_IRQ;
    }
    if (pend)
        end_budget(c);
    return RL_NO_IRQ;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    uint8_t hi = mem[(uint16_t)(c->s - 2u)];
    uint8_t lo = mem[(uint16_t)(c->s - 1u)];
    return (uint64_t)lo | (uint64_t)hi << 8;
}

rl_irq_hook *rl_m6809_irq_hook(void) { return irq_enter; }

int rl_m6809_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_m6809_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, LINES_ALL);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    return 0;
}

int rl_m6809_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->target = pc;
    return rl_run_from(c, mem, pc);
}

const char *rl_m6809_flags_str(uint8_t cc, char *buf)
{
    static const char names[8] = {'E', 'F', 'H', 'I', 'N', 'Z', 'V', 'C'};
    for (unsigned i = 0; i < 8; i++)
        buf[i] = cc & (0x80u >> i) ? names[i] : '-';
    buf[8] = 0;
    return buf;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    static const char *const states[3] = {"", ", in SYNC", ", in CWAI"};
    char fl[9];
    uint8_t cc = rl_m6809_cc(c);
    snprintf(buf, n, "a %02x, b %02x, dp %02x, x %04x, y %04x, u %04x, s %04x, cc %02x %s, ret %04x, target %04llx%s",
             c->a, c->b, c->dp, c->x, c->y, c->u, c->s, cc, rl_m6809_flags_str(cc, fl), c->pc,
             (unsigned long long)c->target, states[c->state % 3u]);
}

static void ctx_init(rl_ctx *c)
{
    c->fi = 1;
    c->ff = 1;
    c->state = RL_M6809_RUN;
}

static const rl_cpu_desc g_m6809 = {
    .name = "m6809",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_M6809_COMMON_OFFSET,
    .code_shift = RL_M6809_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_M6809_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_m6809_cpu(void) { return &g_m6809; }

static rl_fn g_miss;

void rl_m6809_set_miss(rl_fn fn) { g_miss = fn; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    if (g_miss)
        RL_MUSTTAIL return g_miss(c, mem);
    return rl_core_miss(c, mem, c->target, RL_HOST_RETURN_ADDRESS());
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = {c->target, c->pend.pc, RL_MISS_JUMP, 0};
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
