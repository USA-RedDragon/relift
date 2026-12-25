/**
 * @file timers.c
 * @brief The Pokémon Mini timer block: second counter, 256 Hz timer and the
 * three general purpose timers, run lazily from one event to the next. See
 * timers.h.
 */
#include "timers.h"

#include <string.h>

#define OSC_EN1 0x20u
#define OSC_EN2 0x10u
#define MODE16 0x80u
#define CTRL_ENABLE 0x04u
#define CTRL_RESET 0x02u
#define SECOND 4000000u
#define IRQ_PIVOT 0x0Au
#define IRQ_32HZ 0x0Bu
#define IRQ_8HZ 0x0Cu
#define IRQ_2HZ 0x0Du
#define IRQ_1HZ 0x0Eu

const pm_rates pm_rates_exact = {
    .osc1 = {PM_UNIT / 2u, PM_UNIT / 8u, PM_UNIT / 32u, PM_UNIT / 64u, PM_UNIT / 128u, PM_UNIT / 256u,
             PM_UNIT / 1024u, PM_UNIT / 4096u},
    .osc2 = {UINT64_C(1) << 31, UINT64_C(1) << 30, UINT64_C(1) << 29, UINT64_C(1) << 28, UINT64_C(1) << 27,
             UINT64_C(1) << 26, UINT64_C(1) << 25, UINT64_C(1) << 24},
    .t256_unit = 15625u,
    .t256_step = 1u,
    .step_at_once = 0u,
};

static const uint8_t irq_hi[3] = {0x07u, 0x05u, 0x09u};
static const uint8_t irq_lo[3] = {0x08u, 0x06u, 0u};

static uint64_t earlier(uint64_t a, uint64_t b) { return a < b ? a : b; }

static uint64_t half_rate(const pm_timers *b, const pm_timer *t, int high)
{
    uint8_t nibble = (uint8_t)(high ? t->scale >> 4 : t->scale & 0x0Fu);
    uint8_t ctrl = high ? t->ctrl_h : t->ctrl_l;
    uint8_t enables = b->t[0].osc;
    if (!(ctrl & CTRL_ENABLE) || !(nibble & 8u))
        return 0;
    if ((t->osc >> (high ? 1 : 0)) & 1u)
        return enables & OSC_EN2 ? b->rates->osc2[nibble & 7u] : 0;
    return enables & OSC_EN1 ? b->rates->osc1[nibble & 7u] : 0;
}

static uint64_t value8(const pm_half *h) { return (uint64_t)h->count * PM_UNIT + h->part; }

static void set8(pm_half *h, uint64_t v)
{
    h->count = (uint8_t)(v / PM_UNIT);
    h->part = v % PM_UNIT;
}

static void load(const pm_timers *b, pm_half *h, uint8_t preset)
{
    h->count = preset;
    h->part = b->rates->step_at_once ? 0 : PM_UNIT - 1u;
}

static uint64_t reload(const pm_timers *b, uint64_t v, uint64_t sub, uint64_t preset)
{
    if (b->rates->step_at_once)
        return preset * PM_UNIT;
    return (preset + 1u) * PM_UNIT + v - sub;
}

static uint64_t value16(const pm_timer *t) { return (uint64_t)t->hi.count * 256u * PM_UNIT + value8(&t->lo); }

static uint64_t pivot16(const pm_timer *t) { return (uint64_t)(t->pvt_h << 8 | t->pvt_l); }

static uint64_t clocks_to_below(uint64_t v, uint64_t floor, uint64_t rate) { return (v - floor) / rate + 1u; }

static uint64_t timer_next(const pm_timers *b, int k)
{
    const pm_timer *t = &b->t[k];
    uint64_t rate = half_rate(b, t, 0);
    if (t->ctrl_l & MODE16) {
        if (!rate)
            return PM_NEVER;
        uint64_t w = value16(t);
        uint64_t n = clocks_to_below(w, 0, rate);
        uint64_t edge = (pivot16(t) + 1u) * PM_UNIT;
        if (k == 2 && w >= edge)
            n = earlier(n, clocks_to_below(w, edge, rate));
        return b->now + n;
    }
    uint64_t best = PM_NEVER;
    if (rate)
        best = b->now + clocks_to_below(value8(&t->lo), 0, rate);
    rate = half_rate(b, t, 1);
    if (rate) {
        uint64_t v = value8(&t->hi);
        uint64_t n = clocks_to_below(v, 0, rate);
        uint64_t edge = (uint64_t)(t->pvt_h + 1u) * PM_UNIT;
        if (k == 2 && v >= edge)
            n = earlier(n, clocks_to_below(v, edge, rate));
        best = earlier(best, b->now + n);
    }
    return best;
}

static void raise(pm_timers *b, uint8_t irq, uint64_t when)
{
    if (irq && b->irq)
        b->irq(b->opaque, irq, when);
}

static int run_half(const pm_timers *b, pm_half *h, uint64_t sub, uint8_t preset)
{
    uint64_t v = value8(h);
    if (sub > v) {
        set8(h, reload(b, v, sub, preset));
        return 1;
    }
    set8(h, v - sub);
    return 0;
}

static void timer_run(pm_timers *b, int k, uint64_t n)
{
    pm_timer *t = &b->t[k];
    uint64_t rate = half_rate(b, t, 0);
    if (t->ctrl_l & MODE16) {
        if (!rate)
            return;
        uint64_t w = value16(t);
        uint64_t sub = n * rate;
        uint64_t after = sub > w ? reload(b, w, sub, (uint64_t)(t->pre_h << 8 | t->pre_l)) : w - sub;
        set8(&t->lo, after % (256u * PM_UNIT));
        t->hi.count = (uint8_t)(after / (256u * PM_UNIT));
        if (sub > w) {
            t->hi.part = 0;
            raise(b, irq_hi[k], b->now + n);
            return;
        }
        if (k == 2 && w / PM_UNIT > pivot16(t) && after / PM_UNIT <= pivot16(t))
            raise(b, IRQ_PIVOT, b->now + n);
        return;
    }
    if (rate && run_half(b, &t->lo, n * rate, t->pre_l))
        raise(b, irq_lo[k], b->now + n);
    rate = half_rate(b, t, 1);
    if (!rate)
        return;
    uint8_t before = t->hi.count;
    if (run_half(b, &t->hi, n * rate, t->pre_h))
        raise(b, irq_hi[k], b->now + n);
    else if (k == 2 && before > t->pvt_h && t->hi.count <= t->pvt_h)
        raise(b, IRQ_PIVOT, b->now + n);
}

static void count_256(pm_timers *b, uint64_t when)
{
    b->t256_count++;
    if (!(b->t256_count & 7u))
        raise(b, IRQ_32HZ, when);
    if (!(b->t256_count & 31u))
        raise(b, IRQ_8HZ, when);
    if (!(b->t256_count & 127u))
        raise(b, IRQ_2HZ, when);
    if (!b->t256_count)
        raise(b, IRQ_1HZ, when);
}

static uint64_t next_256(const pm_timers *b)
{
    if (!(b->t256_ctrl & 1u))
        return PM_NEVER;
    const pm_rates *r = b->rates;
    return b->now + (r->t256_unit - b->t256_part + r->t256_step - 1u) / r->t256_step;
}

static void advance(pm_timers *b, uint64_t t1)
{
    uint64_t n = t1 - b->now;
    for (int k = 0; k < 3; k++)
        timer_run(b, k, n);
    if (b->t256_ctrl & 1u) {
        b->t256_part += n * b->rates->t256_step;
        if (b->t256_part >= b->rates->t256_unit) {
            b->t256_part -= b->rates->t256_unit;
            count_256(b, t1);
        }
    }
    if (b->sec_ctrl & 1u) {
        uint64_t s = b->sec_part + n;
        b->sec_count = (uint32_t)((b->sec_count + s / SECOND) & 0xFFFFFFu);
        b->sec_part = (uint32_t)(s % SECOND);
    }
    b->now = t1;
}

uint64_t pm_timers_next_event(const pm_timers *b)
{
    uint64_t best = next_256(b);
    for (int k = 0; k < 3; k++)
        best = earlier(best, timer_next(b, k));
    return best;
}

void pm_timers_catch_up(pm_timers *b, uint64_t until)
{
    while (b->now < until)
        advance(b, earlier(pm_timers_next_event(b), until));
}

void pm_timers_reset(pm_timers *b, pm_timers_irq *irq, void *opaque)
{
    memset(b, 0, sizeof *b);
    for (int k = 0; k < 3; k++) {
        b->t[k].pre_l = 0xFFu;
        b->t[k].pre_h = 0xFFu;
    }
    b->sec_ctrl = 1u;
    b->rates = &pm_rates_exact;
    b->irq = irq;
    b->opaque = opaque;
}

int pm_timers_owns(uint8_t reg)
{
    return (reg >= 0x08u && reg <= 0x0Bu) || (reg >= 0x18u && reg <= 0x1Du) || (reg >= 0x30u && reg <= 0x41u) ||
           (reg >= 0x48u && reg <= 0x4Fu);
}

static pm_timer *timer_of(pm_timers *b, uint8_t reg)
{
    if (reg >= 0x48u)
        return &b->t[2];
    if (reg >= 0x38u)
        return &b->t[1];
    return &b->t[0];
}

static uint8_t ctrl_read(const pm_timer *t, int high)
{
    if (t->ctrl_l & MODE16)
        return high ? (uint8_t)(t->ctrl_h & 0x08u) : (uint8_t)(t->ctrl_l & 0x85u);
    return high ? (uint8_t)(t->ctrl_h & 0x0Du) : (uint8_t)(t->ctrl_l & 0x0Du);
}

uint8_t pm_timers_read(pm_timers *b, uint64_t now, uint8_t reg)
{
    pm_timers_catch_up(b, now);
    switch (reg) {
    case 0x08:
        return b->sec_ctrl & 1u;
    case 0x09:
        return (uint8_t)b->sec_count;
    case 0x0A:
        return (uint8_t)(b->sec_count >> 8);
    case 0x0B:
        return (uint8_t)(b->sec_count >> 16);
    case 0x18:
        return b->t[0].scale;
    case 0x19:
        return b->t[0].osc & 0x33u;
    case 0x1A:
        return b->t[1].scale;
    case 0x1B:
        return b->t[1].osc & 0x03u;
    case 0x1C:
        return b->t[2].scale;
    case 0x1D:
        return b->t[2].osc & 0x03u;
    case 0x40:
        return b->t256_ctrl;
    case 0x41:
        return b->t256_count;
    default:
        break;
    }
    const pm_timer *t = timer_of(b, reg);
    switch (reg & 7u) {
    case 0:
        return ctrl_read(t, 0);
    case 1:
        return ctrl_read(t, 1);
    case 2:
        return t->pre_l;
    case 3:
        return t->pre_h;
    case 4:
        return t->pvt_l;
    case 5:
        return t->pvt_h;
    case 6:
        return t->lo.count;
    default:
        return t->hi.count;
    }
}

void pm_timers_write(pm_timers *b, uint64_t now, uint8_t reg, uint8_t value)
{
    pm_timers_catch_up(b, now);
    switch (reg) {
    case 0x08:
        if (value & CTRL_RESET)
            b->sec_count = 0;
        b->sec_ctrl = value & 1u;
        return;
    case 0x18:
        b->t[0].scale = value;
        return;
    case 0x19:
        b->t[0].osc = value & 0x33u;
        return;
    case 0x1A:
        b->t[1].scale = value;
        return;
    case 0x1B:
        b->t[1].osc = value & 0x03u;
        return;
    case 0x1C:
        b->t[2].scale = value;
        return;
    case 0x1D:
        b->t[2].osc = value & 0x03u;
        return;
    case 0x40:
        b->t256_ctrl = value & 1u;
        if (value & CTRL_RESET) {
            b->t256_count = 0;
            b->t256_part = 0;
        }
        return;
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x41:
        return;
    default:
        break;
    }
    pm_timer *t = timer_of(b, reg);
    switch (reg & 7u) {
    case 0:
        t->ctrl_l = value & 0x8Du;
        if (value & CTRL_RESET) {
            if (value & MODE16) {
                uint64_t w = (uint64_t)(t->pre_h << 8 | t->pre_l) * PM_UNIT;
                if (!b->rates->step_at_once)
                    w += PM_UNIT - 1u;
                set8(&t->lo, w % (256u * PM_UNIT));
                t->hi.count = (uint8_t)(w / (256u * PM_UNIT));
                t->hi.part = 0;
            } else {
                load(b, &t->lo, t->pre_l);
            }
        }
        return;
    case 1:
        t->ctrl_h = value & 0x0Du;
        if (value & CTRL_RESET && !(t->ctrl_l & MODE16))
            load(b, &t->hi, t->pre_h);
        return;
    case 2:
        t->pre_l = value;
        return;
    case 3:
        t->pre_h = value;
        return;
    case 4:
        t->pvt_l = value;
        return;
    case 5:
        t->pvt_h = value;
        return;
    default:
        return;
    }
}
