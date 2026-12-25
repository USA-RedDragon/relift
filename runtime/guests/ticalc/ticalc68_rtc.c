/**
 * @file ticalc68_rtc.c
 * @brief The hardware 2+ clock; see ticalc68_rtc.h.
 */
#include "ticalc68_rtc.h"

void ticalc68_rtc_init(ticalc68_rtc *r, unsigned hw)
{
    *r = (ticalc68_rtc){0};
    r->hw = hw;
}

void ticalc68_rtc_advance(ticalc68_rtc *r, uint64_t cycles, bool counting)
{
    if (!counting)
        return;
    uint64_t period = (uint64_t)TICALC68_RTC_PERIOD_S * ticalc68_cpu_hz(r->hw);
    uint64_t total = r->sub + cycles;
    r->value = (uint16_t)(r->value + total / period);
    r->sub = total % period;
}

/// coverage: ticalc/m68k-registers 0x700014
uint8_t ticalc68_rtc_read(const ticalc68_rtc *r, unsigned index)
{
    return (uint8_t)(index ? r->value : r->value >> 8);
}

void ticalc68_rtc_write(ticalc68_rtc *r, unsigned index, uint8_t value)
{
    if (index)
        r->value = (uint16_t)((r->value & 0xFF00) | value);
    else
        r->value = (uint16_t)((r->value & 0x00FF) | (uint16_t)(value << 8));
}
