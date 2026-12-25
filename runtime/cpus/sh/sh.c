/**
 * @file sh.c
 * @brief The SuperH CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entries, undefined instruction and trap reports,
 * the interrupt and NMI inputs with level arbitration against the mask, the
 * entry and return hooks, SLEEP, resets, exceptions the machine raises, the
 * thread entry and register summaries for crash reports. It has no
 * interpreter: every instruction, exception and interrupt entry runs as
 * lifted code, and a block the program lacks stops the guest with a report.
 * The CPU's interrupt request is one scheduler line, raised while a request
 * above the mask (or an NMI) is pending; every sync point asks the entry hook,
 * which reads the mask the block stored.
 */
#include "sh.h"

#include <stdio.h>

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

static uint32_t line_of(const rl_ctx *c)
{
    const rl_sh_ints *m = c->ints;
    return m ? m->line : 0;
}

static uint32_t deliverable_at(const rl_ctx *c, uint32_t mask)
{
    if (c->nmi_edge)
        return 16;
    return c->irq_level > (mask & 15u) ? c->irq_level : 0;
}

uint32_t rl_sh_deliverable(const rl_ctx *c) { return deliverable_at(c, c->imask); }

static void update_line_at(rl_ctx *c, uint32_t mask)
{
    rl_sched_cpu *k = clock_of(c);
    if (!k)
        return;
    rl_sched *s = rl_sched_of(k);
    if (deliverable_at(c, mask))
        rl_sched_raise(s, line_of(c));
    else
        rl_sched_lower(s, line_of(c));
}

static void update_line(rl_ctx *c) { update_line_at(c, c->imask); }

void rl_sh_irq(rl_ctx *c, uint32_t level)
{
    c->irq_level = (uint8_t)(level > 15u ? 15u : level);
    update_line(c);
}

void rl_sh_nmi(rl_ctx *c)
{
    c->nmi_edge = 1;
    update_line(c);
}

static uint32_t rd32(const rl_ctx *c, const uint8_t *mem, uint32_t a)
{
    const rl_sh_ints *m = c->ints;
    if (m && m->read32)
        return m->read32(m->opaque, a);
    const uint8_t *p = mem + a;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

void rl_sh_sleep(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k) {
        (void)rl_guest_fatal(c, "sh", "SLEEP on a thread without a scheduler clock");
        return;
    }
    if (rl_sh_deliverable(c)) {
        rl_sched_break(k);
        return;
    }
    update_line(c);
    c->pstate = 1;
    int woke = rl_sched_halt(k);
    c->pstate = 0;
    if (!woke) {
        (void)rl_guest_fatal(c, "sh", "SLEEP with no interrupt that can end it (mask %u)", c->imask & 15u);
        return;
    }
    rl_sched_break(k);
}

uint64_t rl_sh_irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    uint32_t level = rl_sh_deliverable(c);
    if (!level) {
        update_line(c);
        return RL_NO_IRQ;
    }
    const rl_sh_ints *m = c->ints;
    uint32_t v;
    if (level == 16u) {
        c->nmi_edge = 0;
        v = m && m->ack ? m->ack(m->opaque, 16) : RL_SH_VEC_NMI;
        c->level = 15;
    } else {
        v = m && m->ack ? m->ack(m->opaque, level) : 64u + level / 2u;
        c->level = (uint8_t)level;
    }
    c->ret = (uint32_t)next;
    c->pstate = 0;
    update_line_at(c, c->level);
    return RL_SH_ENTRY_INTERRUPT(v);
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    update_line(c);
    return rd32(c, mem, c->r15 - 8u);
}

int rl_sh_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_sh_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    uint32_t line = ints ? ints->line : 0;
    if (line >= RL_SCHED_LINES)
        return -1;
    rl_sched_route(rl_sched_of(k), line, rl_sched_index(k));
    rl_sched_set_mask(k, 1ull << line);
    rl_sched_set_irq(k, rl_sh_irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    update_line(t->ctx);
    return 0;
}

int rl_sh_exception(rl_ctx *c, uint8_t *mem, uint32_t vector, uint32_t ret)
{
    c->ret = ret;
    c->level = c->imask;
    return rl_sh_run(c, mem, RL_SH_ENTRY_EXCEPTION(vector));
}

uint32_t rl_sh_reset(rl_ctx *c, uint8_t *mem, bool manual)
{
    uint32_t base = manual ? RL_SH_VEC_MANUAL_PC : RL_SH_VEC_POWER_ON_PC;
    c->vbr = 0;
    c->sr = 0;
    c->imask = 15;
    c->pstate = 0;
    c->nmi_edge = 0;
    c->r15 = rd32(c, mem, (base + 1u) * 4u);
    uint32_t pc = rd32(c, mem, base * 4u);
    update_line(c);
    return pc;
}

int rl_sh_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    return rl_run_from(c, mem, pc);
}

const char *rl_sh_flags_str(uint32_t sr, char *buf)
{
    static const char names[4] = {'M', 'Q', 'S', 'T'};
    static const uint32_t bits[4] = {RL_SH_SR_M, RL_SH_SR_Q, RL_SH_SR_S, RL_SH_SR_T};
    for (unsigned i = 0; i < 4; i++)
        buf[i] = sr & bits[i] ? names[i] : '-';
    buf[4] = 0;
    return buf;
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    char fl[5];
    uint32_t sr = rl_sh_sr(c);
    snprintf(buf, n,
             "r0 %08x r1 %08x r2 %08x r3 %08x r4 %08x r5 %08x r6 %08x r7 %08x, r8 %08x r9 %08x r10 %08x r11 %08x "
             "r12 %08x r13 %08x r14 %08x r15 %08x, sr %08x %s mask %u, gbr %08x vbr %08x mach %08x macl %08x pr %08x, "
             "irq %u%s%s",
             c->r0, c->r1, c->r2, c->r3, c->r4, c->r5, c->r6, c->r7, c->r8, c->r9, c->r10, c->r11, c->r12, c->r13, c->r14,
             c->r15, sr, rl_sh_flags_str(sr, fl), c->imask & 15u, c->gbr, c->vbr, c->mach, c->macl, c->pr, c->irq_level,
             c->nmi_edge ? ", nmi" : "", c->pstate == 1 ? ", sleeping" : "");
}

static void ctx_init(rl_ctx *c) { c->imask = 15; }

static const rl_cpu_desc g_sh = {
    .name = "sh",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_SH_COMMON_OFFSET,
    .code_shift = RL_SH_CODE_SHIFT,
    .big_endian = true,
    .time_offset = RL_SH_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_sh_cpu(void) { return &g_sh; }

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { return rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS()); }

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = {c->pc, c->pend.pc, RL_MISS_JUMP, 0};
    c->pend.pc = 0;
    return rl_core_miss_at(c, mem, &m);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%04x at guest pc 0x%08llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
