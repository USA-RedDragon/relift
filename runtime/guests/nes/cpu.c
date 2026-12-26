/**
 * @file cpu.c
 * @brief The NES machine on the device scheduler and the 6502 layer: the
 * bus device, the wake event, the interrupt lines and the prediction of
 * the next NMI and IRQ (cpu.h).
 */
#include "cpu.h"

#include <stdlib.h>
#include <string.h>

#define IRQ_LOOKAHEAD 40000u
#define NMI_MARGIN 4u

static uint64_t now_of(rl_nes_cpu *h) { return rl_sched_cycles(h->cpu); }

uint32_t rl_nes_clock_hz(rl_nes_region region)
{
    switch (region) {
    case RL_NES_PAL:
        return 1662607u;
    case RL_NES_DENDY:
        return 1773448u;
    default:
        return 1789773u;
    }
}

static bool cart_irq(const rl_nes_machine *m)
{
    return m->cart && m->cart->ops->irq && m->cart->ops->irq(m->cart);
}

static void catch_up(rl_nes_cpu *h, uint64_t now)
{
    rl_nes_machine *m = h->m;
    rl_nes_ppu_run_to(&m->ppu, now);
    rl_nes_apu_run_to(&m->apu, now);
    if (m->cart && m->cart->ops->run_to)
        m->cart->ops->run_to(m->cart, now);
}

static void lines_at(rl_nes_cpu *h, uint64_t now)
{
    rl_nes_machine *m = h->m;
    catch_up(h, now);
    bool nmi = rl_nes_ppu_nmi_line(&m->ppu);
    if (nmi && !h->ppu_nmi) {
        h->nmi_line = true;
        rl_sched_raise(h->sched, RL_MOS6502_LINE_NMI);
    }
    h->ppu_nmi = nmi;
    bool irq = rl_nes_apu_irq_pending(&m->apu) || cart_irq(m);
    if (irq != h->irq_line) {
        h->irq_line = irq;
        if (irq)
            rl_sched_raise(h->sched, RL_MOS6502_LINE_IRQ);
        else
            rl_sched_lower(h->sched, RL_MOS6502_LINE_IRQ);
    }
}

static void lines(rl_nes_cpu *h) { lines_at(h, now_of(h)); }

static uint64_t next_nmi(rl_nes_cpu *h, uint64_t now)
{
    const rl_nes_ppu *p = &h->m->ppu;
    if (!p->nmi_enable)
        return UINT64_MAX;
    uint64_t frame = (uint64_t)p->scanlines * 341u;
    uint64_t here = (uint64_t)p->ly * 341u + p->lx;
    uint64_t at = (uint64_t)p->vblank_scanline * 341u + 3u;
    uint64_t away = at > here ? at - here : at + frame - here;
    uint64_t dot = p->dots + away;
    uint64_t cycle = dot > 1 ? (dot - 1u) * p->ppu_divider / p->cpu_divider : 0;
    if (cycle <= now + NMI_MARGIN)
        return now + 1u;
    return cycle - NMI_MARGIN;
}

static uint64_t next_irq(rl_nes_cpu *h)
{
    const rl_nes_apu *a = &h->m->apu;
    bool frame_possible = !a->frame.irq_inhibit && !a->frame.mode;
    bool dmc_possible = a->dmc.irq_enable && (a->dmc.length_counter || a->dmc.sample_valid || a->dmc.dma_buffer_valid);
    if (!frame_possible && !dmc_possible)
        return UINT64_MAX;
    if (rl_nes_apu_irq_pending(a))
        return UINT64_MAX;
    rl_nes_apu c = *a;
    c.sink = NULL;
    for (uint32_t i = 0; i < IRQ_LOOKAHEAD; i++) {
        rl_nes_apu_run_to(&c, c.cycle + 1u);
        if (c.dmc_dma_pending)
            rl_nes_apu_dmc_dma_fill(&c, 0);
        if (rl_nes_apu_irq_pending(&c))
            return c.cycle;
    }
    return a->cycle + IRQ_LOOKAHEAD;
}

static void repost(rl_nes_cpu *h, bool irq_changed)
{
    uint64_t now = now_of(h);
    if (irq_changed)
        h->irq_at = next_irq(h);
    uint64_t at = next_nmi(h, now);
    if (h->irq_at != UINT64_MAX && h->irq_at < at)
        at = h->irq_at > now ? h->irq_at : now + 1u;
    if (at == UINT64_MAX) {
        rl_sched_cancel(h->sched, &h->wake);
        return;
    }
    rl_sched_post(h->sched, &h->wake, at);
}

static void wake(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_nes_cpu *h = e->opaque;
    h->wakes++;
    lines_at(h, when);
    bool irq_due = h->irq_at != UINT64_MAX && when >= h->irq_at;
    uint64_t now = when;
    if (irq_due)
        h->irq_at = next_irq(h);
    uint64_t at = next_nmi(h, now);
    if (h->irq_at != UINT64_MAX && h->irq_at < at)
        at = h->irq_at > now ? h->irq_at : now + 1u;
    if (at != UINT64_MAX)
        rl_sched_post(h->sched, &h->wake, at);
}

static bool apu_visible(uint64_t addr) { return addr == 0x4010 || addr == 0x4015 || addr == 0x4017; }

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_nes_cpu *h = d->opaque;
    rl_nes_machine *m = h->m;
    uint64_t v = 0;
    bool irq_changed = false;
    for (uint32_t i = 0; i < size; i++) {
        uint16_t a = (uint16_t)(addr + i);
        uint64_t t = now_of(h);
        m->cycle = t;
        m->odd_cycle = (uint8_t)(t & 1u);
        v |= (uint64_t)rl_nes_machine_read(m, a) << (8 * i);
        uint64_t stolen = m->cycle - t - 1u;
        if (stolen) {
            h->stalls += stolen;
            rl_sched_stall(h->cpu, stolen);
            irq_changed = true;
        }
        irq_changed |= apu_visible(a);
    }
    bool before_irq = h->irq_line, before_nmi = h->nmi_line;
    lines(h);
    if (before_irq != h->irq_line || before_nmi != h->nmi_line)
        rl_sched_break(h->cpu);
    repost(h, irq_changed);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    rl_nes_cpu *h = d->opaque;
    rl_nes_machine *m = h->m;
    bool irq_changed = false;
    for (uint32_t i = 0; i < size; i++) {
        uint16_t a = (uint16_t)(addr + i);
        uint64_t t = now_of(h);
        m->cycle = t;
        m->odd_cycle = (uint8_t)(t & 1u);
        rl_nes_machine_write(m, a, (uint8_t)(value >> (8 * i)));
        irq_changed |= apu_visible(a);
    }
    bool before_irq = h->irq_line, before_nmi = h->nmi_line;
    lines(h);
    if (before_irq != h->irq_line || before_nmi != h->nmi_line)
        rl_sched_break(h->cpu);
    repost(h, irq_changed);
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_nes_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)rl_nes_machine_peek(h->m, (uint16_t)(addr + i)) << (8 * i);
    return v;
}

static uint8_t pending(void *opaque)
{
    rl_nes_cpu *h = opaque;
    return (uint8_t)((h->irq_line ? RL_MOS6502_PEND_IRQ : 0u) | (h->nmi_line ? RL_MOS6502_PEND_NMI : 0u) |
                     (h->reset ? RL_MOS6502_PEND_RESET : 0u));
}

static void ack(void *opaque, uint32_t bit)
{
    rl_nes_cpu *h = opaque;
    if (bit == RL_MOS6502_PEND_NMI) {
        h->nmi_line = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_NMI);
    } else if (bit == RL_MOS6502_PEND_RESET) {
        h->reset = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_RESET);
    }
}

rl_nes_cpu *rl_nes_cpu_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    rl_nes_cpu *h = rl_nes_cpu_of(c);
    rl_sched_run(h->cpu);
    lines(h);
    repost(h, false);
    return rl_mos6502_irq_hook()(c, mem, next);
}

int rl_nes_cpu_init(rl_nes_cpu *h, rl_nes_machine *m, uint8_t *mem, const rl_unit *const *units, uint32_t unit_count)
{
    memset(h, 0, sizeof *h);
    h->m = m;
    h->mem = mem;
    h->irq_at = UINT64_MAX;
    m->ram = mem;
    memcpy(mem, m->wram, sizeof m->wram);
    h->guest = (rl_guest_desc){.name = "nes", .page_size = 0x1000, .address_bits = 26,
                               .tick_hz = rl_nes_clock_hz((rl_nes_region)m->region), .tick_hz_denominator = 1};
    if (rl_core_init(&h->guest, rl_mos6502_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (unit_count && rl_units_register(units, unit_count) != 0)
        return -1;
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        goto fail;
    h->thread->guest = h;
    h->ctx = h->thread->ctx;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    h->ints = (rl_mos6502_ints){.opaque = h, .pending = pending, .ack = ack};
    if (!h->cpu || rl_mos6502_attach(h->cpu, h->thread, &h->ints) != 0)
        goto fail;
    rl_sched_set_irq(h->cpu, irq_hook);
    h->dev = (rl_device){.name = "nes", .read = dev_read, .write = dev_write, .opaque = h, .line = RL_LINE_NONE,
                         .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, 0x10000, &h->dev, 0) != 0)
        goto fail;
    h->wake = (rl_event){.fire = wake, .opaque = h};
    rl_dispatch_view(h->ctx);
    return 0;
fail:
    rl_nes_cpu_free(h);
    return -1;
}

void rl_nes_cpu_load_window(rl_nes_cpu *h)
{
    for (uint32_t a = 0x8000; a < 0x10000; a++)
        h->mem[a] = rl_nes_machine_peek(h->m, (uint16_t)a);
}

int rl_nes_cpu_run(rl_nes_cpu *h, uint64_t pc)
{
    rl_ctx *c = h->ctx;
    rl_thread_bind(h->thread);
    rl_sched_run(h->cpu);
    lines(h);
    repost(h, true);
    for (;;) {
        c->pc = pc;
        rl_fn fn = rl_dispatch_find_ctx(c, pc);
        int r = fn ? (int)fn(c, h->mem) : rl_core_miss(c, h->mem, pc, 0);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

uint64_t rl_nes_cpu_now(rl_nes_cpu *h)
{
    uint64_t now = now_of(h);
    catch_up(h, now);
    return now;
}

void rl_nes_cpu_changed(rl_nes_cpu *h)
{
    lines(h);
    repost(h, true);
}

void rl_nes_cpu_free(rl_nes_cpu *h)
{
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    memset(h, 0, sizeof *h);
}
