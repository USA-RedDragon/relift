/**
 * @file ticalcce_rtc.c
 * @brief The TI-84 Plus CE clock; see ticalcce_rtc.h.
 */
#include "ticalcce_rtc.h"

#include "ticalcce_reg.h"

void ticalcce_rtc_init(ticalcce_rtc *r)
{
    *r = (ticalcce_rtc){0};
}

static void fire(ticalcce_rtc *r, unsigned bit)
{
    if (bit == 5 || (r->control & (2u << bit)))
        r->status |= (uint8_t)(1u << bit);
}

static void tick(ticalcce_rtc *r)
{
    bool minute = false, hour = false, day = false;
    if (++r->sec == 60) {
        r->sec = 0;
        minute = true;
        if (++r->min == 60) {
            r->min = 0;
            hour = true;
            if (++r->hour == 24) {
                r->hour = 0;
                day = true;
                r->day++;
            }
        }
    }
    if (r->control & 0x80) {
        r->l_sec = r->sec;
        r->l_min = r->min;
        r->l_hour = r->hour;
        r->l_day = r->day;
    }
    fire(r, 0);
    if (minute)
        fire(r, 1);
    if (hour)
        fire(r, 2);
    if (day)
        fire(r, 3);
    if (r->sec == r->alarm_sec && r->min == r->alarm_min && r->hour == r->alarm_hour)
        fire(r, 4);
}

void ticalcce_rtc_advance(ticalcce_rtc *r, uint64_t cycles, uint32_t cpu_hz)
{
    r->busy_cycles = r->busy_cycles > cycles ? r->busy_cycles - cycles : 0;
    if (!(r->control & 1))
        return;
    r->acc += cycles * 32768u;
    uint64_t period = (uint64_t)cpu_hz * 32768u;
    uint64_t seconds = r->acc / period;
    r->acc %= period;
    for (uint64_t i = 0; i < seconds; i++)
        tick(r);
}

/// coverage: ticalc/ce-registers 0x8000
uint8_t ticalcce_rtc_read(const ticalcce_rtc *r, unsigned offset)
{
    offset &= 0x7F;
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x00:
        return b ? 0 : r->l_sec;
    case 0x04:
        return b ? 0 : r->l_min;
    case 0x08:
        return b ? 0 : r->l_hour;
    case 0x0C:
        return b < 2 ? ticalcce_get8(r->l_day, b) : 0;
    case 0x10:
        return b ? 0 : r->alarm_sec;
    case 0x14:
        return b ? 0 : r->alarm_min;
    case 0x18:
        return b ? 0 : r->alarm_hour;
    case 0x20:
        return b ? 0 : r->control;
    case 0x24:
        return b ? 0 : r->load_sec;
    case 0x28:
        return b ? 0 : r->load_min;
    case 0x2C:
        return b ? 0 : r->load_hour;
    case 0x30:
        return b < 2 ? ticalcce_get8(r->load_day, b) : 0;
    case 0x34:
        return b ? 0 : r->status;
    case 0x3C:
        return ticalcce_get8(0x00010500u, b);
    case 0x40:
        return b ? 0 : (r->busy_cycles ? 0x08 : 0);
    case 0x44:
        return ticalcce_get8((uint32_t)(r->l_sec & 0x3F) | (uint32_t)(r->l_min & 0x3F) << 6 | (uint32_t)(r->l_hour & 0x1F) << 12 | (uint32_t)(r->l_day & 0x7FFF) << 17, b);
    default:
        return 0;
    }
}

void ticalcce_rtc_write(ticalcce_rtc *r, unsigned offset, uint8_t value, uint32_t cpu_hz)
{
    offset &= 0x7F;
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x10:
        if (!b)
            r->alarm_sec = value;
        break;
    case 0x14:
        if (!b)
            r->alarm_min = value;
        break;
    case 0x18:
        if (!b)
            r->alarm_hour = value;
        break;
    case 0x20:
        if (b)
            break;
        r->control = (uint8_t)(value & 0xBF);
        if (value & 0x40) {
            r->sec = r->l_sec = r->load_sec;
            r->min = r->l_min = r->load_min;
            r->hour = r->l_hour = r->load_hour;
            r->day = r->l_day = r->load_day;
            r->acc = 0;
            r->status |= 0x20;
            r->busy_cycles = (uint64_t)cpu_hz * 300 / 1000000;
        }
        break;
    case 0x24:
        if (!b)
            r->load_sec = value;
        break;
    case 0x28:
        if (!b)
            r->load_min = value;
        break;
    case 0x2C:
        if (!b)
            r->load_hour = value;
        break;
    case 0x30:
        if (b < 2)
            r->load_day = (uint16_t)ticalcce_put8(r->load_day, b, value);
        break;
    case 0x34:
        if (!b)
            r->status &= (uint8_t)~value;
        break;
    default:
        break;
    }
}

bool ticalcce_rtc_line(const ticalcce_rtc *r)
{
    return r->status != 0;
}
