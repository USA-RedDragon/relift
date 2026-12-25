/**
 * @file ticalc68_rtc.h
 * @brief The real-time clock of the hardware 2 and later 68000 calculators
 * (port 700014).
 *
 * Facts: J89hw.txt (see ticalc_model.h), port 700014 and 70001F: a 16-bit
 * value incremented every 2^13 seconds (the page's statement, kept as is;
 * stage 4 checks it against the oracle). It counts only while 70001F bits
 * 2-1 are both set (the OS sets them at reset); the whole word must be read
 * (the device returns consistent halves, a byte-wise read of a live clock
 * is the caller's risk). It keeps its value when stopped. Writes need the
 * Protection disabled (the asic enforces that). Time is in CPU clocks.
 */
#ifndef RELIFT_TICALC68_RTC_H
#define RELIFT_TICALC68_RTC_H

#include "ticalc_model.h"

/** @brief Seconds per increment. */
enum { TICALC68_RTC_PERIOD_S = 8192 };

/** @brief Everything a save state holds. */
typedef struct ticalc68_rtc {
    unsigned hw;
    uint16_t value;
    uint64_t sub;
} ticalc68_rtc;

/** @brief Power on: zero. */
void ticalc68_rtc_init(ticalc68_rtc *r, unsigned hw);
/** @brief Runs over CPU clocks; counting says whether 70001F bits 2-1 are 11. */
void ticalc68_rtc_advance(ticalc68_rtc *r, uint64_t cycles, bool counting);
/** @brief Byte read of 700014 (index 0) or 700015 (index 1). */
uint8_t ticalc68_rtc_read(const ticalc68_rtc *r, unsigned index);
/** @brief Byte write. */
void ticalc68_rtc_write(ticalc68_rtc *r, unsigned index, uint8_t value);

#endif
