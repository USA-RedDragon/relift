#include "pia.h"

#include <string.h>

static bool port_irq(uint8_t cr)
{
    bool i1 = (cr & 0x80u) && (cr & 0x01u);
    bool i2 = (cr & 0x40u) && !(cr & 0x20u) && (cr & 0x08u);
    return i1 || i2;
}

static void update_irq(rl_a8_pia *p, uint64_t cycle)
{
    bool irq = port_irq(p->s.cra) || port_irq(p->s.crb);
    if (irq == p->s.irq)
        return;
    p->s.irq = irq;
    if (p->bus.irq)
        p->bus.irq(p->bus.user, irq, cycle);
}

static bool c2_level(uint8_t cr)
{
    if (!(cr & 0x20u))
        return true;
    if (cr & 0x10u)
        return (cr & 0x08u) != 0;
    return true;
}

uint8_t rl_a8_pia_portb_lines(const rl_a8_pia *p)
{
    return (uint8_t)((p->s.orb & p->s.ddrb) | ~p->s.ddrb);
}

uint8_t rl_a8_pia_porta_lines(const rl_a8_pia *p)
{
    return (uint8_t)(((p->s.ora & p->s.ddra) | ~p->s.ddra) & p->s.in_a);
}

static void notify_portb(rl_a8_pia *p, uint64_t cycle)
{
    if (p->bus.portb)
        p->bus.portb(p->bus.user, rl_a8_pia_portb_lines(p), cycle);
}

void rl_a8_pia_reset(rl_a8_pia *p, const rl_a8_pia_bus *bus, uint64_t cycle)
{
    uint8_t in_a = bus ? 0xFFu : p->s.in_a, in_b = bus ? 0xFFu : p->s.in_b;
    bool ca1 = bus ? true : p->s.ca1, cb1 = bus ? true : p->s.cb1;
    memset(&p->s, 0, sizeof p->s);
    if (bus)
        p->bus = *bus;
    p->s.in_a = in_a;
    p->s.in_b = in_b;
    p->s.ca1 = ca1;
    p->s.cb1 = cb1;
    p->s.ca2 = p->s.cb2 = true;
    if (p->bus.ca2)
        p->bus.ca2(p->bus.user, true, cycle);
    if (p->bus.cb2)
        p->bus.cb2(p->bus.user, true, cycle);
    if (p->bus.irq)
        p->bus.irq(p->bus.user, false, cycle);
    notify_portb(p, cycle);
}

uint8_t rl_a8_pia_peek(const rl_a8_pia *p, uint8_t addr)
{
    const rl_a8_pia_state *s = &p->s;
    switch (addr & 3u) {
    case RL_A8_PORTA:
        if (!(s->cra & 0x04u))
            return s->ddra;
        return (uint8_t)(((s->ora & s->ddra) | ~s->ddra) & s->in_a);
    case RL_A8_PORTB:
        if (!(s->crb & 0x04u))
            return s->ddrb;
        return (uint8_t)((s->orb & s->ddrb) | (s->in_b & ~s->ddrb));
    case RL_A8_PACTL:
        return s->cra;
    default:
        return s->crb;
    }
}

uint8_t rl_a8_pia_read(rl_a8_pia *p, uint8_t addr, uint64_t cycle)
{
    uint8_t v = rl_a8_pia_peek(p, addr);
    unsigned reg = addr & 3u;
    if (reg == RL_A8_PORTA && (p->s.cra & 0x04u)) {
        p->s.cra &= 0x3Fu;
        update_irq(p, cycle);
    } else if (reg == RL_A8_PORTB && (p->s.crb & 0x04u)) {
        p->s.crb &= 0x3Fu;
        update_irq(p, cycle);
    }
    return v;
}

static void write_control(rl_a8_pia *p, unsigned port, uint8_t data, uint64_t cycle)
{
    uint8_t *cr = port ? &p->s.crb : &p->s.cra;
    uint8_t old = *cr;
    uint8_t flags = old & 0xC0u;
    bool was_output = (old & 0x20u) != 0;
    bool now_output = (data & 0x20u) != 0;
    if (now_output)
        flags &= 0x80u;
    if (port && was_output && !now_output && p->s.cb2_rose)
        flags |= 0x40u;
    if (!port && !now_output && (data & 0x30u) == 0x10u && p->s.ca2_was_low)
        flags |= 0x40u;
    *cr = (uint8_t)(flags | (data & 0x3Fu));
    bool level = c2_level(*cr);
    if (port) {
        if (now_output && !p->s.cb2 && level)
            p->s.cb2_rose = true;
        if (!now_output)
            p->s.cb2_rose = false;
        if (level != p->s.cb2) {
            p->s.cb2 = level;
            if (p->bus.cb2)
                p->bus.cb2(p->bus.user, level, cycle);
        }
    } else {
        if (now_output)
            p->s.ca2_was_low = !level;
        else
            p->s.ca2_was_low = false;
        if (level != p->s.ca2) {
            p->s.ca2 = level;
            if (p->bus.ca2)
                p->bus.ca2(p->bus.user, level, cycle);
        }
    }
    update_irq(p, cycle);
}

void rl_a8_pia_write(rl_a8_pia *p, uint8_t addr, uint8_t data, uint64_t cycle)
{
    switch (addr & 3u) {
    case RL_A8_PORTA:
        if (p->s.cra & 0x04u)
            p->s.ora = data;
        else
            p->s.ddra = data;
        break;
    case RL_A8_PORTB:
        if (p->s.crb & 0x04u)
            p->s.orb = data;
        else
            p->s.ddrb = data;
        notify_portb(p, cycle);
        break;
    case RL_A8_PACTL:
        write_control(p, 0, data, cycle);
        break;
    default:
        write_control(p, 1, data, cycle);
        break;
    }
}

void rl_a8_pia_set_input(rl_a8_pia *p, unsigned port, uint8_t lines, uint64_t cycle)
{
    (void)cycle;
    if (port)
        p->s.in_b = lines;
    else
        p->s.in_a = lines;
}

void rl_a8_pia_set_c1(rl_a8_pia *p, unsigned port, bool level, uint64_t cycle)
{
    bool *line = port ? &p->s.cb1 : &p->s.ca1;
    uint8_t *cr = port ? &p->s.crb : &p->s.cra;
    bool old = *line;
    *line = level;
    if (old == level)
        return;
    bool rising = level && !old;
    bool want_rising = (*cr & 0x02u) != 0;
    if (rising == want_rising)
        *cr |= 0x80u;
    update_irq(p, cycle);
}
