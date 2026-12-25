/**
 * @file mcs48.c
 * @brief The MCS-48 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entry, undefined instruction and trap reports, the
 * interrupt acceptance (external before timer, none while one is in
 * progress), the return hook of RETR, the event counter's T1 edges and the
 * bus device that maps the lifted code's device addresses onto the
 * machine's callbacks.
 *
 * The timer and its prescaler run in the lifted code (the Sail model's
 * Burn, at the start of each instruction); this layer only counts T1's
 * falling edges while the event counter runs and takes the interrupts. The
 * acceptance rules follow the Intel MCS-48 family user's manual and agree
 * with the Sail model cpus/mcs48/sail/mcs48.sail. All of it is relift's own
 * code.
 */
#include "mcs48.h"

#include <stdio.h>

#define LINE_BIT (1ull << RL_MCS48_LINE_INT)

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

uint8_t rl_mcs48_psw(const rl_ctx *c)
{
    return (uint8_t)((c->cy & 1u) << 7 | (c->ac & 1u) << 6 | (c->f0 & 1u) << 5 | (c->bs & 1u) << 4 | 0x08u |
                     (c->sp & 7u));
}

void rl_mcs48_set_psw(rl_ctx *c, uint8_t psw)
{
    c->cy = (uint8_t)(psw >> 7 & 1u);
    c->ac = (uint8_t)(psw >> 6 & 1u);
    c->f0 = (uint8_t)(psw >> 5 & 1u);
    c->bs = (uint8_t)(psw >> 4 & 1u);
    c->sp = (uint8_t)(psw & 7u);
}

uint8_t rl_mcs48_reg_addr(const rl_ctx *c, unsigned r) { return (uint8_t)((c->bs & 1u ? 0x18u : 0x00u) + (r & 7u)); }

int rl_mcs48_request(const rl_ctx *c, int int_pin)
{
    if (c->iip & 1u)
        return -1;
    if (int_pin && (c->xie & 1u))
        return (int)RL_MCS48_ENTRY_EXTERNAL;
    if ((c->tovf & 1u) && (c->tie & 1u))
        return (int)RL_MCS48_ENTRY_TIMER;
    return -1;
}

void rl_mcs48_count(rl_ctx *c, uint8_t t1)
{
    uint8_t level = t1 ? 1u : 0u;
    if ((c->cen & 1u) && (c->t1h & 1u) && !level) {
        c->t = (uint8_t)(c->t + 1u);
        if (c->t == 0) {
            c->tf = 1;
            if (c->tie & 1u)
                c->tovf = 1;
        }
    }
    c->t1h = level;
}

static int pin_int(const rl_ctx *c)
{
    const rl_mcs48_ints *m = c->ints;
    return m && m->int_pin ? m->int_pin(m->opaque) != 0 : 0;
}

static void refresh(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_set_mask(k, (c->iip & 1u) || !(c->xie & 1u) ? 0 : LINE_BIT);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    const rl_mcs48_ints *m = c->ints;
    if (m && m->t1)
        rl_mcs48_count(c, m->t1(m->opaque));
    int kind = rl_mcs48_request(c, pin_int(c));
    if (kind < 0) {
        refresh(c);
        return RL_NO_IRQ;
    }
    if (m && m->ack)
        m->ack(m->opaque, (unsigned)kind);
    c->pc = (uint16_t)(next & 0xFFFu);
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_set_mask(k, 0);
    return RL_MCS48_ENTRY + (uint64_t)kind;
}

uint16_t rl_mcs48_stack_top(const rl_ctx *c, const uint8_t *mem)
{
    unsigned at = 0x08u + 2u * (c->sp & 7u);
    const uint8_t *ram = mem + RL_MCS48_RAM;
    return (uint16_t)(ram[at] | (unsigned)(ram[at + 1u] & 0x0Fu) << 8);
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    refresh(c);
    return rl_mcs48_stack_top(c, mem);
}

rl_irq_hook *rl_mcs48_irq_hook(void) { return irq_enter; }

int rl_mcs48_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_mcs48_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    refresh(t->ctx);
    return 0;
}

static uint8_t bus_pin(const rl_mcs48_bus *b, unsigned pin, uint64_t now)
{
    return b->test ? (uint8_t)(b->test(b->opaque, pin, now) != 0) : 0;
}

uint64_t rl_mcs48_bus_read(const rl_mcs48_bus *b, uint64_t addr, uint64_t now)
{
    if (addr >= RL_MCS48_XRAM && addr < RL_MCS48_XRAM + 0x100u)
        return b->movx_read ? b->movx_read(b->opaque, (uint8_t)addr, now) : 0xFFu;
    switch (addr) {
    case RL_MCS48_BUS:
    case RL_MCS48_PORT1:
    case RL_MCS48_PORT2: return b->port_in ? b->port_in(b->opaque, (unsigned)(addr - RL_MCS48_BUS), now) : 0xFFu;
    case RL_MCS48_T0: return bus_pin(b, 0, now);
    case RL_MCS48_T1: return bus_pin(b, 1, now);
    case RL_MCS48_INT: return b->int_pin ? (uint8_t)(b->int_pin(b->opaque, now) != 0) : 0;
    default: return 0xFFu;
    }
}

void rl_mcs48_bus_write(const rl_mcs48_bus *b, uint64_t addr, uint8_t value, uint64_t now)
{
    if (addr >= RL_MCS48_XRAM && addr < RL_MCS48_XRAM + 0x100u) {
        if (b->movx_write)
            b->movx_write(b->opaque, (uint8_t)addr, value, now);
        return;
    }
    switch (addr) {
    case RL_MCS48_BUS:
    case RL_MCS48_PORT1:
    case RL_MCS48_PORT2:
        if (b->port_out)
            b->port_out(b->opaque, (unsigned)(addr - RL_MCS48_BUS), value, now);
        break;
    case RL_MCS48_PROG:
        if (b->prog)
            b->prog(b->opaque, value, now);
        break;
    case RL_MCS48_T0CLK:
        if (b->t0_clock)
            b->t0_clock(b->opaque, now);
        break;
    default: break;
    }
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)size;
    const rl_mcs48_bus_device *bd = d->opaque;
    return rl_mcs48_bus_read(bd->bus, addr, now);
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)size;
    const rl_mcs48_bus_device *bd = d->opaque;
    rl_mcs48_bus_write(bd->bus, addr, (uint8_t)value, now);
}

int rl_mcs48_bus_map(rl_sched *s, rl_mcs48_bus_device *d, const rl_mcs48_bus *bus)
{
    memset(d, 0, sizeof *d);
    d->bus = bus;
    d->dev.name = "mcs48-bus";
    d->dev.read = dev_read;
    d->dev.write = dev_write;
    d->dev.opaque = d;
    d->dev.line = RL_LINE_NONE;
    if (rl_sched_add_device(s, &d->dev) != 0)
        return -1;
    return rl_sched_map(s, RL_MCS48_XRAM, RL_MCS48_IO_END - RL_MCS48_XRAM, &d->dev, 0);
}

int rl_mcs48_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->target = (uint16_t)pc;
    return rl_run_from(c, mem, pc);
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n,
             "a %02x psw %02x f1 %u mb %u, t %02x pre %u tf %u tovf %u ten %u cen %u, xie %u tie %u iip %u, p1 %02x "
             "p2 %02x, ret %03x",
             c->a, rl_mcs48_psw(c), c->f1 & 1u, c->mb & 1u, c->t, c->pre & 31u, c->tf & 1u, c->tovf & 1u, c->ten & 1u,
             c->cen & 1u, c->xie & 1u, c->tie & 1u, c->iip & 1u, c->p1, c->p2, c->pc & 0xFFFu);
}

static void ctx_init(rl_ctx *c)
{
    c->p1 = 0xFFu;
    c->p2 = 0xFFu;
}

static const rl_cpu_desc g_mcs48 = {
    .name = "mcs48",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_MCS48_COMMON_OFFSET,
    .code_shift = RL_MCS48_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_MCS48_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_mcs48_cpu(void) { return &g_mcs48; }

static rl_fn g_miss;

void rl_mcs48_set_miss(rl_fn fn) { g_miss = fn; }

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
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%02x at guest pc 0x%03llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
