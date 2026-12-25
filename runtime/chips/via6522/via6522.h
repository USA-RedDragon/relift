/**
 * @file via6522.h
 * @brief The 6522 VIA, guest-neutral: ports A and B with their direction
 * registers and input latches, the handshake lines CA1, CA2, CB1 and CB2 in
 * every PCR mode, timer 1 (one-shot and free-run with the PB7 output), timer
 * 2 (one-shot and PB6 pulse counting), the shift register in all eight modes,
 * IFR, IER and the IRQ output.
 *
 * Time is in the chip's own clock cycles (its phi2), counted from reset. A
 * system whose bus runs the chip at a divided clock converts its time before
 * each call. Every call catches the chip up to the given time first, then
 * acts. Pins go out through the optional hooks (each gets the time) and come
 * in through the set functions or the optional read_a and read_b hooks. State
 * is the plain rl_via6522_state, copied by save and restore.
 *
 * Ported from MAME src/devices/machine/6522via.cpp (BSD-3-Clause, see the
 * NOTICE of this directory): the timers become expiry times in a small event
 * queue run in order by the catch-up loop.
 */
#ifndef RELIFT_CHIPS_VIA6522_H
#define RELIFT_CHIPS_VIA6522_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Register offsets. */
enum rl_via6522_reg {
    RL_VIA6522_IRB = 0x0, RL_VIA6522_IRA = 0x1, RL_VIA6522_DDRB = 0x2, RL_VIA6522_DDRA = 0x3,
    RL_VIA6522_T1CL = 0x4, RL_VIA6522_T1CH = 0x5, RL_VIA6522_T1LL = 0x6, RL_VIA6522_T1LH = 0x7,
    RL_VIA6522_T2CL = 0x8, RL_VIA6522_T2CH = 0x9, RL_VIA6522_SR = 0xA, RL_VIA6522_ACR = 0xB,
    RL_VIA6522_PCR = 0xC, RL_VIA6522_IFR = 0xD, RL_VIA6522_IER = 0xE, RL_VIA6522_IRA_NH = 0xF
};

/** @brief Interrupt flag bits. */
enum rl_via6522_int {
    RL_VIA6522_INT_CA2 = 0x01, RL_VIA6522_INT_CA1 = 0x02, RL_VIA6522_INT_SR = 0x04,
    RL_VIA6522_INT_CB2 = 0x08, RL_VIA6522_INT_CB1 = 0x10, RL_VIA6522_INT_T2 = 0x20,
    RL_VIA6522_INT_T1 = 0x40, RL_VIA6522_INT_ANY = 0x80
};

/** @brief Why an output hook fired. */
typedef enum rl_via6522_cause {
    /** @brief A write to a port or a data direction register. */
    RL_VIA6522_CAUSE_WRITE = 0,
    /** @brief Timer 1 timed out and toggled or restored PB7. */
    RL_VIA6522_CAUSE_TIMER = 1,
    /** @brief A write to ACR or T1C-H changed what PB7 shows. */
    RL_VIA6522_CAUSE_CONTROL = 2
} rl_via6522_cause;

/** @brief The time of an event that is not scheduled. */
#define RL_VIA6522_NEVER UINT64_MAX

/** @brief Everything a save state holds. All times are chip clocks. */
typedef struct rl_via6522_state {
    uint64_t now;
    uint8_t in_a, in_b;
    bool in_ca1, in_ca2, in_cb1, in_cb2;
    uint8_t out_a, ddr_a, latch_a;
    uint8_t out_b, ddr_b, latch_b;
    bool out_ca2, out_cb1, out_cb2;
    uint8_t t1cl, t1ch, t1ll, t1lh;
    uint8_t t2cl, t2ch, t2ll, t2lh;
    uint8_t sr, pcr, acr, ier, ifr;
    uint64_t time1, time2, t2_load;
    uint16_t t1_value, t2_start;
    bool t1_active, t1_pb7, t2_active;
    bool shift_done;
    uint8_t shift_counter;
    uint64_t t1_expire, t2_expire, ca2_expire, cb2_expire, shift_expire, shift_irq_expire;
    bool irq;
} rl_via6522_state;

/** @brief The device and its output hooks. Every hook is optional. */
typedef struct rl_via6522 {
    rl_via6522_state s;
    void *ctx;
    /** @brief Port A pins changed: the value the chip drives (inputs read high). */
    void (*out_a)(void *ctx, uint64_t time, uint8_t value, rl_via6522_cause cause);
    /** @brief Port B pins changed (PB7 carries timer 1 when ACR bit 7 is set). */
    void (*out_b)(void *ctx, uint64_t time, uint8_t value, rl_via6522_cause cause);
    void (*out_ca2)(void *ctx, uint64_t time, bool level);
    void (*out_cb1)(void *ctx, uint64_t time, bool level);
    void (*out_cb2)(void *ctx, uint64_t time, bool level);
    /** @brief The IRQ output changed (true is asserted). */
    void (*out_irq)(void *ctx, uint64_t time, bool level);
    /** @brief When set, port A's input pins are read from here instead of in_a. */
    uint8_t (*read_a)(void *ctx, uint64_t time);
    /** @brief When set, port B's input pins are read from here instead of in_b. */
    uint8_t (*read_b)(void *ctx, uint64_t time);
} rl_via6522;

/** @brief Power on: ports inputs, IER and IFR clear, timers stopped, lines high. */
void rl_via6522_reset(rl_via6522 *v);
/** @brief Runs every timer event up to cycle until. */
void rl_via6522_catch_up(rl_via6522 *v, uint64_t until);
/** @brief The phi2 time of the next scheduled event, or RL_VIA6522_NEVER. */
uint64_t rl_via6522_next_event(const rl_via6522 *v);
/** @brief Catches up to time, then reads register reg (bits 0-3) with its side effects. */
uint8_t rl_via6522_read(rl_via6522 *v, uint64_t time, uint8_t reg);
/** @brief Catches up to time, then reads register reg without side effects. */
uint8_t rl_via6522_peek(rl_via6522 *v, uint64_t time, uint8_t reg);
/** @brief Catches up to time, then writes register reg (bits 0-3). */
void rl_via6522_write(rl_via6522 *v, uint64_t time, uint8_t reg, uint8_t data);
/** @brief Catches up to time, then sets the port A input pins. */
void rl_via6522_set_a(rl_via6522 *v, uint64_t time, uint8_t data);
/** @brief Catches up to time, then sets one port A input pin. */
void rl_via6522_set_a_line(rl_via6522 *v, uint64_t time, int line, bool level);
/** @brief Catches up to time, then sets the port B input pins (a PB6 falling edge counts timer 2 in pulse mode). */
void rl_via6522_set_b(rl_via6522 *v, uint64_t time, uint8_t data);
/** @brief Catches up to time, then sets one port B input pin. */
void rl_via6522_set_b_line(rl_via6522 *v, uint64_t time, int line, bool level);
void rl_via6522_set_ca1(rl_via6522 *v, uint64_t time, bool level);
void rl_via6522_set_ca2(rl_via6522 *v, uint64_t time, bool level);
void rl_via6522_set_cb1(rl_via6522 *v, uint64_t time, bool level);
void rl_via6522_set_cb2(rl_via6522 *v, uint64_t time, bool level);
/** @brief The IRQ output: an enabled flag is set. */
bool rl_via6522_irq(const rl_via6522 *v);
/** @brief What the port A pins show now: outputs where DDRA is set, the input pins elsewhere. */
uint8_t rl_via6522_pins_a(const rl_via6522 *v);
/** @brief The value the chip drives on port B's pins (inputs read high, PB7 from timer 1 when enabled). */
uint8_t rl_via6522_drive_b(const rl_via6522 *v);
/** @brief Timer 1's counter as the CPU would read T1C at phi2 cycle time. */
uint16_t rl_via6522_t1_value(rl_via6522 *v, uint64_t time);
/** @brief Timer 2's counter as the CPU would read T2C at phi2 cycle time. */
uint16_t rl_via6522_t2_value(rl_via6522 *v, uint64_t time);

/** @brief Copies the state out. */
void rl_via6522_save(const rl_via6522 *v, rl_via6522_state *out);
/** @brief Loads a saved state (hooks are kept). */
void rl_via6522_restore(rl_via6522 *v, const rl_via6522_state *in);

#endif
