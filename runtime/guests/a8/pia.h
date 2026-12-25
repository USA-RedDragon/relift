/**
 * @file pia.h
 * @brief The 6520 PIA of the Atari 400/800, XL, XE and XEGS computers
 * (Altirra Hardware Reference Manual, section 2.5; facts only).
 *
 * Four registers at $D300-$D303, repeated through $D3FF: PORTA, PORTB,
 * PACTL, PBCTL. Bit 2 of a control register picks the data direction
 * register (0) or the I/O register (1) at the port's address. Port A
 * output bits read back as the AND of the output and the external line;
 * port B output bits read back the output alone. CA2 is the SIO motor line,
 * CB2 the SIO command line (both active low); CA1 is the SIO proceed line
 * and CB1 the SIO interrupt line. Bits 7 and 6 of a control register are
 * the CA1/CB1 and CA2/CB2 interrupt flags; a read of the I/O register
 * clears both, and switching CA2/CB2 to output clears bit 6. The IRQ
 * output is low while a flag is set and its enable bit is on.
 *
 * Time is the machine cycle of antic.h; the PIA itself has no clock, so the
 * cycle only stamps the callbacks.
 */
#ifndef RELIFT_A8_PIA_H
#define RELIFT_A8_PIA_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Register offsets (address bits 0-1). */
enum rl_a8_pia_reg { RL_A8_PORTA = 0, RL_A8_PORTB = 1, RL_A8_PACTL = 2, RL_A8_PBCTL = 3 };

/** @brief What the PIA drives; any callback may be NULL. */
typedef struct rl_a8_pia_bus {
    void *user;
    /** @brief The IRQ output changes at cycle (asserted = pulled low). */
    void (*irq)(void *user, bool asserted, uint64_t cycle);
    /** @brief CA2 (SIO motor, low = on) changes level at cycle. */
    void (*ca2)(void *user, bool level, uint64_t cycle);
    /** @brief CB2 (SIO command, low = command frame) changes level at cycle. */
    void (*cb2)(void *user, bool level, uint64_t cycle);
    /** @brief The port B lines the PIA drives changed (outputs, and 1 for every input bit). */
    void (*portb)(void *user, uint8_t lines, uint64_t cycle);
} rl_a8_pia_bus;

/** @brief Everything a save state holds. */
typedef struct rl_a8_pia_state {
    uint8_t ora, ddra, cra;
    uint8_t orb, ddrb, crb;
    /** @brief What the outside drives on the port pins (1 = high or released). */
    uint8_t in_a, in_b;
    bool ca1, cb1;
    /** @brief The CA2 and CB2 output levels. */
    bool ca2, cb2;
    /** @brief CB2 went from low to high as an output since it was last an input. */
    bool cb2_rose;
    /** @brief CA2 was last driven low as an output. */
    bool ca2_was_low;
    bool irq;
} rl_a8_pia_state;

/** @brief The device. */
typedef struct rl_a8_pia {
    rl_a8_pia_state s;
    rl_a8_pia_bus bus;
} rl_a8_pia;

/**
 * @brief Every register 0, every port bit an input. Power on passes the
 * bus (the inputs start released); the XL/XE reset line passes NULL, which
 * keeps the bus and what the outside drives.
 */
void rl_a8_pia_reset(rl_a8_pia *p, const rl_a8_pia_bus *bus, uint64_t cycle);
/** @brief Reads register addr (bits 0-1); a read of PORTA or PORTB in I/O mode clears that port's flags. */
uint8_t rl_a8_pia_read(rl_a8_pia *p, uint8_t addr, uint64_t cycle);
/** @brief The value a read of addr returns, with no side effect. */
uint8_t rl_a8_pia_peek(const rl_a8_pia *p, uint8_t addr);
/** @brief Writes register addr (bits 0-1). */
void rl_a8_pia_write(rl_a8_pia *p, uint8_t addr, uint8_t data, uint64_t cycle);
/** @brief Sets what the outside drives on port A or B (port 0 or 1). */
void rl_a8_pia_set_input(rl_a8_pia *p, unsigned port, uint8_t lines, uint64_t cycle);
/** @brief Sets the CA1 (port 0) or CB1 (port 1) input; the selected edge sets bit 7 of the control register. */
void rl_a8_pia_set_c1(rl_a8_pia *p, unsigned port, bool level, uint64_t cycle);
/** @brief The port B lines as the memory controller sees them: outputs, and 1 (pull-up) for inputs. */
uint8_t rl_a8_pia_portb_lines(const rl_a8_pia *p);
/** @brief The port A lines: outputs, and 1 for inputs, ANDed with the outside. */
uint8_t rl_a8_pia_porta_lines(const rl_a8_pia *p);

#endif
