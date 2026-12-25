/**
 * @file cpu.c
 * @brief The Atari 8-bit machine on the device scheduler and the 6502
 * layer: the clock conversion over ANTIC's halts, the device, the wake
 * event, the interrupt lines and bank-aware dispatch (cpu.h).
 */
#include "cpu.h"

#include <stdlib.h>
#include <string.h>

static void stall(rl_a8_cpu *h, uint64_t n)
{
    if (!n)
        return;
    rl_sched_stall(h->cpu, n);
    if (rl_event_queued(&h->wake))
        rl_sched_post(h->sched, &h->wake, h->wake.when + n);
}

/** @brief Converts the CPU cycles charged since the mark into machine cycles and stalls the halts. */
static void advance(rl_a8_cpu *h)
{
    uint64_t clock = rl_sched_cycles(h->cpu);
    if (clock <= h->mark)
        return;
    uint64_t n = clock - h->mark;
    uint64_t real = rl_a8_cpu_after(h->m, h->mark, (uint32_t)n);
    h->st.conversions++;
    h->st.halts += real - clock;
    h->span_from = h->mark;
    h->span_n = n;
    h->span_prev = h->last;
    h->last = real - 1u;
    h->mark = real;
    stall(h, real - clock);
}

/** @brief The cycle of the CPU's next to last cycle: where the 6502 polls the interrupt inputs for the next boundary. */
static uint64_t penult(rl_a8_cpu *h)
{
    if (h->span_n >= 2)
        return rl_a8_cpu_after(h->m, h->span_from, (uint32_t)(h->span_n - 1u)) - 1u;
    return h->span_prev;
}

/** @brief Moves the clock to the first cycle ANTIC leaves the CPU, where an access happens. */
static uint64_t access_cycle(rl_a8_cpu *h)
{
    advance(h);
    uint64_t at = rl_antic_cpu_free(&h->m->antic, h->mark);
    h->st.halts += at - h->mark;
    stall(h, at - h->mark);
    h->mark = at;
    return at;
}

/** @brief After an access: an input that changed ends the budget, so the next boundary looks at it. */
static void poll_access(rl_a8_cpu *h)
{
    rl_a8_machine *m = h->m;
    if (m->nmi || ((m->pokey_irq || m->pia_irq) != h->irq_line))
        rl_sched_break(h->cpu);
}

/**
 * @brief At an instruction boundary: the lines as the 6502 polled them in
 * the instruction's next to last cycle. An input that changed after that
 * ends the budget again, so the boundary after the next instruction sees it.
 */
static void poll_sync(rl_a8_cpu *h)
{
    rl_a8_machine *m = h->m;
    rl_antic_catch_up(&m->antic, h->mark);
    bool level = rl_a8_irq(m, h->mark);
    uint64_t at = penult(h);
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

static void repost(rl_a8_cpu *h)
{
    uint64_t next = rl_a8_next_event(h->m, h->mark);
    if (next == UINT64_MAX) {
        rl_sched_cancel(h->sched, &h->wake);
        return;
    }
    uint64_t target = next + 1u;
    if (target > h->mark + RL_A8_CPU_HORIZON)
        target = h->mark + RL_A8_CPU_HORIZON;
    uint64_t at = h->mark + rl_antic_cpu_count(&h->m->antic, h->mark, target);
    uint64_t clock = rl_sched_cycles(h->cpu);
    if (at <= clock)
        at = clock + 1u;
    rl_sched_post(h->sched, &h->wake, at);
}

static void wake(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_a8_cpu *h = e->opaque;
    h->st.wakes++;
}

static bool repost_after_read(uint16_t a)
{
    return (a >> 8) == 0xD3u || (a >> 8) == 0xD5u || (a >= 0x8000u && a < 0xC000u);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_a8_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint64_t at = access_cycle(h);
        uint16_t a = (uint16_t)(addr + i);
        v |= (uint64_t)rl_a8_read(h->m, a, at) << (8 * i);
        h->last_access = at;
        poll_access(h);
        if (repost_after_read(a))
            repost(h);
    }
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    rl_a8_cpu *h = d->opaque;
    for (uint32_t i = 0; i < size; i++) {
        uint64_t at = access_cycle(h);
        uint32_t w = rl_a8_write(h->m, (uint16_t)(addr + i), (uint8_t)(value >> (8 * i)), at);
        h->last_access = at;
        if (w) {
            h->st.wsync++;
            stall(h, w);
            h->mark = at + 1u + w;
            h->span_prev = at - 1u;
            h->span_n = 1;
            h->last = at;
        }
        poll_access(h);
        repost(h);
    }
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_a8_cpu *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)rl_a8_peek(h->m, (uint16_t)(addr + i)) << (8 * i);
    return v;
}

static uint8_t pending(void *opaque)
{
    rl_a8_cpu *h = opaque;
    return (uint8_t)((h->irq_line ? RL_MOS6502_PEND_IRQ : 0u) | (h->nmi_line ? RL_MOS6502_PEND_NMI : 0u) |
                     (h->reset ? RL_MOS6502_PEND_RESET : 0u));
}

static void ack(void *opaque, uint32_t bit)
{
    rl_a8_cpu *h = opaque;
    if (bit == RL_MOS6502_PEND_NMI) {
        h->m->nmi = false;
        h->nmi_line = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_NMI);
    } else if (bit == RL_MOS6502_PEND_RESET) {
        h->reset = false;
        rl_sched_lower(h->sched, RL_MOS6502_LINE_RESET);
    }
}

rl_a8_cpu *rl_a8_cpu_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    rl_a8_cpu *h = rl_a8_cpu_of(c);
    advance(h);
    rl_sched_run(h->cpu);
    poll_sync(h);
    repost(h);
    return rl_mos6502_irq_hook()(c, mem, next);
}

static int code_cmp(const void *a, const void *b)
{
    const rl_a8_code *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

rl_fn rl_a8_cpu_find(rl_a8_cpu *h, uint64_t pc)
{
    if (pc > 0xFFFFu)
        return NULL;
    uint32_t off;
    rl_a8_code key = {(uint8_t)rl_a8_code_source(h->m, (uint16_t)pc, &off), 0, NULL};
    key.off = off;
    const rl_a8_code *f = bsearch(&key, h->code, h->code_count, sizeof *h->code, code_cmp);
    return f ? f->fn : NULL;
}

static rl_fn lookup(rl_a8_cpu *h, rl_ctx *c, uint64_t pc)
{
    h->st.dispatches++;
    rl_fn f = rl_a8_cpu_find(h, pc);
    if (!f)
        f = rl_dispatch_find_ctx(c, pc);
    if (!f && h->hle)
        f = h->hle(h->hle_user, pc);
    return f;
}

void rl_a8_cpu_set_hle(rl_a8_cpu *h, rl_fn (*find)(void *user, uint64_t pc), void *user)
{
    h->hle = find;
    h->hle_user = user;
}

static uint64_t miss(rl_ctx *c, uint8_t *mem)
{
    rl_a8_cpu *h = rl_a8_cpu_of(c);
    rl_fn f = h ? lookup(h, c, c->pc) : NULL;
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return (uint64_t)rl_core_miss(c, mem, c->pc, 0);
}

int rl_a8_cpu_init(rl_a8_cpu *h, rl_a8_machine *m, const rl_unit *const *units, uint32_t unit_count,
                   const rl_a8_code *code, size_t code_count)
{
    memset(h, 0, sizeof *h);
    h->m = m;
    uint64_t den = rl_atari_clock_hz_denominator(m->cfg.region);
    h->guest = (rl_guest_desc){.name = "a8", .page_size = 0x1000, .address_bits = 26,
                               .tick_hz = rl_atari_clock_hz_numerator(m->cfg.region),
                               .tick_hz_denominator = (uint32_t)den};
    if (rl_core_init(&h->guest, rl_mos6502_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (unit_count && rl_units_register(units, unit_count) != 0)
        return -1;
    h->win = malloc(0x10000);
    h->code = malloc((code_count ? code_count : 1) * sizeof *h->code);
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->win || !h->code || !h->sched || !h->thread)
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
    h->dev = (rl_device){.name = "a8", .read = dev_read, .write = dev_write, .opaque = h,
                         .line = RL_LINE_NONE, .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 || rl_sched_map(h->sched, 0, 0x10000, &h->dev, 0) != 0)
        goto fail;
    h->wake = (rl_event){.fire = wake, .opaque = h};
    rl_a8_window(m, h->win);
    rl_mos6502_set_miss(miss);
    rl_dispatch_view(h->ctx);
    return 0;
fail:
    rl_a8_cpu_free(h);
    return -1;
}

int rl_a8_cpu_run(rl_a8_cpu *h, uint64_t pc)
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

uint64_t rl_a8_cpu_now(rl_a8_cpu *h)
{
    advance(h);
    return h->mark;
}

void rl_a8_cpu_changed(rl_a8_cpu *h)
{
    advance(h);
    rl_a8_remap(h->m);
    poll_access(h);
    repost(h);
}

void rl_a8_cpu_reset_key(rl_a8_cpu *h)
{
    advance(h);
    if (rl_a8_reset_key(h->m, h->mark) && !h->reset) {
        h->reset = true;
        rl_sched_raise(h->sched, RL_MOS6502_LINE_RESET);
    }
    poll_access(h);
    repost(h);
}

void rl_a8_cpu_free(rl_a8_cpu *h)
{
    if (h->m && h->win)
        rl_a8_window(h->m, NULL);
    rl_mos6502_set_miss(NULL);
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    free(h->win);
    free(h->code);
    memset(h, 0, sizeof *h);
}
