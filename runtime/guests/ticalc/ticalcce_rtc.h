/**
 * @file ticalcce_rtc.h
 * @brief The real-time clock of the TI-84 Plus CE (ports 8000-807F,
 * memory-mapped at 0xF30000).
 *
 * Facts: WikiTI 84PCE:Ports:8000. Latched registers (read): 00 seconds,
 * 04 minutes, 08 hours, 0C day (16 bits); alarm registers 10, 14, 18;
 * control 20 (bit 0 tick, bits 1 to 5 the second, minute, hour, day and
 * alarm interrupt enables, bit 6 load, bit 7 latch enable); load registers
 * 24, 28, 2C, 30 (day, 16 bits); interrupt status 34 (bit 0 to 4 second,
 * minute, hour, day, alarm; bit 5 load complete; write 1 clears; any set
 * bit raises the interrupt); revision 3C reads 0x00010500; load status 40;
 * 44 the latched time grouped in one word (seconds bits 0-5, minutes 6-11,
 * hours 12-16, low 15 bits of the day from bit 17).
 *
 * The internal counters tick once per second of the 32768 Hz crystal,
 * counted from CPU clocks at cpu_hz by an exact remainder. The latched
 * registers copy the counters at each second while the latch enable is
 * set. A write of 1 to control bit 6 loads the counters and the latched
 * registers from the load registers.
 *
 * Where the page is silent (relift decisions): the load completes at once
 * (bit 6 reads 0, status bit 5 is set, the load status bits 4 to 7 read 0)
 * except load status bit 3, which stays 1 for 300 microseconds of CPU
 * clock; the alarm fires when the counters match the alarm registers
 * after a second tick; an interrupt status bit is set on its event only
 * where the control register enables it, bit 5 always; all counters and
 * registers are 0 at power on and the latch enable is reset.
 */
#ifndef RELIFT_TICALCCE_RTC_H
#define RELIFT_TICALCCE_RTC_H

#include "ticalc_model.h"

/** @brief Everything a save state holds. */
typedef struct ticalcce_rtc {
    uint8_t sec, min, hour;
    uint16_t day;
    uint8_t l_sec, l_min, l_hour;
    uint16_t l_day;
    uint8_t alarm_sec, alarm_min, alarm_hour;
    uint8_t load_sec, load_min, load_hour;
    uint16_t load_day;
    uint8_t control;
    uint8_t status;
    uint64_t acc;
    uint64_t busy_cycles;
} ticalcce_rtc;

/** @brief Power on: everything 0. */
void ticalcce_rtc_init(ticalcce_rtc *r);
/** @brief Runs over CPU clocks at cpu_hz. */
void ticalcce_rtc_advance(ticalcce_rtc *r, uint64_t cycles, uint32_t cpu_hz);
/** @brief Byte read of offset 0 to 0x7F. */
uint8_t ticalcce_rtc_read(const ticalcce_rtc *r, unsigned offset);
/** @brief Byte write of offset 0 to 0x7F. */
void ticalcce_rtc_write(ticalcce_rtc *r, unsigned offset, uint8_t value, uint32_t cpu_hz);
/** @brief Whether the interrupt line is high (any status bit set). */
bool ticalcce_rtc_line(const ticalcce_rtc *r);

#endif
