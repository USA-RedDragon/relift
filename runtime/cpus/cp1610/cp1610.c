/**
 * @file cp1610.c
 * @brief The CP1610 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entry, undefined instruction and trap reports,
 * the INTRM interrupt acceptance (a request while I is set, never at the
 * sync point after an instruction no interrupt may follow), the return
 * hook, HLT, the pins TCI, SIN and BEXT, BUSRQ stalls, reset, and the bus
 * device that maps word addresses onto the machine's callbacks.
 *
 * The rules follow the General Instrument CP-1600 users manual and agree
 * with the Sail model cpus/cp1610/sail/cp1610.sail. All of it is relift's
 * own code.
 */
#include "cp1610.h"

#include <stdio.h>

#define LINE_BIT (1ull << RL_CP1610_LINE_INTRM)

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

uint8_t rl_cp1610_sw(const rl_ctx *c)
{
    return (uint8_t)((c->fs & 1u) << 7 | (c->fz & 1u) << 6 | (c->fo & 1u) << 5 | (c->fc & 1u) << 4);
}

void rl_cp1610_set_sw(rl_ctx *c, uint8_t sw)
{
    c->fs = (uint8_t)(sw >> 7 & 1u);
    c->fz = (uint8_t)(sw >> 6 & 1u);
    c->fo = (uint8_t)(sw >> 5 & 1u);
    c->fc = (uint8_t)(sw >> 4 & 1u);
}

int rl_cp1610_request(const rl_ctx *c, int request) { return request && (c->fi & 1u) && !c->hold; }

static int pin_request(const rl_ctx *c)
{
    const rl_cp1610_ints *m = c->ints;
    return m && m->request ? m->request(m->opaque) != 0 : 0;
}

static void refresh(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_set_mask(k, c->fi & 1u ? LINE_BIT : 0);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    if (c->halt == 1u) {
        c->halt = 2u;
    } else if (c->halt) {
        c->halt = 0;
        (void)rl_guest_stop_at(c, "halt", next, "HLT: the CPU halted before guest pc 0x%04llx",
                               (unsigned long long)next);
        return RL_IRQ_REDIRECT;
    }
    if (!rl_cp1610_request(c, pin_request(c))) {
        refresh(c);
        return RL_NO_IRQ;
    }
    const rl_cp1610_ints *m = c->ints;
    if (m && m->ack)
        m->ack(m->opaque);
    c->pc = (uint16_t)next;
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_set_mask(k, 0);
    return RL_CP1610_ENTRY + RL_CP1610_ENTRY_INTERRUPT;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    refresh(c);
    return rl_ld16(mem, c->r6);
}

int rl_cp1610_sync_hold(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    c->hold = 1;
    int r = rl_sync(c, mem, next);
    c->hold = 0;
    rl_sched_cpu *k = clock_of(c);
    if (k && rl_cp1610_request(c, pin_request(c)))
        rl_sched_break(k);
    return r;
}

rl_irq_hook *rl_cp1610_irq_hook(void) { return irq_enter; }

int rl_cp1610_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_cp1610_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    refresh(t->ctx);
    return 0;
}

void rl_cp1610_hlt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->halt = 1;
}

void rl_cp1610_tci(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const rl_cp1610_ints *m = c->ints;
    if (m && m->tci)
        m->tci(m->opaque);
}

void rl_cp1610_sin(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const rl_cp1610_ints *m = c->ints;
    if (m && m->sin)
        m->sin(m->opaque);
}

uint8_t rl_cp1610_bext(rl_ctx *c, uint8_t *mem, uint8_t line)
{
    (void)mem;
    const rl_cp1610_ints *m = c->ints;
    return m && m->bext ? (uint8_t)(m->bext(m->opaque, (uint8_t)(line & 15u)) != 0) : 0;
}

void rl_cp1610_busrq(rl_ctx *c, uint64_t cycles)
{
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_stall(k, cycles);
    else
        c->time.budget -= (int64_t)cycles;
}

uint64_t rl_cp1610_reset(rl_ctx *c)
{
    c->r0 = c->r1 = c->r2 = c->r3 = c->r4 = c->r5 = c->r6 = 0;
    c->fs = c->fz = c->fo = c->fc = c->fi = 0;
    c->hold = 0;
    c->halt = 0;
    c->pc = 0;
    c->target = 0;
    refresh(c);
    return RL_CP1610_ENTRY + RL_CP1610_ENTRY_RESET;
}

uint64_t rl_cp1610_bus_read(const rl_cp1610_bus *b, uint64_t addr, uint32_t size, uint64_t now)
{
    uint16_t w = b->read ? b->read(b->opaque, (uint16_t)addr, now) : 0xFFFFu;
    return size == 1 ? (uint8_t)w : w;
}

void rl_cp1610_bus_write(const rl_cp1610_bus *b, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    if (b->write)
        b->write(b->opaque, (uint16_t)addr, size == 1 ? (uint8_t)value : (uint16_t)value, now);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    const rl_cp1610_bus_device *bd = d->opaque;
    return rl_cp1610_bus_read(bd->bus, addr, size, now);
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    const rl_cp1610_bus_device *bd = d->opaque;
    rl_cp1610_bus_write(bd->bus, addr, size, value, now);
}

int rl_cp1610_bus_map(rl_sched *s, rl_cp1610_bus_device *d, const rl_cp1610_bus *bus, uint64_t addr, uint64_t words)
{
    memset(d, 0, sizeof *d);
    d->bus = bus;
    d->dev.name = "cp1610-bus";
    d->dev.read = dev_read;
    d->dev.write = dev_write;
    d->dev.opaque = d;
    d->dev.line = RL_LINE_NONE;
    if (rl_sched_add_device(s, &d->dev) != 0)
        return -1;
    return rl_sched_map(s, addr, words, &d->dev, 0);
}

int rl_cp1610_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->target = (uint32_t)pc;
    return rl_run_from(c, mem, pc);
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n, "r0 %04x r1 %04x r2 %04x r3 %04x r4 %04x r5 %04x r6 %04x, sw %02x i %u, ret %04x%s", c->r0, c->r1,
             c->r2, c->r3, c->r4, c->r5, c->r6, rl_cp1610_sw(c), c->fi & 1u, c->pc, c->halt ? ", halted" : "");
}

static void ctx_init(rl_ctx *c) { (void)c; }

static const rl_cpu_desc g_cp1610 = {
    .name = "cp1610",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_CP1610_COMMON_OFFSET,
    .code_shift = RL_CP1610_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_CP1610_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_cp1610_cpu(void) { return &g_cp1610; }

static rl_fn g_miss;

void rl_cp1610_set_miss(rl_fn fn) { g_miss = fn; }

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
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%04x at guest pc 0x%05llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
