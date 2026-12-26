/**
 * @file ticalcce_timer.c
 * @brief The TI-84 Plus CE general-purpose timers; see ticalcce_timer.h.
 */
#include "ticalcce_timer.h"

#include "ticalcce_reg.h"

void ticalcce_timer_init(ticalcce_timer *t)
{
    *t = (ticalcce_timer){0};
}

static void hit_match(ticalcce_timer *t, unsigned n, uint64_t lo, uint64_t hi)
{
    for (unsigned k = 0; k < 2; k++)
        if (t->match[n][k] >= lo && t->match[n][k] <= hi)
            t->status |= 1u << (3 * n + k);
}

static void overflow(ticalcce_timer *t, unsigned n)
{
    if (t->control & (1u << (3 * n + 2)))
        t->status |= 1u << (3 * n + 2);
    t->counter[n] = t->reload[n];
}

static void step(ticalcce_timer *t, unsigned n, uint64_t ticks)
{
    bool up = (t->control >> (9 + n)) & 1;
    uint64_t span = up ? 0x100000000ull : 0;
    while (ticks) {
        uint64_t c = t->counter[n];
        uint64_t to_edge = up ? span - c : (c ? c : 1);
        uint64_t k = ticks < to_edge ? ticks : to_edge;
        ticks -= k;
        if (up) {
            hit_match(t, n, c + 1, c + k > 0xFFFFFFFFull ? 0xFFFFFFFFull : c + k);
            if (k == to_edge)
                overflow(t, n);
            else
                t->counter[n] = (uint32_t)(c + k);
        } else if (c == 0) {
            hit_match(t, n, 0, 0);
            overflow(t, n);
        } else {
            hit_match(t, n, c - k, c - 1);
            if (k == c)
                overflow(t, n);
            else
                t->counter[n] = (uint32_t)(c - k);
        }
        if (k == to_edge && ticks) {
            uint64_t r = t->reload[n];
            uint64_t period = up ? span - r : (r ? r : 1);
            uint64_t whole = ticks / period;
            if (whole) {
                if (up)
                    hit_match(t, n, r + 1, 0xFFFFFFFFull);
                else
                    hit_match(t, n, 0, r ? r - 1 : 0);
                if (t->control & (1u << (3 * n + 2)))
                    t->status |= 1u << (3 * n + 2);
                ticks -= whole * period;
            }
        }
    }
}

void ticalcce_timer_advance(ticalcce_timer *t, uint64_t cycles, uint32_t cpu_hz)
{
    t->crystal_acc += cycles * 32768u;
    uint64_t crystal = t->crystal_acc / cpu_hz;
    t->crystal_acc %= cpu_hz;
    for (unsigned n = 0; n < 3; n++) {
        if (!(t->control & (1u << (3 * n))))
            continue;
        step(t, n, (t->control & (1u << (3 * n + 1))) ? crystal : cycles);
    }
}

/// coverage: ticalc/ce-registers 0x7000
uint8_t ticalcce_timer_read(const ticalcce_timer *t, unsigned offset)
{
    unsigned b = offset & 3;
    if (offset < 0x30) {
        unsigned n = offset >> 4;
        if (n > 2)
            return 0;
        switch ((offset >> 2) & 3) {
        case 0:
            return ticalcce_get8(t->counter[n], b);
        case 1:
            return ticalcce_get8(t->reload[n], b);
        case 2:
            return ticalcce_get8(t->match[n][0], b);
        default:
            return ticalcce_get8(t->match[n][1], b);
        }
    }
    switch (offset & 0x3C) {
    case 0x30:
        return ticalcce_get8(t->control, b);
    case 0x34:
        return ticalcce_get8(t->status, b);
    case 0x38:
        return ticalcce_get8(t->mask, b);
    case 0x3C:
        return ticalcce_get8(0x00010801u, b);
    default:
        return 0;
    }
}

void ticalcce_timer_write(ticalcce_timer *t, unsigned offset, uint8_t value)
{
    unsigned b = offset & 3;
    if (offset < 0x30) {
        unsigned n = offset >> 4;
        if (n > 2)
            return;
        uint32_t *r;
        switch ((offset >> 2) & 3) {
        case 0:
            r = &t->counter[n];
            break;
        case 1:
            r = &t->reload[n];
            break;
        case 2:
            r = &t->match[n][0];
            break;
        default:
            r = &t->match[n][1];
            break;
        }
        *r = ticalcce_put8(*r, b, value);
        return;
    }
    switch (offset & 0x3C) {
    case 0x30:
        t->control = ticalcce_put8(t->control, b, value) & 0xFFF;
        break;
    case 0x34:
        t->status &= ~((uint32_t)value << (8 * b));
        break;
    case 0x38:
        t->mask = ticalcce_put8(t->mask, b, value) & 0xFFF;
        break;
    default:
        break;
    }
}

bool ticalcce_timer_line(const ticalcce_timer *t, unsigned n)
{
    return ((t->status >> (3 * n)) & 7) != 0;
}
