/**
 * @file ticalc68_irq.c
 * @brief Interrupts and the programmable timer; see ticalc68_irq.h.
 */
#include "ticalc68_irq.h"

void ticalc68_irq_init(ticalc68_irq *q, unsigned hw)
{
    q->hw = hw;
    q->s = (ticalc68_irq_state){0};
    q->s.ctl = 0x1B;
    q->s.start = q->s.counter = hw == 1 ? 0xB2 : 0xCC;
}

static uint8_t bit_of(unsigned level)
{
    return (uint8_t)(1u << (level - 1));
}

void ticalc68_irq_raise(ticalc68_irq *q, unsigned level)
{
    if (level < 1 || level > 7)
        return;
    q->s.pending |= bit_of(level);
    if (q->s.halted && (level == 6 || (level <= 5 && (q->s.wake & bit_of(level)))))
        q->s.halted = false;
}

void ticalc68_irq_clear(ticalc68_irq *q, unsigned level)
{
    if (level >= 1 && level <= 7)
        q->s.pending &= (uint8_t)~bit_of(level);
}

unsigned ticalc68_irq_level(const ticalc68_irq *q)
{
    for (unsigned l = 7; l >= 1; l--)
        if (q->s.pending & bit_of(l))
            return l;
    return 0;
}

void ticalc68_irq_take(ticalc68_irq *q, unsigned level)
{
    if (level == 1 || level == 3 || level == 5 || level == 7)
        ticalc68_irq_clear(q, level);
}

/// coverage: ticalc/m68k-registers 0x600005
void ticalc68_irq_halt(ticalc68_irq *q, uint8_t wake_mask)
{
    q->s.wake = wake_mask & 0x1F;
    q->s.halted = true;
    if ((q->s.pending & 0x20) || (q->s.pending & q->s.wake))
        q->s.halted = false;
}

bool ticalc68_irq_halted(const ticalc68_irq *q)
{
    return q->s.halted;
}

void ticalc68_irq_set_misc(ticalc68_irq *q, uint8_t misc)
{
    q->s.inhibit = q->hw >= 2 && (misc & 6) == 4;
}

uint8_t ticalc68_irq_ctl_read(const ticalc68_irq *q)
{
    return q->s.ctl;
}

/// coverage: ticalc/m68k-registers 0x600015
void ticalc68_irq_ctl_write(ticalc68_irq *q, uint8_t value)
{
    q->s.ctl = value;
}

uint8_t ticalc68_irq_timer_read(const ticalc68_irq *q)
{
    return q->s.counter;
}

/// coverage: ticalc/m68k-registers 0x600017
void ticalc68_irq_timer_write(ticalc68_irq *q, uint8_t value)
{
    q->s.start = q->s.counter = value;
    q->s.reload_next = false;
}

static bool run_counter(ticalc68_irq_state *s, uint64_t k)
{
    bool fired = false;
    while (k) {
        if (s->reload_next) {
            s->counter = s->start;
            s->reload_next = false;
            k--;
            continue;
        }
        uint64_t steps = 0x100u - s->counter;
        if (k >= steps) {
            k -= steps;
            s->counter = 0;
            s->reload_next = true;
            fired = true;
        } else {
            s->counter = (uint8_t)(s->counter + k);
            k = 0;
        }
    }
    return fired;
}

uint64_t ticalc68_irq_advance(ticalc68_irq *q, uint64_t cycles, uint8_t misc)
{
    ticalc68_irq_state *s = &q->s;
    uint32_t cpu = ticalc68_cpu_hz(q->hw);
    uint64_t hz = ticalc68_osc2_hz(q->hw);
    if (q->hw >= 2 && (misc & 6) == 0)
        hz = hz * 11 / 16;
    s->osc_acc += cycles * hz;
    uint64_t ticks = s->osc_acc / cpu;
    s->osc_acc %= cpu;
    if (!(s->ctl & 2))
        return 0;
    bool timers_on = !(s->ctl & 0x80) && !q->s.inhibit;
    s->l1_acc += (uint32_t)(ticks & 0x7FF);
    uint64_t n1 = (ticks >> 11) + (s->l1_acc >> 11);
    s->l1_acc &= 0x7FF;
    if (n1 && timers_on)
        ticalc68_irq_raise(q, 1);
    if ((s->ctl & 4) && q->hw < 3) {
        uint64_t t = (uint64_t)s->l3_acc + ticks;
        s->l3_acc = (uint32_t)(t & 0x7FFFF);
        if ((t >> 19) && timers_on)
            ticalc68_irq_raise(q, 3);
    }
    if (s->ctl & 8) {
        static const uint8_t shift[4] = {5, 9, 12, 18};
        unsigned sh = shift[(s->ctl >> 4) & 3];
        uint64_t t = (uint64_t)s->t_acc + ticks;
        s->t_acc = (uint32_t)(t & ((1u << sh) - 1));
        if (run_counter(s, t >> sh) && timers_on)
            ticalc68_irq_raise(q, 5);
    }
    return ticks;
}
