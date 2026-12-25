/**
 * @file f8.c
 * @brief The F8 CPU layer: the descriptor the core allocates contexts from,
 * the dispatch miss entry, undefined instruction and trap reports, the
 * vectored interrupt acceptance (a request while ICB is set, never at the
 * sync point after a privileged instruction), the return hook, and the bus
 * device that maps the ports and the vector onto the machine's callbacks.
 *
 * The acceptance rules follow the Fairchild F8 guide to programming and the
 * 3853 SMI data sheet and agree with the Sail model cpus/f8/sail/f8.sail.
 * All of it is relift's own code.
 */
#include "f8.h"

#include <stdio.h>

#define LINE_BIT (1ull << RL_F8_LINE_INT)

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

uint8_t rl_f8_w(const rl_ctx *c)
{
    return (uint8_t)((c->icb & 1u) << 4 | (c->wo & 1u) << 3 | (c->wz & 1u) << 2 | (c->wc & 1u) << 1 | (c->ws & 1u));
}

void rl_f8_set_w(rl_ctx *c, uint8_t w)
{
    c->ws = (uint8_t)(w & 1u);
    c->wc = (uint8_t)(w >> 1 & 1u);
    c->wz = (uint8_t)(w >> 2 & 1u);
    c->wo = (uint8_t)(w >> 3 & 1u);
    c->icb = (uint8_t)(w >> 4 & 1u);
}

int rl_f8_request(const rl_ctx *c, int request) { return request && (c->icb & 1u) && !c->hold; }

static int pin_request(const rl_ctx *c)
{
    const rl_f8_ints *m = c->ints;
    return m && m->request ? m->request(m->opaque) != 0 : 0;
}

static void refresh(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_set_mask(k, c->icb & 1u ? LINE_BIT : 0);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    if (!rl_f8_request(c, pin_request(c))) {
        refresh(c);
        return RL_NO_IRQ;
    }
    const rl_f8_ints *m = c->ints;
    if (m && m->ack)
        m->ack(m->opaque);
    c->pc = (uint16_t)next;
    rl_sched_cpu *k = clock_of(c);
    if (k)
        rl_sched_set_mask(k, 0);
    return RL_F8_ENTRY + RL_F8_ENTRY_VECTORED;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)mem;
    (void)expected;
    refresh(c);
    return c->pc1;
}

int rl_f8_sync_hold(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    c->hold = 1;
    int r = rl_sync(c, mem, next);
    c->hold = 0;
    rl_sched_cpu *k = clock_of(c);
    if (k && rl_f8_request(c, pin_request(c)))
        rl_sched_break(k);
    return r;
}

rl_irq_hook *rl_f8_irq_hook(void) { return irq_enter; }

int rl_f8_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_f8_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    refresh(t->ctx);
    return 0;
}

uint64_t rl_f8_bus_read(const rl_f8_bus *b, uint64_t addr, uint64_t now)
{
    if (addr >= RL_F8_PORT && addr < RL_F8_PORT + 0x100u)
        return b->port_in ? b->port_in(b->opaque, (uint8_t)(addr - RL_F8_PORT), now) : 0;
    if (addr == RL_F8_VECTOR || addr == RL_F8_VECTOR + 1u) {
        uint16_t v = b->vector ? b->vector(b->opaque, now) : 0xFFFFu;
        return addr == RL_F8_VECTOR ? (uint8_t)v : (uint8_t)(v >> 8);
    }
    return 0xFFu;
}

void rl_f8_bus_write(const rl_f8_bus *b, uint64_t addr, uint8_t value, uint64_t now)
{
    if (addr >= RL_F8_PORT && addr < RL_F8_PORT + 0x100u && b->port_out)
        b->port_out(b->opaque, (uint8_t)(addr - RL_F8_PORT), value, now);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)size;
    const rl_f8_bus_device *bd = d->opaque;
    return rl_f8_bus_read(bd->bus, addr, now);
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)size;
    const rl_f8_bus_device *bd = d->opaque;
    rl_f8_bus_write(bd->bus, addr, (uint8_t)value, now);
}

int rl_f8_bus_map(rl_sched *s, rl_f8_bus_device *d, const rl_f8_bus *bus)
{
    memset(d, 0, sizeof *d);
    d->bus = bus;
    d->dev.name = "f8-bus";
    d->dev.read = dev_read;
    d->dev.write = dev_write;
    d->dev.opaque = d;
    d->dev.line = RL_LINE_NONE;
    if (rl_sched_add_device(s, &d->dev) != 0)
        return -1;
    return rl_sched_map(s, RL_F8_PORT, RL_F8_WINDOW - RL_F8_PORT, &d->dev, 0);
}

int rl_f8_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->target = (uint16_t)pc;
    return rl_run_from(c, mem, pc);
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n, "a %02x w %02x is %02o, pc1 %04x dc0 %04x dc1 %04x, ret %04x", c->a, rl_f8_w(c), c->is & 63u,
             c->pc1, c->dc0, c->dc1, c->pc);
}

static void ctx_init(rl_ctx *c) { (void)c; }

static const rl_cpu_desc g_f8 = {
    .name = "f8",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_F8_COMMON_OFFSET,
    .code_shift = RL_F8_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_F8_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_f8_cpu(void) { return &g_f8; }

static rl_fn g_miss;

void rl_f8_set_miss(rl_fn fn) { g_miss = fn; }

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
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%02x at guest pc 0x%04llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
