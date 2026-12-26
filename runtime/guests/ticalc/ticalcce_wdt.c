/**
 * @file ticalcce_wdt.c
 * @brief The TI-84 Plus CE watchdog; see ticalcce_wdt.h.
 */
#include "ticalcce_wdt.h"

#include "ticalcce_reg.h"

void ticalcce_wdt_init(ticalcce_wdt *w)
{
    *w = (ticalcce_wdt){0};
}

static void normalize(ticalcce_wdt *w)
{
    if (w->in_pulse && w->pulse == 0) {
        w->in_pulse = false;
    } else if (!w->in_pulse && w->counter == 0) {
        w->counter = w->load;
        w->status = 1;
        w->in_pulse = true;
    }
}

static void flag(ticalcce_wdt *w)
{
    w->status = 1;
    if (w->control & 2)
        w->out |= TICALCCE_WDT_RESET;
    if (w->control & 4)
        w->out |= TICALCCE_WDT_NMI;
}

static void run_cpu(ticalcce_wdt *w, uint64_t n)
{
    uint64_t period = (uint64_t)w->load + 1 + (uint64_t)w->width + 1;
    while (n) {
        if (!w->in_pulse && w->counter == w->load && w->pulse == w->width && n >= period) {
            flag(w);
            n %= period;
            continue;
        }
        if (w->in_pulse) {
            uint64_t need = (uint64_t)w->pulse + 1;
            if (n < need) {
                w->pulse = (uint8_t)(w->pulse - n);
                return;
            }
            n -= need;
            w->pulse = w->width;
            w->in_pulse = false;
        } else {
            uint64_t need = (uint64_t)w->counter + 1;
            if (n < need) {
                w->counter -= (uint32_t)n;
                return;
            }
            n -= need;
            w->counter = w->load;
            w->in_pulse = true;
            w->pulse = w->width;
            flag(w);
        }
    }
}

void ticalcce_wdt_advance(ticalcce_wdt *w, uint64_t cycles, uint32_t cpu_hz)
{
    if (!(w->control & 1))
        return;
    if (!(w->control & 0x10)) {
        run_cpu(w, cycles);
        return;
    }
    uint64_t left = cycles;
    while (left) {
        if (w->in_pulse) {
            uint64_t need = (uint64_t)w->pulse + 1;
            if (left < need) {
                w->pulse = (uint8_t)(w->pulse - left);
                return;
            }
            left -= need;
            w->pulse = w->width;
            w->in_pulse = false;
            continue;
        }
        uint64_t ticks = (uint64_t)w->counter + 1;
        uint64_t have = (left * 32768u + w->acc) / cpu_hz;
        if (have < ticks) {
            w->acc = (left * 32768u + w->acc) % cpu_hz;
            w->counter -= (uint32_t)have;
            return;
        }
        uint64_t cost = (ticks * cpu_hz - w->acc + 32767) / 32768;
        if (cost > left)
            cost = left;
        w->acc = (cost * 32768u + w->acc) - ticks * cpu_hz;
        left -= cost;
        w->counter = w->load;
        w->in_pulse = true;
        w->pulse = w->width;
        flag(w);
    }
}

/// coverage: ticalc/ce-registers 0x6000
uint8_t ticalcce_wdt_read(const ticalcce_wdt *w, unsigned offset)
{
    offset &= 0x1F;
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x00:
        return ticalcce_get8(w->counter, b);
    case 0x04:
        return ticalcce_get8(w->load, b);
    case 0x0C:
        return b ? 0 : w->control;
    case 0x10:
        return b ? 0 : w->status;
    case 0x18:
        return b ? 0 : w->pulse;
    case 0x1C:
        return ticalcce_get8(0x00010602u, b);
    default:
        return 0;
    }
}

void ticalcce_wdt_write(ticalcce_wdt *w, unsigned offset, uint8_t value)
{
    offset &= 0x1F;
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x04:
        w->load = ticalcce_put8(w->load, b, value);
        break;
    case 0x08:
        if (b == 0 && value == 0xB9) {
            w->counter = w->load;
            normalize(w);
        }
        break;
    case 0x0C:
        if (b == 0) {
            w->control = value & 0x1F;
            normalize(w);
        }
        break;
    case 0x14:
        w->status = 0;
        break;
    case 0x18:
        if (b == 0)
            w->width = value;
        w->pulse = w->width;
        normalize(w);
        break;
    default:
        break;
    }
}

unsigned ticalcce_wdt_take(ticalcce_wdt *w)
{
    unsigned o = w->out;
    w->out = 0;
    return o;
}
