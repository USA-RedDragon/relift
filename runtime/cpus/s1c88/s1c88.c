/**
 * @file s1c88.c
 * @brief The S1C88 CPU layer: the descriptor the core allocates contexts
 * from, the dispatch miss entry, undefined instruction and trap reports, the
 * interrupt acceptance by priority level (NMI always, IRQ3 to IRQ1 above
 * I1 I0, never at the sync point of an instruction that wrote SC), the entry
 * and return hooks, HALT and SLP, and the bus device that maps a range of
 * the address space onto the machine's byte callbacks.
 *
 * The acceptance rules follow the Epson S1C88 Core CPU Manual (section 3.5)
 * and agree with the Sail model cpus/s1c88/sail/s1c88.sail. All of it is
 * relift's own code.
 */
#include "s1c88.h"

#include <stdio.h>

#define LINE_BIT (1ull << RL_S1C88_LINE_IRQ)

static rl_sched_cpu *clock_of(const rl_ctx *c)
{
    struct rl_thread *t = rl_common((rl_ctx *)c)->thread;
    return t ? t->clock : NULL;
}

static unsigned mask_level(const rl_ctx *c) { return (unsigned)(c->sc >> 6) & 3u; }

int rl_s1c88_accepts(const rl_ctx *c, unsigned level)
{
    if (c->hold || level == 0)
        return 0;
    return level >= RL_S1C88_LEVEL_NMI || level > mask_level(c);
}

unsigned rl_s1c88_request(const rl_ctx *c, uint8_t *entry)
{
    const rl_s1c88_ints *m = c->ints;
    uint8_t e = 0;
    unsigned level = m && m->pending ? m->pending(m->opaque, &e) : 0;
    if (level > RL_S1C88_LEVEL_NMI)
        level = RL_S1C88_LEVEL_NMI;
    if (!rl_s1c88_accepts(c, level))
        level = 0;
    if (entry)
        *entry = level ? (uint8_t)(e & (RL_S1C88_ENTRIES - 1u)) : 0;
    return level;
}

uint8_t rl_s1c88_mask_after(unsigned level) { return (uint8_t)(level >= 3u ? 3u : level); }

static void refresh(rl_ctx *c)
{
    rl_sched_cpu *k = clock_of(c);
    if (!k)
        return;
    rl_sched *s = rl_sched_of(k);
    if (rl_s1c88_request(c, NULL))
        rl_sched_raise(s, RL_S1C88_LINE_IRQ);
    else
        rl_sched_lower(s, RL_S1C88_LINE_IRQ);
}

void rl_s1c88_update(rl_ctx *c) { refresh(c); }

void rl_s1c88_level(rl_ctx *c, uint8_t level)
{
    (void)level;
    if (c->entry) {
        c->entry = 0;
        return;
    }
    c->hold = 1;
    refresh(c);
}

static uint64_t irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    (void)mem;
    rl_sched_cpu *k = clock_of(c);
    if (c->hold) {
        c->hold = 0;
        refresh(c);
        if (k && rl_s1c88_request(c, NULL))
            rl_sched_break(k);
        return RL_NO_IRQ;
    }
    uint8_t entry;
    unsigned level = rl_s1c88_request(c, &entry);
    if (!level) {
        refresh(c);
        return RL_NO_IRQ;
    }
    const rl_s1c88_ints *m = c->ints;
    if (m && m->ack)
        m->ack(m->opaque, entry);
    c->ret = rl_s1c88_logical(next);
    c->lvl = rl_s1c88_mask_after(level);
    c->entry = 1;
    refresh(c);
    return RL_S1C88_ENTRY + entry;
}

static uint64_t irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected)
{
    (void)expected;
    c->entry = 0;
    uint16_t sp = c->sp;
    uint16_t pc = (uint16_t)(mem[(uint16_t)(sp - 3u)] | mem[(uint16_t)(sp - 2u)] << 8);
    uint8_t cb = mem[(uint16_t)(sp - 1u)];
    refresh(c);
    return rl_s1c88_block(pc, cb);
}

static void wait(rl_ctx *c, const char *what)
{
    rl_sched_cpu *k = clock_of(c);
    if (!c->ints)
        return;
    if (!k) {
        (void)rl_guest_fatal(c, "s1c88", "%s on a thread without a scheduler clock", what);
        return;
    }
    if (rl_s1c88_request(c, NULL)) {
        rl_sched_break(k);
        return;
    }
    c->halted = 1;
    for (;;) {
        refresh(c);
        if (!rl_sched_halt(k)) {
            c->halted = 0;
            (void)rl_guest_fatal(c, "s1c88", "%s with no interrupt request that can end it", what);
            return;
        }
        if (rl_s1c88_request(c, NULL))
            break;
    }
    c->halted = 0;
    rl_sched_break(k);
}

void rl_s1c88_halt(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    wait(c, "HALT");
}

void rl_s1c88_sleep(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const rl_s1c88_ints *m = c->ints;
    if (m && m->oscillator)
        m->oscillator(m->opaque, 0);
    wait(c, "SLP");
    if (m && m->oscillator)
        m->oscillator(m->opaque, 1);
}

rl_irq_hook *rl_s1c88_irq_hook(void) { return irq_enter; }

int rl_s1c88_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_s1c88_ints *ints)
{
    if (rl_sched_attach(k, t) != 0)
        return -1;
    t->ctx->ints = ints;
    rl_sched_set_mask(k, LINE_BIT);
    rl_sched_set_irq(k, irq_enter);
    rl_sched_set_irq_return(k, irq_return);
    refresh(t->ctx);
    return 0;
}

uint8_t rl_s1c88_bus_read(const rl_s1c88_bus *b, uint64_t addr, uint64_t now)
{
    return b->read ? b->read(b->opaque, (uint32_t)(addr & 0xFFFFFFu), now) : 0xFFu;
}

void rl_s1c88_bus_write(const rl_s1c88_bus *b, uint64_t addr, uint8_t value, uint64_t now)
{
    if (b->write)
        b->write(b->opaque, (uint32_t)(addr & 0xFFFFFFu), value, now);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    const rl_s1c88_bus_device *bd = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size && i < 8u; i++)
        v |= (uint64_t)rl_s1c88_bus_read(bd->bus, addr + i, now) << (8u * i);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    const rl_s1c88_bus_device *bd = d->opaque;
    for (uint32_t i = 0; i < size && i < 8u; i++)
        rl_s1c88_bus_write(bd->bus, addr + i, (uint8_t)(value >> (8u * i)), now);
}

int rl_s1c88_bus_map(rl_sched *s, rl_s1c88_bus_device *d, const rl_s1c88_bus *bus, uint32_t first, uint32_t size)
{
    memset(d, 0, sizeof *d);
    d->bus = bus;
    d->dev.name = "s1c88-bus";
    d->dev.read = dev_read;
    d->dev.write = dev_write;
    d->dev.opaque = d;
    d->dev.line = RL_LINE_NONE;
    if (rl_sched_add_device(s, &d->dev) != 0)
        return -1;
    return rl_sched_map(s, first, size, &d->dev, 0);
}

uint32_t rl_s1c88_reset_pc(const uint8_t *mem) { return rl_s1c88_block(rl_ld16(mem, 0), 0); }

int rl_s1c88_run(rl_ctx *c, uint8_t *mem, uint64_t pc)
{
    c->target = (uint32_t)pc;
    c->pc = (uint32_t)pc;
    return rl_run_from(c, mem, pc);
}

static void describe(const rl_ctx *c, char *buf, size_t n)
{
    snprintf(buf, n,
             "ba %04x hl %04x ix %04x iy %04x sp %04x, br %02x ep %02x xp %02x yp %02x nb %02x cb %02x, sc %02x cc %x, "
             "ret %04x%s",
             c->ba, c->hl, c->ix, c->iy, c->sp, c->br, c->ep, c->xp, c->yp, c->nb, c->cb, c->sc, c->cc & 15u, c->ret,
             c->halted ? ", halted" : "");
}

static void ctx_init(rl_ctx *c) { c->sc = RL_S1C88_SC_I1 | RL_S1C88_SC_I0; }

static const rl_cpu_desc g_s1c88 = {
    .name = "s1c88",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = RL_S1C88_COMMON_OFFSET,
    .code_shift = RL_S1C88_CODE_SHIFT,
    .big_endian = false,
    .time_offset = RL_S1C88_TIME_OFFSET,
    .ctx_init = ctx_init,
    .describe = describe,
};

const rl_cpu_desc *rl_s1c88_cpu(void) { return &g_s1c88; }

static rl_fn g_miss;

void rl_s1c88_set_miss(rl_fn fn) { g_miss = fn; }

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
    return rl_guest_stop_at(c, "undefined instruction", pc, "undefined instruction 0x%08x at guest pc 0x%06llx", insn,
                            (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "trap", "trap 0x%x", code);
}
