/**
 * @file cpu.c
 * @brief The Apple II machine on the device scheduler and the 6502 layer:
 * the device, the wake event, the interrupt lines and map-aware dispatch
 * (cpu.h).
 */
#include "cpu.h"

#include <stdlib.h>
#include <string.h>

static uint64_t now_of(a2_cpu *h) { return rl_sched_cycles(h->cpu); }

static void lines_at(a2_cpu *h, uint64_t now)
{
    a2_catch_up(h->m, now);
    bool irq = a2_irq(h->m);
    if (irq != h->irq_line) {
        h->irq_line = irq;
        if (irq)
            rl_sched_raise(h->sched, RL_MOS6502_LINE_IRQ);
        else
            rl_sched_lower(h->sched, RL_MOS6502_LINE_IRQ);
    }
}

static void lines(a2_cpu *h) { lines_at(h, now_of(h)); }

static void repost(a2_cpu *h)
{
    uint64_t next = a2_next_event(h->m, now_of(h));
    if (next == UINT64_MAX) {
        rl_sched_cancel(h->sched, &h->wake);
        return;
    }
    rl_sched_post(h->sched, &h->wake, next);
}

static void wake(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    a2_cpu *h = e->opaque;
    h->wakes++;
    lines_at(h, when);
    uint64_t next = a2_next_event(h->m, when);
    if (next != UINT64_MAX)
        rl_sched_post(h->sched, &h->wake, next);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    a2_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)a2_read(h->m, (uint16_t)(addr + i), now_of(h)) << (8 * i);
    bool before = h->irq_line;
    lines(h);
    if (before != h->irq_line)
        rl_sched_break(h->cpu);
    repost(h);
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    a2_cpu *h = d->opaque;
    for (uint32_t i = 0; i < size; i++)
        a2_write(h->m, (uint16_t)(addr + i), (uint8_t)(value >> (8 * i)), now_of(h));
    bool before = h->irq_line;
    lines(h);
    if (before != h->irq_line)
        rl_sched_break(h->cpu);
    repost(h);
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    a2_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)a2_peek(h->m, (uint16_t)(addr + i)) << (8 * i);
    return v;
}

static uint8_t pending(void *opaque)
{
    a2_cpu *h = opaque;
    return (uint8_t)((h->irq_line ? RL_MOS6502_PEND_IRQ : 0u) | (h->reset ? RL_MOS6502_PEND_RESET : 0u));
}

static void ack(void *opaque, uint32_t bit)
{
    a2_cpu *h = opaque;
    if (bit == RL_MOS6502_PEND_RESET) {
        h->reset = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_RESET);
    }
}

a2_cpu *a2_cpu_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    a2_cpu *h = a2_cpu_of(c);
    rl_sched_run(h->cpu);
    lines(h);
    repost(h);
    return rl_mos6502_irq_hook()(c, mem, next);
}

static int code_cmp(const void *a, const void *b)
{
    const a2_code *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

rl_fn a2_cpu_find(a2_cpu *h, uint64_t pc)
{
    if (pc > 0xFFFFu)
        return NULL;
    a2_code key = {0, 0, NULL};
    key.src = (uint32_t)a2_code_source(h->m, (uint16_t)pc, &key.off);
    const a2_code *f = bsearch(&key, h->code, h->code_count, sizeof *h->code, code_cmp);
    return f ? f->fn : NULL;
}

static rl_fn lookup(a2_cpu *h, rl_ctx *c, uint64_t pc)
{
    h->dispatches++;
    rl_fn f = a2_cpu_find(h, pc);
    return f ? f : rl_dispatch_find_ctx(c, pc);
}

static uint64_t miss(rl_ctx *c, uint8_t *mem)
{
    a2_cpu *h = a2_cpu_of(c);
    rl_fn f = h ? lookup(h, c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return (uint64_t)rl_core_miss(c, mem, c->pc, 0);
}

int a2_cpu_init(a2_cpu *h, a2_machine *m, const rl_unit *const *units, uint32_t unit_count, const a2_code *code,
                size_t code_count)
{
    memset(h, 0, sizeof *h);
    h->m = m;
    h->guest = (rl_guest_desc){.name = "apple2", .page_size = 0x1000, .address_bits = 26, .tick_hz = A2_CLOCK_HZ,
                               .tick_hz_denominator = 1};
    if (rl_core_init(&h->guest, rl_mos6502_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (unit_count && rl_units_register(units, unit_count) != 0)
        return -1;
    h->code = malloc((code_count ? code_count : 1) * sizeof *h->code);
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->code || !h->sched || !h->thread)
        goto fail;
    if (code_count)
        memcpy(h->code, code, code_count * sizeof *code);
    h->code_count = code_count;
    qsort(h->code, code_count, sizeof *h->code, code_cmp);
    h->thread->guest = h;
    h->ctx = h->thread->ctx;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    h->ints = (rl_mos6502_ints){.opaque = h, .pending = pending, .ack = ack};
    if (!h->cpu || rl_mos6502_attach(h->cpu, h->thread, &h->ints) != 0)
        goto fail;
    rl_sched_set_irq(h->cpu, irq_hook);
    h->dev = (rl_device){.name = "apple2", .read = dev_read, .write = dev_write, .opaque = h, .line = RL_LINE_NONE,
                         .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, 0x10000, &h->dev, 0) != 0)
        goto fail;
    h->wake = (rl_event){.fire = wake, .opaque = h};
    rl_mos6502_set_miss(miss);
    rl_dispatch_view(h->ctx);
    return 0;
fail:
    a2_cpu_free(h);
    return -1;
}

int a2_cpu_run(a2_cpu *h, uint64_t pc)
{
    rl_ctx *c = h->ctx;
    rl_thread_bind(h->thread);
    rl_mos6502_set_miss(miss);
    rl_sched_run(h->cpu);
    lines(h);
    repost(h);
    for (;;) {
        c->pc = pc;
        rl_fn fn = lookup(h, c, pc);
        int r = fn ? (int)fn(c, h->m->win) : rl_core_miss(c, h->m->win, pc, 0);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

void a2_cpu_reset(a2_cpu *h)
{
    a2_reset(h->m);
    h->reset = true;
    rl_sched_raise(h->sched, RL_MOS6502_LINE_RESET);
}

uint64_t a2_cpu_now(a2_cpu *h)
{
    uint64_t now = now_of(h);
    a2_catch_up(h->m, now);
    return now;
}

void a2_cpu_changed(a2_cpu *h)
{
    lines(h);
    repost(h);
}

void a2_cpu_free(a2_cpu *h)
{
    rl_mos6502_set_miss(NULL);
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    free(h->code);
    memset(h, 0, sizeof *h);
}
