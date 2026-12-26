/**
 * @file ticalcce_timer.h
 * @brief The three general-purpose timers of the TI-84 Plus CE (ports
 * 7000-703F, memory-mapped at 0xF20000).
 *
 * Facts: WikiTI 84PCE:Ports:7000. Timer n (0 to 2) has the counter at
 * 0x10 n, the reset value at 0x10 n + 4, match values 1 and 2 at + 8 and
 * + 0xC. The shared control register (0x30, 12 bits) holds per timer
 * bit 3 n enable, bit 3 n + 1 clock (1 for the 32768 Hz crystal, 0 for the
 * CPU clock), bit 3 n + 2 overflow interrupt enable, and bit 9 + n the
 * direction (1 counts up). The status register (0x34) holds per timer bit
 * 3 n match 1, bit 3 n + 1 match 2, bit 3 n + 2 overflow; writing 1 clears.
 * 0x38 stores 12 bits and has no effect. 0x3C reads 0x00010801.
 *
 * Where the page is silent (relift decisions): a counting down timer
 * decrements once per tick and, on the tick that makes it 0, loads the
 * reset value (the period is the reset value in ticks); counting up the
 * counter increments and the tick that would pass 0xFFFFFFFF loads the
 * reset value. A match is set when a tick makes the counter equal to the
 * match value, tested before the reload. The overflow status is set only
 * where the control register enables it. A timer's interrupt line is high
 * while any of its status bits is set. The 32768 Hz ticks come from CPU
 * clocks by an exact remainder (cpu_hz is the clock at the time).
 */
#ifndef RELIFT_TICALCCE_TIMER_H
#define RELIFT_TICALCCE_TIMER_H

#include "ticalc_model.h"

/** @brief Everything a save state holds. */
typedef struct ticalcce_timer {
    uint32_t counter[3];
    uint32_t reload[3];
    uint32_t match[3][2];
    uint32_t control;
    uint32_t status;
    uint32_t mask;
    uint64_t crystal_acc;
} ticalcce_timer;

/** @brief Power on: everything 0 (the OS sets the timers up). */
void ticalcce_timer_init(ticalcce_timer *t);
/** @brief Runs over CPU clocks at cpu_hz. */
void ticalcce_timer_advance(ticalcce_timer *t, uint64_t cycles, uint32_t cpu_hz);
/** @brief Byte read of offset 0 to 0x3F. */
uint8_t ticalcce_timer_read(const ticalcce_timer *t, unsigned offset);
/** @brief Byte write of offset 0 to 0x3F. */
void ticalcce_timer_write(ticalcce_timer *t, unsigned offset, uint8_t value);
/** @brief Whether timer n (0 to 2) has an interrupt pending. */
bool ticalcce_timer_line(const ticalcce_timer *t, unsigned n);

#endif
