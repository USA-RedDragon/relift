/**
 * @file w65c816.c
 * @brief The 65C816 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss report that names the address, E, M and X of the
 * block that has no lifted code, undefined instruction and trap reports, STP
 * and WAI (docs/abi.md section 13), the interrupt entry and return hooks, the
 * bus cycle observers of traced builds, the thread entry and register
 * summaries for crash reports.
 */
#include "w65c816.h"

#include <stdio.h>

#define LINE_BIT(l) (1u << (l))
#define LINES_ALL                                                                                                  \
    (LINE_BIT(RL_W65C816_LINE_IRQ) | LINE_BIT(RL_W65C816_LINE_NMI) | LINE_BIT(RL_W65C816_LINE_ABORT) |            \
     LINE_BIT(RL_W65C816_LINE_RESET))
#define PEND_ALL (RL_W65C816_PEND_IRQ | RL_W65C816_PEND_NMI | RL_W65C816_PEND_ABORT | RL_W65C816_PEND_RESET)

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

void rl_w65c816_stp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "w65c816", "STP on a thread without a scheduler clock and interrupt inputs");
        end_budget(c);
        return;
    }
    c->state = RL_W65C816_STOP;
    if (!(pending(c) & RL_W65C816_PEND_RESET)) {
        rl_sched_set_mask(k, LINE_BIT(RL_W65C816_LINE_RESET));
        int woke = rl_sched_halt(k);
        rl_sched_set_mask(k, LINES_ALL);
        if (!woke)
            (void)rl_guest_fatal(c, "w65c816", "STP with no RESET that can restart the CPU");
    }
    rl_sched_break(k);
}

void rl_w65c816_wai(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        (void)rl_guest_fatal(c, "w65c816", "WAI on a thread without a scheduler clock and interrupt inputs");
        end_budget(c);
        return;
    }
    if (!pending(c)) {
        rl_sched_set_mask(k, LINES_ALL);
        c->state = RL_W65C816_WAIT;
        int woke = rl_sched_halt(k);
        c->state = RL_W65C816_RUN;
        if (!woke)
            (void)rl_guest_fatal(c, "w65c816", "WAI with no interrupt that can wake the CPU");
    }
    rl_sched_break(k);
}

void rl_w65c816_idle(rl_ctx *c, uint8_t *mem, uint32_t on, uint32_t addr, uint32_t kind)
{
    (void)mem;
    if (c->bus && c->bus->idle)
        c->bus->idle(c->bus->opaque, on, addr & 0xFFFFFFu, kind);
}

void rl_w65c816_cycle(rl_ctx *c, uint8_t *mem, uint32_t kind)
{
    (void)mem;
    if (c->bus && c->bus->cycle)
        c->bus->cycle(c->bus->opaque, kind);
}

void rl_w65c816_set_bus(rl_ctx *c, const rl_w65c816_bus *bus) { c->bus = bus; }

/** @brief The mode bits next runs in: its mode field, or E, M and X of c when it has none. */
static uint32_t mode_of(const rl_ctx *c, uint64_t next)
{
    if (next & RL_W65C816_MODE_SET)
        return (uint32_t)(next >> RL_W65C816_MODE_SHIFT) & 7u;
    return rl_w65c816_mode(c);
}

static uint64_t enter(rl_ctx *c, uint64_t next, uint32_t bit, uint32_t kind)
{
    ack(c, bit);
    c->ret = (uint32_t)(next & 0xFFFFFFu);
    return rl_w65c816_entry(kind, mode_of(c, next));
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    rl_pending *p = &rl_common(c)->pend;
    if (p->kind == RL_PEND_EXIT_PROCESS)
        return RL_IRQ_REDIRECT;
    uint8_t pend = pending(c);
    if (pend & RL_W65C816_PEND_RESET) {
        uint64_t to = enter(c, next, RL_W65C816_PEND_RESET, RL_W65C816_ENTRY_RESET);
        c->state = RL_W65C816_RUN;
        p->kind = RL_PEND_REDIRECT;
        p->pc = to;
        p->sp = RL_SP_NONE;
        p->code = 0;
        return RL_IRQ_REDIRECT;
    }
    if (c->state == RL_W65C816_STOP)
        return RL_NO_IRQ;
    if (pend & RL_W65C816_PEND_ABORT)
        return enter(c, next, RL_W65C816_PEND_ABORT, RL_W65C816_ENTRY_ABORT);
    if (pend & RL_W65C816_PEND_NMI)
        return enter(c, next, RL_W65C816_PEND_NMI, RL_W65C816_ENTRY_NMI);
    if (!(pend & RL_W65C816_PEND_IRQ))
        return RL_NO_IRQ;
    if (c->fi) {
        rl_sched_cpu *k = clock_of(c);
        if (k)
            rl_sched_break(k);
        return RL_NO_IRQ;
    }
    return enter(c, next, RL_W65C816_PEND_IRQ, RL_W65C816_ENTRY_IRQ);
}

/** @brief The block RTI returned to: the address it pulled from the stack below S, in the mode it left. */
static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    uint32_t addr;
    if (c->fe) {
        uint8_t lo = mem[0x100u | (uint8_t)(c->s - 1u)];
        uint8_t hi = mem[0x100u | (uint8_t)c->s];
        addr = (uint32_t)lo | (uint32_t)hi << 8;
    } else {
        uint8_t lo = mem[(uint16_t)(c->s - 2u)];
        uint8_t hi = mem[(uint16_t)(c->s - 1u)];
        uint8_t bank = mem[c->s];
        addr = (uint32_t)lo | (uint32_t)hi << 8 | (uint32_t)bank << 16;
    }
    return rl_w65c816_block(addr, rl_w65c816_mode(c));
}

rl_irq_hook *rl_w65c816_irq_hook(void) { return irq_enter; }

int rl_w65c816_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_w65c816_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, LINES_ALL);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    return 0;
}

int rl_w65c816_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    return rl_run_from(c, mem, pc);
}

const char *rl_w65c816_flags_str(uint8_t p, int e, char *buf)
{
    static const char native[8] = {'N', 'V', 'M', 'X', 'D', 'I', 'Z', 'C'};
    static const char emulation[8] = {'N', 'V', '1', 'B', 'D', 'I', 'Z', 'C'};
    const char *names = e ? emulation : native;
    for (unsigned i = 0; i < 8; i++)
        buf[i] = p & (0x80u >> i) ? names[i] : '-';
    buf[8] = 0;
    return buf;
}

const char *rl_w65c816_block_str(uint64_t a, char *buf, size_t n)
{
    static const char *const kinds[4] = {"IRQ", "NMI", "ABORT", "RESET"};
    if (!(a & RL_W65C816_MODE_SET) || a >> 29) {
        snprintf(buf, n, "0x%llx (no mode field)", (unsigned long long)a);
        return buf;
    }
    unsigned m = (unsigned)(a >> RL_W65C816_MODE_SHIFT) & 7u;
    unsigned e = m >> 2 & 1u, mm = m >> 1 & 1u, x = m & 1u;
    if (a & RL_W65C816_ENTRY) {
        unsigned kind = (unsigned)(a & 0xFFFFFFu);
        if (kind < 4)
            snprintf(buf, n, "entry %s E%u M%u X%u", kinds[kind], e, mm, x);
        else
            snprintf(buf, n, "entry 0x%x E%u M%u X%u", kind, e, mm, x);
    } else {
        snprintf(buf, n, "%02x:%04x E%u M%u X%u", (unsigned)(a >> 16 & 0xFFu), (unsigned)(a & 0xFFFFu), e, mm, x);
    }
    return buf;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    static const char *const states[4] = {"", ", waiting (WAI)", ", stopped (STP)", ""};
    char fl[9], at[48];
    uint8_t p = rl_w65c816_p(c);
    snprintf(buf, n, "a %04x, x %04x, y %04x, s %04x, d %04x, db %02x, p %02x %s, e %u, ret %06x, pc %s%s", c->a, c->x,
             c->y, c->s, c->d, c->db, p, rl_w65c816_flags_str(p, c->fe, fl), c->fe & 1u, (unsigned)c->ret,
             rl_w65c816_block_str(c->pc, at, sizeof at), states[c->state & 3u]);
}

static uint8_t peek(uint32_t a)
{
    uint8_t v = 0;
    return rl_report_peek(a & 0xFFFFFFu, &v, 1) ? v : 0;
}

/**
 * @brief The call that missed, from the return address it pushed: JSL pushed
 * K and the address of its last byte (4 bytes), JSR the address of its last
 * byte in the target's bank (3 bytes). The site keeps the target's mode
 * field, as neither changes E, M or X.
 */
static uint64_t call_site(const rl_ctx *c)
{
    uint32_t s1, s2, s3;
    if (c->fe) {
        s1 = 0x100u | (uint8_t)(c->s + 1u);
        s2 = 0x100u | (uint8_t)(c->s + 2u);
        s3 = 0x100u | (uint8_t)(c->s + 3u);
    } else {
        s1 = (uint16_t)(c->s + 1u);
        s2 = (uint16_t)(c->s + 2u);
        s3 = (uint16_t)(c->s + 3u);
    }
    uint32_t mode = (uint32_t)(c->pc >> RL_W65C816_MODE_SHIFT) & 7u;
    uint32_t pc16 = (uint32_t)peek(s1) | (uint32_t)peek(s2) << 8;
    uint32_t far = (uint32_t)peek(s3) << 16 | (uint16_t)(pc16 - 3u);
    if (peek(far) == 0x22)
        return rl_w65c816_block(far, mode);
    uint32_t near = (uint32_t)(c->pc & 0xFF0000u) | (uint16_t)(pc16 - 2u);
    uint8_t op = peek(near);
    if (op == 0x20 || op == 0xFC)
        return rl_w65c816_block(near, mode);
    return RL_SITE_NONE;
}

static int report_miss(rl_ctx *c, const rl_miss_info *m)
{
    char at[48], what[160];
    rl_w65c816_block_str(m->target, at, sizeof at);
    snprintf(what, sizeof what, "no lifted block for %s (block 0x%llx)", at, (unsigned long long)m->target);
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

static void ctx_init(rl_ctx *c)
{
    c->fe = 1;
    c->fm = 1;
    c->fx = 1;
    c->fi = 1;
    c->s = 0x01FF;
    c->state = RL_W65C816_RUN;
}

static const rl_cpu_desc g_w65c816 = {
    .name = "w65c816",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_W65C816_COMMON_OFFSET,
    .code_shift = RL_W65C816_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_W65C816_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
    .call_site = call_site,
    .miss_lookup = miss_lookup,
};

const rl_cpu_desc *rl_w65c816_cpu(void) { return &g_w65c816; }

static rl_fn g_miss;

void rl_w65c816_set_miss(rl_fn fn) { g_miss = fn; }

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
    char at[48];
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%06x at %s", insn,
                            rl_w65c816_block_str(pc, at, sizeof at));
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
