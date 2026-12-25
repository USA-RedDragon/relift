/**
 * @file ticalc_rtc.h
 * @brief The real-time clock of the TI-84 Plus models (ports 40 to 48).
 *
 * Facts: WikiTI 83Plus:Ports:40, :41, :45. The clock counts seconds since
 * midnight 1 January 1997 in a 32-bit value. Port 40 bit 0 turns the clock
 * on; bit 1 is the set command: only a 0 to 1 change of it copies the set
 * registers (ports 41 to 44, least significant byte first) into the clock.
 * Ports 45 to 48 read the current time, 0 while the clock is off, and
 * ignore writes. The clock counts crystal ticks, 32768 to the second.
 */
#ifndef RELIFT_TICALC_RTC_H
#define RELIFT_TICALC_RTC_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Everything a save state holds. */
typedef struct ticalc_rtc {
    uint8_t control;
    uint8_t set[4];
    uint32_t seconds;
    uint32_t sub;
} ticalc_rtc;

/** @brief Power on: clock off, zero. */
void ticalc_rtc_init(ticalc_rtc *r);
/** @brief Runs the clock over crystal ticks. */
void ticalc_rtc_advance(ticalc_rtc *r, uint64_t crystal);
/** @brief Reads port 40 to 48. */
uint8_t ticalc_rtc_read(const ticalc_rtc *r, uint8_t port);
/** @brief Writes port 40 to 44 (45 to 48 ignore writes). */
void ticalc_rtc_write(ticalc_rtc *r, uint8_t port, uint8_t value);

#endif
