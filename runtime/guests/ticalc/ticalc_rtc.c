/**
 * @file ticalc_rtc.c
 * @brief The TI-84 Plus clock; see ticalc_rtc.h.
 */
#include "ticalc_rtc.h"

void ticalc_rtc_init(ticalc_rtc *r)
{
    *r = (ticalc_rtc){0};
}

void ticalc_rtc_advance(ticalc_rtc *r, uint64_t crystal)
{
    if (!(r->control & 1))
        return;
    uint64_t total = r->sub + crystal;
    r->seconds += (uint32_t)(total / 32768);
    r->sub = (uint32_t)(total % 32768);
}

/// coverage: ticalc/ports 0x40 0x41 0x45
uint8_t ticalc_rtc_read(const ticalc_rtc *r, uint8_t port)
{
    if (port == 0x40)
        return r->control;
    if (port >= 0x41 && port <= 0x44)
        return r->set[port - 0x41];
    if (port >= 0x45 && port <= 0x48)
        return (r->control & 1) ? (uint8_t)(r->seconds >> (8 * (port - 0x45))) : 0;
    return 0;
}

void ticalc_rtc_write(ticalc_rtc *r, uint8_t port, uint8_t value)
{
    if (port == 0x40) {
        bool was_set = (r->control & 2) != 0;
        r->control = value & 3;
        if (!was_set && (value & 2)) {
            r->seconds = (uint32_t)r->set[0] | (uint32_t)r->set[1] << 8 | (uint32_t)r->set[2] << 16 | (uint32_t)r->set[3] << 24;
            r->sub = 0;
        }
    } else if (port >= 0x41 && port <= 0x44) {
        r->set[port - 0x41] = value;
    }
}
