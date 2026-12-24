/**
 * @file riot.h
 * @brief The 6532 RIOT of the Atari 2600: 128 bytes of RAM, the interval
 * timer, port A (the joysticks, SWCHA and SWACNT) and port B (the console
 * switches, SWCHB and SWBCNT), and the PA7 edge detector.
 *
 * Time is in CPU cycles, counted from reset. The timer is clocked once per
 * cycle; an access at time t sees the chip after it has run cycles 0 to
 * t - 1. Writing TIM1T, TIM8T, TIM64T or T1024T loads the counter and
 * clears the timer flag; the counter steps once on the next cycle, then
 * once per interval. From 0 it wraps to 0xFF, sets the flag and then steps
 * every cycle until INTIM is read or a timer is written.
 *
 * Register addresses are bus address bits 0-4 of the I/O range
 * (0x280-0x29F): 0 SWCHA, 1 SWACNT, 2 SWCHB, 3 SWBCNT, 4 INTIM, 5 TIMINT,
 * writes 0x14-0x17 TIM1T to T1024T (bit 3 set enables the interrupt),
 * writes 0x04-0x07 the PA7 edge control.
 */
#ifndef RELIFT_A2600_RIOT_H
#define RELIFT_A2600_RIOT_H

#include <stdbool.h>
#include <stdint.h>

/** @brief I/O register offsets. */
enum a2600_riot_reg {
    A2600_SWCHA = 0x00, A2600_SWACNT = 0x01, A2600_SWCHB = 0x02, A2600_SWBCNT = 0x03,
    A2600_INTIM = 0x04, A2600_TIMINT = 0x05, A2600_TIM1T = 0x14, A2600_TIM8T = 0x15,
    A2600_TIM64T = 0x16, A2600_T1024T = 0x17
};

/** @brief Everything a save state holds. */
typedef struct a2600_riot_state {
    uint8_t ram[128];
    /** @brief CPU cycles run since reset. */
    uint64_t clock;
    uint8_t counter;
    uint16_t interval;
    uint16_t prescaler;
    bool timer_irq;
    bool timer_flag;
    bool just_wrapped;
    uint8_t pa, ddra, pb, ddrb;
    bool pa7_rising;
    bool pa7_irq;
    bool pa7_flag;
    bool pa7_level;
    /** @brief What the joysticks and the console switches drive, active low. */
    uint8_t pa_in, pb_in;
} a2600_riot_state;

/** @brief The device. */
typedef struct a2600_riot {
    a2600_riot_state s;
} a2600_riot;

/** @brief Power on: ports inputs, timer at 0xFF counting every 1024 cycles, inputs released. */
void a2600_riot_reset(a2600_riot *r);
/** @brief Runs the timer up to CPU cycle until. */
void a2600_riot_catch_up(a2600_riot *r, uint64_t until);
/** @brief Reads RAM byte addr (bits 0-6). */
uint8_t a2600_riot_read_ram(const a2600_riot *r, uint8_t addr);
/** @brief Writes RAM byte addr (bits 0-6). */
void a2600_riot_write_ram(a2600_riot *r, uint8_t addr, uint8_t data);
/** @brief Catches up to time, then reads I/O register addr (bits 0-4). */
uint8_t a2600_riot_read(a2600_riot *r, uint64_t time, uint8_t addr);
/** @brief Catches up to time, then writes I/O register addr (bits 0-4). */
void a2600_riot_write(a2600_riot *r, uint64_t time, uint8_t addr, uint8_t data);
/** @brief Catches up to time, then sets what the joysticks drive on port A. */
void a2600_riot_set_port_a(a2600_riot *r, uint64_t time, uint8_t in);
/** @brief Catches up to time, then sets what the console switches drive on port B. */
void a2600_riot_set_port_b(a2600_riot *r, uint64_t time, uint8_t in);
/** @brief The IRQ line (not wired on the 2600, kept for 6532 reuse): an enabled flag is set. */
bool a2600_riot_irq(const a2600_riot *r);

#endif
