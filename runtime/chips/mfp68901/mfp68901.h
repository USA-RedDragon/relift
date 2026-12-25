/**
 * @file mfp68901.h
 * @brief Motorola MC68901 (Mostek MK68901) Multi-Function Peripheral: four
 * timers, eight GPIP lines with edge detection, sixteen prioritised
 * interrupt sources and a USART. A C port of MAME's mc68901
 * (src/devices/machine/mc68901.cpp, Curt Coder and AJR, BSD-3-Clause, see
 * NOTICE) with the same register semantics, interrupt priority, vectors,
 * timer behaviour and serial state machines. Nothing here belongs to one
 * machine: the Atari ST, the Sharp X68000 and others wire the pins their
 * own way.
 *
 * Time is nanoseconds since machine reset, monotonic. Every register access
 * and every pin change first runs the chip to that time; timer expiries are
 * kept as next-event times (the 2.4576 MHz clock of the ST needs fractions
 * of a nanosecond, which are carried exactly, never rounded per period).
 * Output pins and the IRQ line are reported through callbacks at the time
 * they change; a callback must not call back into the chip.
 * rl_mfp_next_event bounds a run of lifted code: no output pin, IRQ or
 * interrupt-pending bit changes before it unless the machine acts.
 *
 * Registers 0..23 in chip order: GPIP, AER, DDR, IERA, IERB, IPRA, IPRB,
 * ISRA, ISRB, IMRA, IMRB, VR, TACR, TBCR, TCDCR, TADR, TBDR, TCDR, TDDR,
 * SCR, UCR, RSR, TSR, UDR. The machine decides how its bus maps onto them
 * (the ST has them on odd byte addresses).
 *
 * The chip keeps MAME's behaviour where MAME has open items:
 *  - daisy chaining is only the iack_chain hook (default vector 0x18,
 *    spurious interrupt); the spurious interrupt race of the real chip is
 *    not modelled;
 *  - the GPIP3 and GPIP4 interrupts are not disabled while timer A or B is
 *    in pulse width mode (they are raised on the edge leaving the active
 *    level);
 *  - an interrupt is only taken while its IER bit is set, and the IRQ line
 *    follows IPR & IMR; ISR bits are set in software end-of-interrupt mode
 *    (VR bit 3) but do not hold off lower priority sources;
 *  - reading a timer data register returns the main counter, which only
 *    changes when a prescaled period elapses;
 *  - the RR and TR outputs are absent;
 *  - the USART is clocked through TC and RC edges (falling edge transmits,
 *    rising edge receives), so serial timing comes from whatever drives
 *    those pins; rl_mfp_set_tdo_usart_clock wires timer D's output to both
 *    as the ST does.
 */
#ifndef RELIFT_CHIPS_MFP68901_H
#define RELIFT_CHIPS_MFP68901_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RL_MFP_GPIP = 0,
    RL_MFP_AER,
    RL_MFP_DDR,
    RL_MFP_IERA,
    RL_MFP_IERB,
    RL_MFP_IPRA,
    RL_MFP_IPRB,
    RL_MFP_ISRA,
    RL_MFP_ISRB,
    RL_MFP_IMRA,
    RL_MFP_IMRB,
    RL_MFP_VR,
    RL_MFP_TACR,
    RL_MFP_TBCR,
    RL_MFP_TCDCR,
    RL_MFP_TADR,
    RL_MFP_TBDR,
    RL_MFP_TCDR,
    RL_MFP_TDDR,
    RL_MFP_SCR,
    RL_MFP_UCR,
    RL_MFP_RSR,
    RL_MFP_TSR,
    RL_MFP_UDR,
    RL_MFP_REGS
};

/** Interrupt sources, the bit numbers of IPR, ISR, IMR and IER (a higher
 * bit has priority) and the low four bits of the vector. */
enum {
    RL_MFP_INT_GPI0 = 0,
    RL_MFP_INT_GPI1,
    RL_MFP_INT_GPI2,
    RL_MFP_INT_GPI3,
    RL_MFP_INT_TIMER_D,
    RL_MFP_INT_TIMER_C,
    RL_MFP_INT_GPI4,
    RL_MFP_INT_GPI5,
    RL_MFP_INT_TIMER_B,
    RL_MFP_INT_XMIT_ERROR,
    RL_MFP_INT_XMIT_BUFFER_EMPTY,
    RL_MFP_INT_RCV_ERROR,
    RL_MFP_INT_RCV_BUFFER_FULL,
    RL_MFP_INT_TIMER_A,
    RL_MFP_INT_GPI6,
    RL_MFP_INT_GPI7
};

enum {
    RL_MFP_VR_S = 0x08,
    RL_MFP_UCR_PARITY_ENABLED = 0x04,
    RL_MFP_UCR_PARITY_EVEN = 0x02,
    RL_MFP_UCR_WORD_MASK = 0x60,
    RL_MFP_UCR_FORMAT_MASK = 0x18,
    RL_MFP_UCR_DIVIDE_16 = 0x80,
    RL_MFP_RSR_ENABLE = 0x01,
    RL_MFP_RSR_BUFFER_FULL = 0x80,
    RL_MFP_RSR_OVERRUN = 0x40,
    RL_MFP_RSR_PARITY_ERROR = 0x20,
    RL_MFP_RSR_FRAME_ERROR = 0x10,
    RL_MFP_RSR_BREAK = 0x08,
    RL_MFP_TSR_ENABLE = 0x01,
    RL_MFP_TSR_BREAK = 0x08,
    RL_MFP_TSR_END_OF_XMIT = 0x10,
    RL_MFP_TSR_UNDERRUN = 0x40,
    RL_MFP_TSR_BUFFER_EMPTY = 0x80
};

typedef void (*rl_mfp_line_fn)(void *user, uint64_t ns, bool level);
typedef void (*rl_mfp_gpio_fn)(void *user, uint64_t ns, uint8_t value);
typedef void (*rl_mfp_byte_fn)(void *user, uint64_t ns, uint8_t value);
typedef uint8_t (*rl_mfp_iack_fn)(void *user, uint64_t ns);

/** Output pins and hooks, every member optional. gpio gets GPIP & DDR
 * whenever it changes; tx_byte gets each character at the moment the
 * transmitter loads it into its shift register (the UDR byte, before its
 * bits go out on SO); iack_chain supplies the vector when no source is
 * pending (default 0x18). */
typedef struct {
    void *user;
    rl_mfp_line_fn irq;
    rl_mfp_line_fn tao;
    rl_mfp_line_fn tbo;
    rl_mfp_line_fn tco;
    rl_mfp_line_fn tdo;
    rl_mfp_line_fn so;
    rl_mfp_gpio_fn gpio;
    rl_mfp_byte_fn tx_byte;
    rl_mfp_iack_fn iack_chain;
} rl_mfp_hooks;

/** A chip. Fields are private to mfp68901.c. */
typedef struct rl_mfp rl_mfp;

/** Make a chip with its timer clock in Hz (the XTAL on XTAL1/XTAL2, 2.4576
 * MHz on the ST) and reset it at time 0. NULL when out of memory or the
 * clock is 0 or above 100 MHz. */
rl_mfp *rl_mfp_new(uint32_t timer_clock_hz);
void rl_mfp_free(rl_mfp *m);
/** Reset line. Registers, timers and the USART reset; pin levels and timer
 * data registers keep their values, as in MAME. */
void rl_mfp_reset(rl_mfp *m, uint64_t ns);
void rl_mfp_set_hooks(rl_mfp *m, const rl_mfp_hooks *hooks);
/** Drive RC and TC from timer D's output (each toggle is an edge). */
void rl_mfp_set_tdo_usart_clock(rl_mfp *m, bool on);

/** Register read and write, reg 0..23. */
uint8_t rl_mfp_read(rl_mfp *m, uint64_t ns, unsigned reg);
void rl_mfp_write(rl_mfp *m, uint64_t ns, unsigned reg, uint8_t value);
/** A register without side effects (debugger), as of the last run. */
uint8_t rl_mfp_peek(const rl_mfp *m, unsigned reg);

/** Run to ns. */
void rl_mfp_run(rl_mfp *m, uint64_t ns);
/** The earliest time after ns at which an output pin, the IRQ line or an
 * interrupt-pending bit can change by itself, UINT64_MAX when idle. */
uint64_t rl_mfp_next_event(rl_mfp *m, uint64_t ns);
/** The IRQ output (active: true). */
bool rl_mfp_irq(const rl_mfp *m);
/** The SO output. */
bool rl_mfp_so(const rl_mfp *m);
/** Interrupt acknowledge: the vector (VR upper bits | source) of the
 * highest-priority pending, unmasked source, which is cleared in IPR and,
 * in software end-of-interrupt mode, set in ISR. With none pending the
 * iack_chain hook answers. */
uint8_t rl_mfp_iack(rl_mfp *m, uint64_t ns);

/** GPIP input pin 0..7: an edge matching AER raises that pin's interrupt
 * when enabled in IER. */
void rl_mfp_gpio_w(rl_mfp *m, uint64_t ns, unsigned pin, bool level);
/** Timer A and B inputs: event count and pulse width modes. */
void rl_mfp_tai_w(rl_mfp *m, uint64_t ns, bool level);
void rl_mfp_tbi_w(rl_mfp *m, uint64_t ns, bool level);

/** USART pins: serial in, receiver clock (rising edge samples), transmitter
 * clock (falling edge shifts). */
void rl_mfp_si_w(rl_mfp *m, uint64_t ns, bool level);
void rl_mfp_rc_w(rl_mfp *m, uint64_t ns, bool level);
void rl_mfp_tc_w(rl_mfp *m, uint64_t ns, bool level);
/** Queue a character to arrive on SI framed as UCR says (start, data, parity,
 * stop bits; raw data bits in synchronous mode), one bit per RC edge or per
 * sixteen with the divide-by-16 clock. False when the queue (16 bytes) is
 * full. */
bool rl_mfp_si_byte(rl_mfp *m, uint8_t value);

/** Size of a saved state, and save and restore (hooks are not saved). */
size_t rl_mfp_state_size(void);
void rl_mfp_save(const rl_mfp *m, uint8_t *out);
bool rl_mfp_load(rl_mfp *m, const uint8_t *in, size_t len);

#endif
