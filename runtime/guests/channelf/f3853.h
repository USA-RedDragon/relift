/**
 * @file f3853.h
 * @brief The Fairchild 3853 SMI's I/O side as a Channel F cartridge carries
 * it: the programmable interrupt vector, the interrupt control register, the
 * 8-bit shift-register timer and the external interrupt input, with the
 * request flip-flop that drives the CPU's INT REQ.
 *
 * Ported from MAME's src/devices/machine/f3853.cpp (BSD-3-Clause, Wilbert
 * Pol, hap); see NOTICE.
 *
 * Time is in CPU clocks from power on. The timer counts once per 31 clocks.
 * Writing a value v other than 0xFF to the timer port starts it; the
 * interrupt comes after 31 times the number of shift steps from v to 0xFE,
 * then every 31 * 255 clocks. 0xFF stops it. Port offsets 0 and 1 are the
 * vector's high and low bytes (read and write), 2 the interrupt control
 * (bits 0-1: 1 external, 3 timer), 3 the timer (write only).
 */
#ifndef RELIFT_CHANNELF_F3853_H
#define RELIFT_CHANNELF_F3853_H

#include <stdbool.h>
#include <stdint.h>

/** @brief CPU clocks per timer count. */
#define F3853_PRESCALER 31u
/** @brief No timer deadline. */
#define F3853_NEVER UINT64_MAX

/** @brief Everything a save state holds. */
typedef struct f3853_state {
    uint16_t vector;
    bool ext_enable;
    bool timer_enable;
    bool request;
    bool ext_line;
    bool priority;
    /** @brief The vector the last acknowledge returned. */
    uint16_t acked;
    /** @brief The clock of the next timer interrupt, or F3853_NEVER. */
    uint64_t deadline;
    /** @brief The clock the device has run to. */
    uint64_t clock;
} f3853_state;

/** @brief The device. */
typedef struct f3853 {
    f3853_state s;
} f3853;

/** @brief Power on: vector 0, interrupts disabled, timer stopped. */
void f3853_reset(f3853 *d);
/** @brief Runs the timer up to clock until. */
void f3853_catch_up(f3853 *d, uint64_t until);
/** @brief The first clock after now at which the request may change on its own, or F3853_NEVER. */
uint64_t f3853_next_event(const f3853 *d);
/** @brief Catches up to now, then reads port offset (0-3). */
uint8_t f3853_read(f3853 *d, uint64_t now, uint8_t offset);
/** @brief Catches up to now, then writes port offset (0-3). */
void f3853_write(f3853 *d, uint64_t now, uint8_t offset, uint8_t data);
/** @brief Catches up to now, then drives the external interrupt input; a rising edge requests when enabled. */
void f3853_ext_int(f3853 *d, uint64_t now, bool level);
/** @brief INT REQ: the request flip-flop is set and the priority input is low. */
bool f3853_int_req(const f3853 *d);
/** @brief The CPU takes the interrupt: clears the request and returns the vector (bit 7 set for external, clear for timer). */
uint16_t f3853_acknowledge(f3853 *d);
/** @brief The number of timer counts from value to the interrupt; 0xFF gives 0xFF (stopped). */
uint8_t f3853_counts(uint8_t value);

#endif
