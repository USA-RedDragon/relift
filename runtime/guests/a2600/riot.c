/**
 * @file riot.c
 * @brief The 6532 RIOT, clocked once per CPU cycle behind the CPU.
 *
 * Ported from ares (a26/riot: riot.cpp, io.cpp), with the scheduler thread
 * replaced by a catch-up loop over the same per-cycle step. It carries this
 * notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "riot.h"

#include <string.h>

void a2600_riot_reset(a2600_riot *r)
{
    memset(&r->s, 0, sizeof r->s);
    r->s.interval = 1024;
    r->s.prescaler = 1024;
    r->s.counter = 0xFF;
    r->s.pa7_level = true;
    r->s.pa_in = 0xFF;
    r->s.pb_in = 0xFF;
}

static void clock_timer(a2600_riot_state *s)
{
    s->just_wrapped = false;
    if (--s->prescaler)
        return;
    if (s->timer_flag) {
        s->counter--;
        s->prescaler = 1;
        return;
    }
    s->prescaler = s->interval;
    if (s->counter == 0x00) {
        s->counter = 0xFF;
        s->prescaler = 1;
        s->timer_flag = true;
        s->just_wrapped = true;
        return;
    }
    s->counter--;
}

void a2600_riot_catch_up(a2600_riot *r, uint64_t until)
{
    a2600_riot_state *s = &r->s;
    while (s->clock < until) {
        if (!s->timer_flag && !s->just_wrapped && s->prescaler > 1) {
            uint64_t skip = (uint64_t)s->prescaler - 1;
            if (skip > until - s->clock)
                skip = until - s->clock;
            s->prescaler = (uint16_t)(s->prescaler - skip);
            s->clock += skip;
            continue;
        }
        clock_timer(s);
        s->clock++;
    }
}

uint8_t a2600_riot_read_ram(const a2600_riot *r, uint8_t addr)
{
    return r->s.ram[addr & 0x7F];
}

void a2600_riot_write_ram(a2600_riot *r, uint8_t addr, uint8_t data)
{
    r->s.ram[addr & 0x7F] = data;
}

static uint8_t port_a(const a2600_riot_state *s)
{
    return (uint8_t)((s->pa | (uint8_t)~s->ddra) & s->pa_in);
}

static uint8_t port_b(const a2600_riot_state *s)
{
    return (uint8_t)((s->pb & s->ddrb) | (s->pb_in & (uint8_t)~s->ddrb));
}

static void sample_pa7(a2600_riot_state *s)
{
    bool level = (port_a(s) & 0x80) != 0;
    if (level != s->pa7_level && level == s->pa7_rising)
        s->pa7_flag = true;
    s->pa7_level = level;
}

uint8_t a2600_riot_read(a2600_riot *r, uint64_t time, uint8_t addr)
{
    a2600_riot_state *s = &r->s;
    a2600_riot_catch_up(r, time);
    addr &= 0x1F;
    sample_pa7(s);
    if (!(addr & 0x04)) {
        switch (addr & 0x03) {
        case 0:
            return port_a(s);
        case 1:
            return s->ddra;
        case 2:
            return port_b(s);
        default:
            return s->ddrb;
        }
    }
    if (!(addr & 0x01)) {
        uint8_t data = s->counter;
        s->timer_irq = (addr & 0x08) != 0;
        if (s->timer_flag && !s->just_wrapped) {
            s->timer_flag = false;
            s->prescaler = 1;
        }
        return data;
    }
    uint8_t data = (uint8_t)((s->pa7_flag ? 0x40 : 0) | (s->timer_flag ? 0x80 : 0));
    s->pa7_flag = false;
    return data;
}

void a2600_riot_write(a2600_riot *r, uint64_t time, uint8_t addr, uint8_t data)
{
    static const uint16_t intervals[4] = {1, 8, 64, 1024};
    a2600_riot_state *s = &r->s;
    a2600_riot_catch_up(r, time);
    addr &= 0x1F;
    sample_pa7(s);
    if (!(addr & 0x04)) {
        switch (addr & 0x03) {
        case 0:
            s->pa = data;
            sample_pa7(s);
            return;
        case 1:
            s->ddra = data;
            sample_pa7(s);
            return;
        case 2:
            s->pb = data;
            return;
        default:
            s->ddrb = data;
            return;
        }
    }
    if (!(addr & 0x10)) {
        s->pa7_rising = (addr & 0x01) != 0;
        s->pa7_irq = (addr & 0x02) != 0;
        return;
    }
    s->counter = data;
    s->interval = intervals[addr & 0x03];
    s->prescaler = 1;
    s->timer_irq = (addr & 0x08) != 0;
    s->timer_flag = false;
    s->just_wrapped = false;
}

void a2600_riot_set_port_a(a2600_riot *r, uint64_t time, uint8_t in)
{
    a2600_riot_catch_up(r, time);
    r->s.pa_in = in;
    sample_pa7(&r->s);
}

void a2600_riot_set_port_b(a2600_riot *r, uint64_t time, uint8_t in)
{
    a2600_riot_catch_up(r, time);
    r->s.pb_in = in;
}

bool a2600_riot_irq(const a2600_riot *r)
{
    return (r->s.timer_irq && r->s.timer_flag) || (r->s.pa7_irq && r->s.pa7_flag);
}
