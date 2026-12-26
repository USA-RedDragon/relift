/**
 * @file v810.c
 * @brief The V810 CPU layer: the descriptor the core allocates contexts from,
 * the dispatch miss entries, undefined instruction and trap reports, the
 * interrupt acceptance (a pending fatal exception, then the NMI unless NP,
 * then a maskable interrupt whose level is at least PSW.I while ID, EP and NP
 * are clear), the return hook of RETI (FEPC after the NMI, else EIPC), HALT,
 * the fatal stop, IN and OUT, the PSW and register summaries for crash
 * reports.
 *
 * The entry blocks themselves (cpus/v810/src/lift, from the Sail model) save
 * the PC and PSW, write ECR and the PSW and go to the handler; this layer only
 * picks which one runs and when. The acceptance rule is the NEC V810 user's
 * manual's and agrees with cpus/v810/sail/v810.sail. All of it is relift's
 * own code.
 */
#include "v810.h"

#include <stdio.h>

#define LINE_BIT (1ull << RL_V810_LINE)

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

void rl_v810_set_psw(rl_ctx *c, uint32_t psw)
{
    c->psw = psw & 0xF00Fu;
    c->fpf = (uint8_t)(psw >> 4 & 0x3Fu);
    c->il = (uint8_t)(psw >> 16 & 0xFu);
}

uint64_t rl_v810_request(const rl_ctx *c, int level, int nmi)
{
    if (c->fatal & RL_V810_FATAL_TAG)
        return RL_V810_ENTRY_PC(RL_V810_ENTRY_FATAL, c->fatal & 0xFFFFu);
    if (nmi && !(c->psw & RL_V810_PSW_NP))
        return RL_V810_ENTRY_PC(RL_V810_ENTRY_NMI, 0);
    if (level >= 0 && level <= 15 && !(c->psw & (RL_V810_PSW_ID | RL_V810_PSW_EP | RL_V810_PSW_NP)) &&
        (unsigned)level >= (c->il & 0xFu))
        return RL_V810_ENTRY_PC(RL_V810_ENTRY_INTERRUPT, (unsigned)level);
    return RL_NO_IRQ;
}

static void read_sources(rl_ctx *c)
{
    const rl_v810_ints *m = c->ints;
    int level = m && m->level ? m->level(m->opaque) : -1;
    c->req = (uint8_t)(level >= 0 && level <= 15 ? level + 1 : 0);
    c->nmi_req = (uint8_t)(m && m->nmi ? m->nmi(m->opaque) != 0 : 0);
}

void rl_v810_update(rl_ctx *c)
{
    read_sources(c);
    rl_sched_cpu *k = clock_of(c);
    if (!k)
        return;
    rl_sched *s = rl_sched_of(k);
    if (c->req || c->nmi_req)
        rl_sched_raise(s, RL_V810_LINE);
    else
        rl_sched_lower(s, RL_V810_LINE);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    if (c->halted == RL_V810_STOPPED)
        return RL_IRQ_REDIRECT;
    read_sources(c);
    uint64_t pc = rl_v810_request(c, (int)c->req - 1, c->nmi_req);
    if (pc == RL_NO_IRQ)
        return RL_NO_IRQ;
    unsigned kind = (unsigned)(pc >> 16 & 0xFu);
    if (kind == RL_V810_ENTRY_FATAL) {
        c->fatal = 0;
        return pc;
    }
    c->ret = (uint32_t)next;
    if (c->depth < 32u) {
        if (kind == RL_V810_ENTRY_NMI)
            c->nmi_stack |= 1u << c->depth;
        else
            c->nmi_stack &= ~(1u << c->depth);
    }
    c->depth++;
    const rl_v810_ints *m = c->ints;
    if (m && m->ack)
        m->ack(m->opaque, kind, (unsigned)(pc & 0xFu));
    return pc;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)mem;
    if (!c->depth)
        return expected;
    c->depth--;
    bool nmi = c->depth < 32u && (c->nmi_stack >> c->depth & 1u);
    rl_v810_update(c);
    return nmi ? c->fepc : c->eipc;
}

rl_irq_hook *rl_v810_irq_hook(void) { return irq_enter; }

int rl_v810_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_v810_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, LINE_BIT);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    rl_v810_update(t->ctx);
    return 0;
}

void rl_v810_halt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (!k || !c->ints) {
        c->halted = RL_V810_STOPPED;
        (void)rl_guest_fatal(c, "v810", "HALT on a thread without a scheduler clock and interrupt sources");
        c->time.budget = 0;
        return;
    }
    c->halted = RL_V810_HALTED;
    for (;;) {
        read_sources(c);
        if (c->wake)
            break;
        if (rl_v810_request(c, (int)c->req - 1, c->nmi_req) != RL_NO_IRQ)
            break;
        if (!rl_sched_halt(k)) {
            c->halted = RL_V810_STOPPED;
            (void)rl_guest_fatal(c, "v810", "HALT with no interrupt that can end it");
            rl_sched_break(k);
            return;
        }
    }
    c->halted = RL_V810_RUNNING;
    c->wake = 0;
    rl_sched_break(k);
}

void rl_v810_wake(rl_ctx *c)
{
    c->wake = 1;
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_raise(rl_sched_of(k), RL_V810_LINE);
}

void rl_v810_fatal(rl_ctx *c, uint8_t *mem)
{
    uint32_t code = mem ? rl_ld32(mem, 0) : 0;
    c->halted = RL_V810_STOPPED;
    (void)rl_guest_fatal(c, "v810", "fatal exception 0x%08x: the CPU stops until reset", code);
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_break(k);
    else
        c->time.budget = 0;
}

static void cache_word_clocks(rl_ctx *c, uint32_t halves) { c->time.budget -= halves ? 4 : 2; }

static uint32_t cache_load(rl_ctx *c, uint32_t addr)
{
    const rl_v810_ints *m = c->ints;
    return m && m->mem_read ? m->mem_read(m->opaque, addr) : 0;
}

static void cache_store(rl_ctx *c, uint32_t addr, uint32_t value)
{
    const rl_v810_ints *m = c->ints;
    if (m && m->mem_write)
        m->mem_write(m->opaque, addr, value);
}

uint32_t rl_v810_icache_miss(rl_v810_icache *k, uint32_t a, uint32_t fill)
{
    uint32_t j = (a >> 2) & (2u * RL_V810_ICACHE_BLOCKS - 1u), i = j >> 1;
    if (k->tag[i] != a >> 10) {
        k->tag[i] = a >> 10;
        k->sub[j ^ 1u] = 0;
    }
    k->sub[j] = (a >> 2) + 1u;
    return fill;
}

static void set_block(rl_v810_icache *k, uint32_t i, uint32_t tag, unsigned valid)
{
    k->tag[i] = tag;
    for (uint32_t s = 0; s < 2u; s++)
        k->sub[2u * i + s] = valid >> s & 1u ? (tag << 8 | i << 1 | s) + 1u : 0;
}

void rl_v810_cache_op(rl_ctx *c, uint8_t *mem, uint32_t v, uint32_t halves)
{
    (void)mem;
    rl_v810_icache *k = c->icache;
    if (!k)
        return;
    uint32_t sa = v & ~0xFFu;
    switch (v & 0x31u) {
    case 0x01u: {
        uint32_t start = v >> 20 & 0xFFFu, count = v >> 8 & 0xFFFu;
        for (uint32_t i = start; i < start + count && i < RL_V810_ICACHE_BLOCKS; i++)
            set_block(k, i, 0, 0);
        break;
    }
    case 0x10u:
        for (uint32_t i = 0; i < RL_V810_ICACHE_BLOCKS; i++)
            for (uint32_t s = 0; s < 2u; s++) {
                uint32_t from = k->tag[i] << 10 | i << 3 | s << 2;
                uint32_t w = rl_v810_icache_valid(k, i) >> s & 1u ? cache_load(c, from) : 0;
                cache_word_clocks(c, halves);
                cache_store(c, sa + i * 8u + s * 4u, w);
            }
        for (uint32_t i = 0; i < RL_V810_ICACHE_BLOCKS; i++) {
            cache_word_clocks(c, halves);
            cache_store(c, sa + 1024u + i * 4u, (k->tag[i] & 0x3FFFFFu) | (uint32_t)rl_v810_icache_valid(k, i) << 22);
        }
        break;
    case 0x20u:
        for (uint32_t i = 0; i < 2u * RL_V810_ICACHE_BLOCKS; i++)
            cache_word_clocks(c, halves);
        for (uint32_t i = 0; i < RL_V810_ICACHE_BLOCKS; i++) {
            cache_word_clocks(c, halves);
            uint32_t t = cache_load(c, sa + 1024u + i * 4u);
            set_block(k, i, t & 0x3FFFFFu, t >> 22 & 3u);
        }
        break;
    default: break;
    }
}

uint32_t rl_v810_in(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t size)
{
    (void)mem;
    const rl_v810_ints *m = c->ints;
    return m && m->in ? m->in(m->opaque, addr, size) : 0;
}

void rl_v810_out(rl_ctx *c, uint8_t *mem, uint32_t addr, uint32_t size, uint32_t value)
{
    (void)mem;
    const rl_v810_ints *m = c->ints;
    if (m && m->out)
        m->out(m->opaque, addr, size, value);
}

void rl_v810_reset(rl_ctx *c, uint32_t pir)
{
    c->psw = RL_V810_PSW_NP;
    c->fpf = 0;
    c->il = 0;
    c->ecr = 0x0000FFF0u;
    c->pir = pir;
    c->tkcw = 0x000000E0u;
    c->fatal = 0;
    c->halted = RL_V810_RUNNING;
    c->depth = 0;
    c->nmi_stack = 0;
}

int rl_v810_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->pc = pc;
    return rl_run_from(c, mem, pc);
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n,
             "r1 %08x r2 %08x sp %08x r4 %08x r5 %08x r6 %08x r7 %08x lp %08x, psw %08x, eipc %08x eipsw %08x "
             "fepc %08x fepsw %08x ecr %08x, ret %08x%s",
             c->r1, c->r2, c->r3, c->r4, c->r5, c->r6, c->r7, c->r31, rl_v810_psw(c), c->eipc, c->eipsw, c->fepc,
             c->fepsw, c->ecr, c->ret,
             c->halted == RL_V810_HALTED ? ", halted" : c->halted == RL_V810_STOPPED ? ", stopped" : "");
}

static void ctx_init(rl_ctx *c) { rl_v810_reset(c, 0x8100u); }

static const rl_cpu_desc g_v810 = {
    .name = "v810",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_V810_COMMON_OFFSET,
    .code_shift = RL_V810_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_V810_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_v810_cpu(void) { return &g_v810; }

static rl_fn g_miss;

void rl_v810_set_miss(rl_fn fn) { g_miss = fn; }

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
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc 0x%08llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
