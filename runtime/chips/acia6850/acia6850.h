/**
 * @file acia6850.h
 * @brief Motorola MC6850 Asynchronous Communications Interface Adapter. A C
 * port of MAME's acia6850 (src/devices/machine/6850acia.cpp, smf,
 * BSD-3-Clause, see NOTICE): the same control register decoding (counter
 * divide 1/16/64 or master reset, word select, transmitter control), status
 * flags RDRF, TDRE, DCD, CTS, FE, OVRN, PE and IRQ, the same transmit and
 * receive state machines clocked by TxC (falling edge) and RxC (rising edge),
 * and the same interrupt rules. Nothing here belongs to one machine: the
 * Atari ST's keyboard and MIDI ports, the Sharp X1 and others wire it their
 * own way.
 *
 * Time is nanoseconds since machine reset, monotonic. Every register access
 * and pin change first runs the chip to that time. With a clock in Hz the
 * chip makes its own RxC and TxC from one baud clock (a rising edge half a
 * period after the clock is set, a falling edge a full period after, and so
 * on; the period is carried exactly in sub-nanosecond units); with clock 0
 * the machine drives rl_acia_rxc_w and rl_acia_txc_w itself. Output pins
 * (TxD, RTS, IRQ) are reported through callbacks at the time they change; a
 * callback must not call back into the chip. rl_acia_next_event bounds a run
 * of lifted code: no output pin or status bit changes before it unless the
 * machine acts, and it is UINT64_MAX when the chip is idle.
 *
 * The chip keeps MAME's behaviour where MAME has open items:
 *  - the first master reset leaves RTS high whatever CR5 and CR6 ask for
 *    (MAME does not know whether leaving reset ends "first");
 *  - writing the data register while the transmit buffer is full replaces
 *    it, and a write during master reset is ignored;
 *  - parity is computed when the character is received or sent, and only
 *    one stop bit is awaited on receive;
 *  - while break is selected the transmitter is not stopped;
 *  - the IRQ status bit and the IRQ line change together (MAME delays the
 *    line by a scheduler synchronisation; here both change at the time of
 *    the cause).
 */
#ifndef RELIFT_CHIPS_ACIA6850_H
#define RELIFT_CHIPS_ACIA6850_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RL_ACIA_SR_RDRF = 0x01,
    RL_ACIA_SR_TDRE = 0x02,
    RL_ACIA_SR_DCD = 0x04,
    RL_ACIA_SR_CTS = 0x08,
    RL_ACIA_SR_FE = 0x10,
    RL_ACIA_SR_OVRN = 0x20,
    RL_ACIA_SR_PE = 0x40,
    RL_ACIA_SR_IRQ = 0x80
};

typedef void (*rl_acia_line_fn)(void *user, uint64_t ns, bool level);
typedef void (*rl_acia_byte_fn)(void *user, uint64_t ns, uint8_t value);

/** Output hooks, every member optional. irq gets true while the IRQ output
 * is asserted (low on the chip); tx_byte gets each character at the moment
 * the transmitter takes it from the data register into its shift register,
 * when its start bit goes out. */
typedef struct {
    void *user;
    rl_acia_line_fn txd;
    rl_acia_line_fn rts;
    rl_acia_line_fn irq;
    rl_acia_byte_fn tx_byte;
} rl_acia_hooks;

/** A chip. Fields are private to acia6850.c. */
typedef struct rl_acia rl_acia;

/** Make a chip, in master reset, with its baud clock in Hz (the RxC and TxC
 * pins joined: 500 kHz for the ST's keyboard and MIDI ports) or 0 for clock
 * pins driven by the machine. NULL when out of memory or the clock is above
 * 100 MHz. */
rl_acia *rl_acia_new(uint32_t clock_hz);
void rl_acia_free(rl_acia *a);
/** Power-on reset: the first master reset again, TxD, RTS and IRQ idle. */
void rl_acia_reset(rl_acia *a, uint64_t ns);
void rl_acia_set_hooks(rl_acia *a, const rl_acia_hooks *hooks);
/** Change the baud clock while running (0: machine-driven). */
void rl_acia_set_clock(rl_acia *a, uint64_t ns, uint32_t clock_hz);

/** Control and status (reg 0) and data (reg 1) registers. */
void rl_acia_control_w(rl_acia *a, uint64_t ns, uint8_t value);
uint8_t rl_acia_status_r(rl_acia *a, uint64_t ns);
void rl_acia_data_w(rl_acia *a, uint64_t ns, uint8_t value);
uint8_t rl_acia_data_r(rl_acia *a, uint64_t ns);
/** Register by address bit 0 (RS). */
void rl_acia_write(rl_acia *a, uint64_t ns, unsigned reg, uint8_t value);
uint8_t rl_acia_read(rl_acia *a, uint64_t ns, unsigned reg);
/** Status and data without side effects, as of the last run. */
uint8_t rl_acia_peek_status(const rl_acia *a);
uint8_t rl_acia_peek_data(const rl_acia *a);

/** Input pins. DCD and CTS are active high as in MAME (true: the pin is
 * high, which the status register shows as DCD or CTS set). */
void rl_acia_cts_w(rl_acia *a, uint64_t ns, bool level);
void rl_acia_dcd_w(rl_acia *a, uint64_t ns, bool level);
void rl_acia_rxd_w(rl_acia *a, uint64_t ns, bool level);
void rl_acia_rxc_w(rl_acia *a, uint64_t ns, bool level);
void rl_acia_txc_w(rl_acia *a, uint64_t ns, bool level);
/** Queue a character to arrive on RxD framed as the control register says
 * (start bit, data bits least significant first, parity, one stop bit), one
 * bit per divide RxC rising edges. False when the queue (16 bytes) is
 * full. */
bool rl_acia_rx_byte(rl_acia *a, uint8_t value);

/** Run to ns. */
void rl_acia_run(rl_acia *a, uint64_t ns);
/** The earliest time after ns at which TxD, RTS, IRQ or a status bit can
 * change by itself, UINT64_MAX when idle. */
uint64_t rl_acia_next_event(rl_acia *a, uint64_t ns);
bool rl_acia_irq(const rl_acia *a);
bool rl_acia_txd(const rl_acia *a);
bool rl_acia_rts(const rl_acia *a);

/** Size of a saved state, and save and restore (hooks are not saved). */
size_t rl_acia_state_size(void);
void rl_acia_save(const rl_acia *a, uint8_t *out);
bool rl_acia_load(rl_acia *a, const uint8_t *in, size_t len);

#endif
