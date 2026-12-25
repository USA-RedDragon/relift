/**
 * @file ticalc_ctimer.h
 * @brief The three crystal timers (ports 30 to 38) of the TI-83 Plus SE and
 * the 84 Plus models, and the crystal control port 2D.
 *
 * Facts: WikiTI 83Plus:Ports:30 and :2D. Timer n has three ports: the clock
 * select and divisor, the loop control and the counter.
 *
 * Clock select (bits 6-7): 0 off, 1 the crystal, 2 the CPU clock, 3 the CPU
 * clock divided further by the port 2F prescaler (none at 6 MHz). Divisors:
 * crystal 0x40 /3, 0x41 /33, 0x42 /328, 0x43 /3277, 0x44 /1, 0x45 /16,
 * 0x46 /256, 0x47 /4096; CPU 0x00 /1, 0x01 /2, 0x02 /4, 0x04 /8, 0x08 /16,
 * 0x10 /32, 0x20 /64. Other values stop the timer.
 *
 * The counter is a DJNZ: it decrements per tick and the timer expires when
 * it reaches 0; a started value of 0 counts 256. At expiry the expiry flag
 * (port 04 bits 5-7) is set whether or not interrupts are enabled; the
 * interrupt line needs loop control bit 1. Loop control bit 0 loops. A write
 * to the loop control port acknowledges: it clears the expiry flag and the
 * overflow bit (bit 2) and arms the next expiry. An expiry that finds the
 * timer unarmed (no loop control write since the last one, the write that
 * started it counting) sets the overflow bit and the counter runs on past 0
 * to 0xFF. An armed expiry reloads the counter (looping) or stops the timer
 * with the counter back at its started value (not looping).
 */
#ifndef RELIFT_TICALC_CTIMER_H
#define RELIFT_TICALC_CTIMER_H

#include <stdbool.h>
#include <stdint.h>

/** @brief One timer. */
typedef struct ticalc_ctimer_unit {
    uint8_t select;
    uint8_t loop;
    uint8_t counter;
    uint8_t start;
    bool running;
    bool armed;
    bool expired;
    uint64_t acc;
} ticalc_ctimer_unit;

/** @brief The three timers and port 2D. */
typedef struct ticalc_ctimer {
    ticalc_ctimer_unit t[3];
    uint8_t control;
} ticalc_ctimer;

/** @brief Power on: all off. */
void ticalc_ctimer_init(ticalc_ctimer *c);
/** @brief Runs the timers over cpu T-states and crystal ticks; prescale is the port 2F divisor (1 at 6 MHz). */
void ticalc_ctimer_advance(ticalc_ctimer *c, uint64_t cpu, uint64_t crystal, uint32_t prescale);
/** @brief Reads port 30 to 38 or 2D. */
uint8_t ticalc_ctimer_read(const ticalc_ctimer *c, uint8_t port);
/** @brief Writes port 30 to 38 or 2D. */
void ticalc_ctimer_write(ticalc_ctimer *c, uint8_t port, uint8_t value);
/** @brief The expiry flags in port 04 bits 5-7. */
uint8_t ticalc_ctimer_flags(const ticalc_ctimer *c);
/** @brief Whether a timer holds the interrupt line (expired with loop control bit 1). */
bool ticalc_ctimer_line(const ticalc_ctimer *c);

#endif
