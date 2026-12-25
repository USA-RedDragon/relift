/**
 * @file i8255.h
 * @brief The Intel 8255 programmable peripheral interface, guest-neutral
 * (mode 0 ported from neetan's i8255 system PPI, BSD-3-Clause; modes 1 and 2
 * ported from MAME's i8255, BSD-3-Clause; see NOTICE). Three 8-bit ports;
 * port C is two nibbles. In mode 0 each port or nibble is an input (read
 * through the bus input callback) or an output (a latch the machine's output
 * callback sees changes of).
 *
 * Mode 1 (strobed, groups A and B) and mode 2 (bidirectional port A) give
 * port C the handshake roles of the data sheet. The handshake input pins are
 * driven with rl_i8255_set_pin or its stb/ack wrappers (active low: the chip
 * acts while the pin is low; the input latch is transparent while STB is low); the status pins (OBF,
 * IBF, INTR and the handshake outputs) and the free port C bits reach the
 * machine through the out callback as port RL_I8255_C with the composite
 * level the pins drive, each time the pins are driven (any handshake event or
 * write), changed or not, as MAME's output_pc does. INTR is high while INTE, the buffer flag and the idle (high) level of
 * the strobe or acknowledge pin all hold, as in the data sheet. CPU
 * reads of port A or B in a handshake mode have side effects (IBF and INTR
 * clear): use rl_i8255_fetch; rl_i8255_read never changes state.
 */
#ifndef RELIFT_I8255_H
#define RELIFT_I8255_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Port indexes. */
enum { RL_I8255_A = 0, RL_I8255_B = 1, RL_I8255_C = 2 };

/** @brief What the chip is wired to; any callback may be NULL (inputs then read 0). */
typedef struct rl_i8255_bus {
    void *user;
    /** @brief The level the outside drives on the input pins of port (the input bits of port C). */
    uint8_t (*in)(void *user, unsigned port);
    /** @brief The latch of port changed from old to value at ns (outputs only, mode-set clears included). */
    void (*out)(void *user, unsigned port, uint8_t value, uint8_t old, uint64_t ns);
} rl_i8255_bus;

/** @brief The chip; everything a save state holds except the bus. */
typedef struct rl_i8255 {
    uint8_t control;
    uint8_t latch[3];
    rl_i8255_bus bus;
    /** @brief Input latch per group (modes 1 and 2); group A is port A, group B is port B. */
    uint8_t input[2];
    /** @brief Input buffer full per group (active high). */
    uint8_t ibf[2];
    /** @brief The OBF pin level per group: low while the output buffer is full. */
    uint8_t obf[2];
    /** @brief Interrupt enable per group; in mode 2 inte1 enables the output and inte2 the input interrupt. */
    uint8_t inte[2];
    uint8_t inte1, inte2;
    /** @brief The INTR pin level per group. */
    uint8_t intr[2];
    /** @brief The level of the strobe input (STB_A, STB_B) and acknowledge input (ACK_A, ACK_B) pins per group: 1 is idle. */
    uint8_t stb[2], ack[2];
    /** @brief The last time seen, reported with changes caused by reads. */
    uint64_t now;
} rl_i8255;

/** @brief Handshake input pins of port C (the pin numbers of port C). */
enum { RL_I8255_PIN_PC2 = 2, RL_I8255_PIN_PC4 = 4, RL_I8255_PIN_PC6 = 6 };

/** @brief Power on with a control word (80h all outputs, 9Bh all inputs) and port latches; no output callbacks. */
void rl_i8255_reset(rl_i8255 *c, uint8_t control, uint8_t a, uint8_t b, uint8_t cc, const rl_i8255_bus *bus);
/** @brief Reads port (A, B or C) without side effects: inputs from the bus (input latches in modes 1 and 2), outputs from the latch, port C status as the pins drive it. */
uint8_t rl_i8255_read(const rl_i8255 *c, unsigned port);
/** @brief The CPU's read of port at ns: rl_i8255_read, then in modes 1 and 2 reading port A or B clears the input latch, IBF and INTR. */
uint8_t rl_i8255_fetch(rl_i8255 *c, unsigned port, uint64_t ns);
/**
 * @brief Drives a handshake input pin (RL_I8255_PIN_PC2, PC4 or PC6) at ns.
 * PC4 low is STB_A (mode 1 input, mode 2): the input is latched through the
 * bus callback and IBF_A sets. PC2 low is STB_B (group B mode 1, port B
 * input) or ACK_B (port B output). PC6 low is ACK_A (mode 1 output, mode 2):
 * a full output buffer is released. Other pins and other modes are ignored.
 */
void rl_i8255_set_pin(rl_i8255 *c, unsigned pin, bool level, uint64_t ns);
void rl_i8255_stb_a(rl_i8255 *c, bool level, uint64_t ns);
void rl_i8255_ack_a(rl_i8255 *c, bool level, uint64_t ns);
/** @brief PC2 as STB_B (port B input) or ACK_B (port B output), by the direction of port B. */
void rl_i8255_strobe_b(rl_i8255 *c, bool level, uint64_t ns);
/** @brief The mode of group A (0, 1 or 2) and of group B (0 or 1). */
unsigned rl_i8255_mode_a(const rl_i8255 *c);
unsigned rl_i8255_mode_b(const rl_i8255 *c);
/** @brief The level the port C pins drive now (status, latch bits of outputs; inputs read 0). */
uint8_t rl_i8255_pins_c(const rl_i8255 *c);
/** @brief Writes the latch of port (stored even while an input, as on the chip). */
void rl_i8255_write(rl_i8255 *c, unsigned port, uint8_t v, uint64_t ns);
/**
 * @brief The control port: bit 7 set is a mode set (all latches clear,
 * changes reported), bit 7 clear sets or resets one port C bit (bits 3-1
 * select it, bit 0 the value).
 */
void rl_i8255_write_control(rl_i8255 *c, uint8_t v, uint64_t ns);
/** @brief Whether port (A, B) or the nibble of C (upper = 3, lower = 4) is an input. */
bool rl_i8255_is_input(const rl_i8255 *c, unsigned port);

/** @brief Size of a saved state, and save and restore. */
size_t rl_i8255_state_size(void);
void rl_i8255_save(const rl_i8255 *c, uint8_t *out);
bool rl_i8255_load(rl_i8255 *c, const uint8_t *in, size_t len);

#endif
