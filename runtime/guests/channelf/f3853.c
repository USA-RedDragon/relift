/**
 * @file f3853.c
 * @brief The 3853 SMI's vector, interrupt control and shift-register timer
 * in relift's lazy catch-up shape.
 *
 * Ported from MAME src/devices/machine/f3853.cpp, BSD-3-Clause,
 * copyright-holders Wilbert Pol, hap. The license text is in NOTICE.
 */
#include "f3853.h"

#include <string.h>

uint8_t f3853_counts(uint8_t value)
{
    if (value == 0xFFu)
        return 0xFFu;
    uint8_t reg = 0xFE;
    for (int i = 0xFE; i >= 0; i--) {
        if (reg == value)
            return (uint8_t)i;
        uint8_t in = (uint8_t)(((reg >> 7) ^ (reg >> 5) ^ (reg >> 4) ^ (reg >> 3) ^ 1u) & 1u);
        reg = (uint8_t)(reg << 1 | in);
    }
    return 0;
}

void f3853_reset(f3853 *d)
{
    memset(d, 0, sizeof *d);
    d->s.deadline = F3853_NEVER;
}

void f3853_catch_up(f3853 *d, uint64_t until)
{
    if (until <= d->s.clock)
        return;
    d->s.clock = until;
    if (d->s.deadline == F3853_NEVER || d->s.deadline > until)
        return;
    const uint64_t period = (uint64_t)F3853_PRESCALER * 0xFFu;
    uint64_t steps = (until - d->s.deadline) / period + 1u;
    d->s.deadline += steps * period;
    if (d->s.timer_enable)
        d->s.request = true;
}

uint64_t f3853_next_event(const f3853 *d)
{
    if (!d->s.timer_enable || d->s.request)
        return F3853_NEVER;
    return d->s.deadline;
}

uint8_t f3853_read(f3853 *d, uint64_t now, uint8_t offset)
{
    f3853_catch_up(d, now);
    switch (offset & 3u) {
    case 0:
        return (uint8_t)(d->s.vector >> 8);
    case 1:
        return (uint8_t)d->s.vector;
    default:
        return 0;
    }
}

void f3853_write(f3853 *d, uint64_t now, uint8_t offset, uint8_t data)
{
    f3853_catch_up(d, now);
    switch (offset & 3u) {
    case 0:
        d->s.vector = (uint16_t)(data << 8 | (d->s.vector & 0x00FFu));
        break;
    case 1:
        d->s.vector = (uint16_t)(data | (d->s.vector & 0xFF00u));
        break;
    case 2:
        d->s.ext_enable = (data & 3u) == 1u;
        d->s.timer_enable = (data & 3u) == 3u;
        break;
    default:
        d->s.request = false;
        d->s.deadline = data == 0xFFu ? F3853_NEVER : now + (uint64_t)F3853_PRESCALER * f3853_counts(data);
        break;
    }
}

void f3853_ext_int(f3853 *d, uint64_t now, bool level)
{
    f3853_catch_up(d, now);
    if (!d->s.ext_line && level && d->s.ext_enable)
        d->s.request = true;
    d->s.ext_line = level;
}

bool f3853_int_req(const f3853 *d) { return d->s.request && !d->s.priority; }

uint16_t f3853_acknowledge(f3853 *d)
{
    uint16_t v = d->s.vector;
    if (d->s.ext_enable && !d->s.priority && d->s.request) {
        d->s.request = false;
        v = (uint16_t)(d->s.vector | 0x0080u);
    } else if (d->s.timer_enable && !d->s.priority && d->s.request) {
        d->s.request = false;
        v = (uint16_t)(d->s.vector & ~0x0080u);
    }
    d->s.acked = v;
    return v;
}
