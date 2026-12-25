/**
 * @file ticalc_ctimer.c
 * @brief The crystal timers; see ticalc_ctimer.h.
 */
#include "ticalc_ctimer.h"

void ticalc_ctimer_init(ticalc_ctimer *c)
{
    *c = (ticalc_ctimer){0};
}

static uint32_t divisor(uint8_t select)
{
    uint8_t low = select & 0x3F;
    switch (select >> 6) {
    case 1: {
        static const uint32_t crystal[8] = {3, 33, 328, 3277, 1, 16, 256, 4096};
        return low < 8 ? crystal[low] : 0;
    }
    case 2:
    case 3:
        switch (low) {
        case 0x00:
            return 1;
        case 0x01:
            return 2;
        case 0x02:
            return 4;
        case 0x04:
            return 8;
        case 0x08:
            return 16;
        case 0x10:
            return 32;
        case 0x20:
            return 64;
        default:
            return 0;
        }
    default:
        return 0;
    }
}

static void expire(ticalc_ctimer_unit *u)
{
    u->expired = true;
    if (u->armed) {
        u->counter = u->start;
        if (u->loop & 1)
            u->armed = false;
        else
            u->running = false;
    } else {
        u->loop |= 4;
    }
}

static void run(ticalc_ctimer_unit *u, uint64_t ticks)
{
    while (u->running && ticks) {
        uint64_t to_zero = u->counter ? u->counter : 256;
        if (ticks < to_zero) {
            u->counter = (uint8_t)(u->counter - ticks);
            return;
        }
        ticks -= to_zero;
        u->counter = 0;
        expire(u);
    }
}

void ticalc_ctimer_advance(ticalc_ctimer *c, uint64_t cpu, uint64_t crystal, uint32_t prescale)
{
    for (int i = 0; i < 3; i++) {
        ticalc_ctimer_unit *u = &c->t[i];
        uint32_t div = divisor(u->select);
        if (!u->running || !div)
            continue;
        unsigned clock = u->select >> 6;
        if (clock == 3 && prescale > 1)
            div *= prescale;
        u->acc += clock == 1 ? crystal : cpu;
        uint64_t ticks = u->acc / div;
        u->acc %= div;
        run(u, ticks);
    }
}

/// coverage: ticalc/ports 0x2D 0x30
uint8_t ticalc_ctimer_read(const ticalc_ctimer *c, uint8_t port)
{
    if (port == 0x2D)
        return c->control;
    const ticalc_ctimer_unit *u = &c->t[(port - 0x30) / 3];
    switch ((port - 0x30) % 3) {
    case 0:
        return u->select;
    case 1:
        return u->loop;
    default:
        return u->counter;
    }
}

void ticalc_ctimer_write(ticalc_ctimer *c, uint8_t port, uint8_t value)
{
    if (port == 0x2D) {
        c->control = value & 3;
        return;
    }
    ticalc_ctimer_unit *u = &c->t[(port - 0x30) / 3];
    switch ((port - 0x30) % 3) {
    case 0:
        u->select = value;
        if (!(value >> 6))
            u->running = false;
        break;
    case 1:
        u->loop = value & 3;
        u->armed = true;
        u->expired = false;
        break;
    default:
        u->counter = value;
        u->start = value;
        u->acc = 0;
        u->running = divisor(u->select) != 0;
        break;
    }
}

uint8_t ticalc_ctimer_flags(const ticalc_ctimer *c)
{
    uint8_t f = 0;
    for (int i = 0; i < 3; i++)
        if (c->t[i].expired)
            f |= (uint8_t)(0x20 << i);
    return f;
}

bool ticalc_ctimer_line(const ticalc_ctimer *c)
{
    for (int i = 0; i < 3; i++)
        if (c->t[i].expired && (c->t[i].loop & 2))
            return true;
    return false;
}
