/**
 * @file rtc.h
 * @brief The uPD4990A (uPD1990A compatible) calendar clock of the PC-98,
 * ported from neetan's upd4990a_rtc.rs (BSD-3-Clause, see NOTICE-neetan).
 *
 * The CPU drives it through port 20h: bits 0-2 the command, bit 3 STB, bit
 * 4 CLK, bit 5 DIN; the output bit DOUT is read as bit 0 of PPI port B
 * (33h). Commands (STB rising with CLK low): 0 register hold, 1 register
 * shift, 2 time set, 3 time read; command 7 takes its code from the four
 * serial bits clocked in before. Time read latches the 48-bit register
 * (year, month and day of week, day, hour, minute, second as BCD) and
 * register shift then clocks it out, the second's bit 0 first.
 *
 * The clock is the host's time (Unix seconds, passed by the caller so tests
 * are deterministic) plus the offset the program set. Years 80-99 are 19xx,
 * 00-79 are 20xx.
 */
#ifndef RELIFT_PC98_RTC_H
#define RELIFT_PC98_RTC_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The clock; everything a save state holds. */
typedef struct rl_pc98_rtc {
    uint8_t reg[8];
    unsigned bit_position;
    bool shifting;
    uint8_t data_out, command_lines, serial_command, input_lines;
    int64_t offset_seconds;
    uint8_t dow_offset;
} rl_pc98_rtc;

/** @brief A civil date and time. */
typedef struct rl_pc98_datetime {
    uint16_t year;
    uint8_t month, day, dow, hour, minute, second;
} rl_pc98_datetime;

/** @brief The civil time of unix seconds (dow 0 = Sunday). */
rl_pc98_datetime rl_pc98_datetime_from_unix(int64_t unix_seconds);
/** @brief The Unix seconds of a civil date and time (dow ignored). */
int64_t rl_pc98_datetime_to_unix(const rl_pc98_datetime *t);
/** @brief Power on: register empty, clock equal to the host's. */
void rl_pc98_rtc_reset(rl_pc98_rtc *r);
/** @brief A write of port 20h at host time host_unix. */
void rl_pc98_rtc_write(rl_pc98_rtc *r, uint8_t v, int64_t host_unix);
/** @brief The data output bit (0 or 1). */
uint8_t rl_pc98_rtc_cdat(const rl_pc98_rtc *r);
/** @brief The clock's time at host time host_unix. */
rl_pc98_datetime rl_pc98_rtc_now(const rl_pc98_rtc *r, int64_t host_unix);
/** @brief The six BCD bytes year, month<<4|dow, day, hour, minute, second of a time. */
void rl_pc98_datetime_bcd(const rl_pc98_datetime *t, uint8_t out[6]);

#endif
