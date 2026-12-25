/**
 * @file cpu.c
 * @brief The Commodore 64 machine on the device scheduler and the 6502
 * layer: the clock conversion over the VIC-II's BA stalls, the device, the
 * wake event, the interrupt lines and bank-aware dispatch (cpu.h).
 */
#include "cpu.h"

#include <stdlib.h>
#include <string.h>

static void stall(rl_c64_cpu *h, uint64_t n)
{
    if (!n)
        return;
    h->st.stalls++;
    rl_sched_stall(h->cpu, n);
    if (rl_event_queued(&h->wake))
        rl_sched_post(h->sched, &h->wake, h->wake.when + n);
}

/** @brief Converts the CPU cycles charged since the mark into machine cycles and stalls the BA halts. */
static void advance(rl_c64_cpu *h)
{
    uint64_t clock = rl_sched_cycles(h->cpu);
    if (clock <= h->mark)
        return;
    uint64_t n = clock - h->mark;
    uint64_t real;
    if (n >= 2) {
        uint64_t pen = rl_c64_cpu_after(h->m, h->mark, (uint32_t)(n - 1u));
        real = rl_c64_cpu_after(h->m, pen, 1u);
        h->prev = pen;
    } else {
        real = rl_c64_cpu_after(h->m, h->mark, 1u);
        h->prev = h->last;
    }
    h->st.conversions++;
    h->last = real;
    h->mark = real;
    stall(h, real - clock);
}

/** @brief Moves the clock to the cycle the access is made in, the first one the VIC-II lets that kind of access through. */
static uint64_t access_cycle(rl_c64_cpu *h, bool write)
{
    advance(h);
    uint64_t at = rl_vic2_cpu_wait(&h->m->vic, h->mark, write);
    uint64_t clock = rl_sched_cycles(h->cpu);
    if (at - 1u > clock)
        stall(h, at - 1u - clock);
    h->prev = h->last;
    h->last = at;
    h->mark = at;
    return at;
}

static bool irq_level(const rl_c64_machine *m) { return m->vic_irq || m->cia1_irq || m->exp_irq; }

/** @brief After an access: an input that changed ends the budget, so the next boundary looks at it. */
static void poll_access(rl_c64_cpu *h)
{
    rl_c64_machine *m = h->m;
    if (m->nmi || irq_level(m) != h->irq_line)
        rl_sched_break(h->cpu);
}

/**
 * @brief At an instruction boundary: the lines as the 6502 polled them in
 * the instruction's next to last cycle. An input that changed after that
 * ends the budget again, so the boundary after the next instruction sees it.
 */
static void poll_sync(rl_c64_cpu *h)
{
    rl_c64_machine *m = h->m;
    rl_c64_run_to(m, h->mark);
    bool level = irq_level(m);
    uint64_t at = h->prev;
    if (m->nmi && !h->nmi_line) {
        if (m->nmi_cycle <= at) {
            h->nmi_line = true;
            rl_sched_raise(h->sched, RL_MOS6502_LINE_NMI);
        } else {
            rl_sched_break(h->cpu);
        }
    }
    bool irq = level && m->irq_cycle <= at;
    if (level && !irq)
        rl_sched_break(h->cpu);
    if (irq != h->irq_line) {
        h->irq_line = irq;
        if (irq)
            rl_sched_raise(h->sched, RL_MOS6502_LINE_IRQ);
        else
            rl_sched_lower(h->sched, RL_MOS6502_LINE_IRQ);
    }
}

static void repost(rl_c64_cpu *h)
{
    uint64_t next = rl_c64_next_event(h->m, h->mark);
    if (next == UINT64_MAX) {
        rl_sched_cancel(h->sched, &h->wake);
        return;
    }
    if (h->woke) {
        h->woke = false;
        if (next > h->mark + 3u)
            next = h->mark + 3u;
    }
    uint64_t at = next + 1u;
    if (at > h->mark + RL_C64_CPU_HORIZON)
        at = h->mark + RL_C64_CPU_HORIZON;
    uint64_t clock = rl_sched_cycles(h->cpu);
    if (at <= clock)
        at = clock + 1u;
    rl_sched_post(h->sched, &h->wake, at);
}

static void wake(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_c64_cpu *h = e->opaque;
    h->st.wakes++;
    h->woke = true;
}

static bool repost_after(uint16_t a) { return (a >> 12) == 0xDu; }

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_c64_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint64_t at = access_cycle(h, false);
        uint16_t a = (uint16_t)(addr + i);
        v |= (uint64_t)rl_c64_read(h->m, a, at) << (8 * i);
        h->last_access = at;
        poll_access(h);
        if (repost_after(a))
            repost(h);
    }
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    rl_c64_cpu *h = d->opaque;
    for (uint32_t i = 0; i < size; i++) {
        uint64_t at = access_cycle(h, true);
        uint16_t a = (uint16_t)(addr + i);
        rl_c64_write(h->m, a, (uint8_t)(value >> (8 * i)), at);
        h->last_access = at;
        poll_access(h);
        if (repost_after(a))
            repost(h);
    }
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_c64_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)rl_c64_peek(h->m, (uint16_t)(addr + i)) << (8 * i);
    return v;
}

static uint8_t pending(void *opaque)
{
    rl_c64_cpu *h = opaque;
    return (uint8_t)((h->irq_line ? RL_MOS6502_PEND_IRQ : 0u) | (h->nmi_line ? RL_MOS6502_PEND_NMI : 0u) |
                     (h->reset ? RL_MOS6502_PEND_RESET : 0u));
}

static void ack(void *opaque, uint32_t bit)
{
    rl_c64_cpu *h = opaque;
    if (bit == RL_MOS6502_PEND_NMI) {
        h->m->nmi = false;
        h->nmi_line = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_NMI);
    } else if (bit == RL_MOS6502_PEND_RESET) {
        h->reset = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_RESET);
        rl_c64_port_reset(h->m);
    }
}

rl_c64_cpu *rl_c64_cpu_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    rl_c64_cpu *h = rl_c64_cpu_of(c);
    advance(h);
    rl_sched_run(h->cpu);
    poll_sync(h);
    repost(h);
    return rl_mos6502_irq_hook()(c, mem, next);
}

rl_c64_source rl_c64_code_source(const rl_c64_machine *m, uint16_t pc, uint32_t *off)
{
    rl_c64_source src = rl_c64_source_of(m, pc, false);
    switch (src) {
    case RL_C64_SRC_BASIC:
        *off = (uint32_t)(pc - 0xA000u);
        break;
    case RL_C64_SRC_KERNAL:
        *off = (uint32_t)(pc - 0xE000u);
        break;
    case RL_C64_SRC_CHAR:
        *off = pc & 0xFFFu;
        break;
    case RL_C64_SRC_ROML:
    case RL_C64_SRC_ROMH:
        *off = pc & 0x1FFFu;
        break;
    default:
        *off = pc;
        break;
    }
    return src;
}

static int code_cmp(const void *a, const void *b)
{
    const rl_c64_code *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

rl_fn rl_c64_cpu_find(rl_c64_cpu *h, uint64_t pc)
{
    if (pc > 0xFFFFu)
        return NULL;
    uint32_t off;
    rl_c64_code key = {(uint8_t)rl_c64_code_source(h->m, (uint16_t)pc, &off), 0, NULL};
    key.off = off;
    const rl_c64_code *f = bsearch(&key, h->code, h->code_count, sizeof *h->code, code_cmp);
    return f ? f->fn : NULL;
}

static rl_fn lookup(rl_c64_cpu *h, rl_ctx *c, uint64_t pc)
{
    h->st.dispatches++;
    rl_fn f = rl_c64_cpu_find(h, pc);
    if (f)
        return f;
    if (pc > 0xFFFFu || rl_c64_source_of(h->m, (uint16_t)pc, false) == RL_C64_SRC_RAM)
        return rl_dispatch_find_ctx(c, pc);
    return NULL;
}

static uint64_t miss(rl_ctx *c, uint8_t *mem)
{
    rl_c64_cpu *h = rl_c64_cpu_of(c);
    rl_fn f = h ? lookup(h, c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return (uint64_t)rl_core_miss(c, mem, c->pc, 0);
}

int rl_c64_cpu_init(rl_c64_cpu *h, rl_c64_machine *m, const rl_unit *const *units, uint32_t unit_count,
                    const rl_c64_code *code, size_t code_count)
{
    memset(h, 0, sizeof *h);
    h->m = m;
    h->guest = (rl_guest_desc){.name = "c64", .page_size = 0x1000, .address_bits = 26,
                               .tick_hz = m->clock_hz, .tick_hz_denominator = 1};
    if (rl_core_init(&h->guest, rl_mos6502_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (unit_count && rl_units_register(units, unit_count) != 0)
        return -1;
    h->win = m->ram;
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
    h->dev = (rl_device){.name = "c64", .read = dev_read, .write = dev_write, .opaque = h,
                         .line = RL_LINE_NONE, .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, 0x10000, &h->dev, 0) != 0)
        goto fail;
    h->wake = (rl_event){.fire = wake, .opaque = h};
    rl_mos6502_set_miss(miss);
    rl_dispatch_view(h->ctx);
    return 0;
fail:
    rl_c64_cpu_free(h);
    return -1;
}

int rl_c64_cpu_run(rl_c64_cpu *h, uint64_t pc)
{
    rl_ctx *c = h->ctx;
    rl_thread_bind(h->thread);
    rl_mos6502_set_miss(miss);
    rl_sched_run(h->cpu);
    advance(h);
    poll_sync(h);
    repost(h);
    for (;;) {
        c->pc = pc;
        rl_fn fn = lookup(h, c, pc);
        int r = fn ? (int)fn(c, h->win) : rl_core_miss(c, h->win, pc, 0);
        rl_pending *p = &rl_common(c)->pend;
        if (r == RL_OK || p->kind != RL_PEND_REDIRECT)
            return r;
        pc = p->pc;
        p->kind = RL_PEND_NONE;
        p->sp = RL_SP_NONE;
    }
}

uint64_t rl_c64_cpu_now(rl_c64_cpu *h)
{
    advance(h);
    return h->mark;
}

void rl_c64_cpu_changed(rl_c64_cpu *h)
{
    advance(h);
    rl_c64_update_inputs(h->m, h->mark);
    poll_access(h);
    repost(h);
}

void rl_c64_cpu_restore_key(rl_c64_cpu *h, bool pressed)
{
    advance(h);
    h->m->restore = pressed;
    rl_c64_update_inputs(h->m, h->mark);
    poll_access(h);
    repost(h);
}

void rl_c64_cpu_reset(rl_c64_cpu *h)
{
    advance(h);
    if (!h->reset) {
        h->reset = true;
        rl_sched_raise(h->sched, RL_MOS6502_LINE_RESET);
    }
    poll_access(h);
    repost(h);
}

void rl_c64_cpu_free(rl_c64_cpu *h)
{
    rl_mos6502_set_miss(NULL);
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    free(h->code);
    memset(h, 0, sizeof *h);
}
