/**
 * @file ay8910.h
 * @brief The General Instrument AY-3-8910, AY-3-8912 and AY-3-8913 and the
 * Yamaha YM2149 sound chips, guest-neutral, in catch-up timing. The tone,
 * noise, envelope and mixer core is emu2149 (MIT, runtime/third_party/emu2149)
 * run at the chip's own rate; this file adds the exact clock, the register
 * file the CPU sees (read masks, port directions, the two I/O ports as
 * callbacks), the BDIR/BC1 bus helper and the sample buffer.
 *
 * Time is nanoseconds since reset. The chip makes one sample per 8 chip
 * clocks. The clock is the rational num/den Hz (3579545/2 for a Z80 clock
 * halved, 1000000, 1773450, ...); sample k is complete at exactly
 * floor(k * 8e9 * den / num) ns. The chip keeps the integer part and the
 * remainder of that division and advances both by one sample period
 * (8e9 * den divided by num) per sample, so no rounding error ever
 * accumulates: after any number of samples the time is the exact floor. A
 * register access at time t first makes every sample completed at or before t,
 * so a write is heard only by samples completed after t.
 *
 * Each sample holds the three channel outputs (0 to 0xFF0: emu2149's volume
 * table shifted left by 4, the 16-step AY table or the 32-step YM2149 table)
 * and their sum, before any resampling. The caller drains the samples.
 *
 * Registers: R0-R5 tone periods, R6 noise period, R7 mixer and port
 * directions, R8-R10 volumes (bit 4 selects the envelope), R11-R12 envelope
 * period, R13 envelope shape, R14 and R15 the I/O ports A and B. Reads of
 * the AY return 0 for the bits the chip does not have (R1, R3, R5 and R13 four
 * bits; R6, R8, R9 and R10 five bits); the YM2149 reads back every bit it was
 * given (MAME's ay8910.cpp, BSD-3, records the AY masks as tested on hardware
 * and "no anomaly" for the YM2149).
 *
 * A port is an output when its R7 bit (6 for A, 7 for B) is set and then
 * reads back its latch; as an input it reads the read callback, or 0xFF when
 * there is none (open pins pull high). A port the variant does not have (port
 * B of the AY-3-8912, both of the AY-3-8913) has no pins: it takes writes into
 * its latch, reads like an input without callback, and reports nothing.
 *
 * The bus has BC2 tied high, as in every machine that drives it through a
 * PIA, PPI or I/O port: BDIR and BC1 high latch the register number from the
 * bus, BDIR alone writes the selected register from the bus, BC1 alone reads
 * it onto the bus, both low leave the chip inactive.
 */
#ifndef RELIFT_CHIPS_AY8910_H
#define RELIFT_CHIPS_AY8910_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "emu2149.h"

/** Chip clocks per sample. */
#define RL_AY_CLOCKS_PER_SAMPLE 8u
/** Samples the buffer holds before it drops the oldest. */
#define RL_AY_BUF 4096u

/** The chip model. */
typedef enum rl_ay_variant {
    /** AY-3-8910: 16-step volume, ports A and B. */
    RL_AY_AY3_8910 = 0,
    /** AY-3-8912: as the 8910 with port A only. */
    RL_AY_AY3_8912,
    /** AY-3-8913: as the 8910 with no port pins. */
    RL_AY_AY3_8913,
    /** Yamaha YM2149: 32-step volume and envelope, ports A and B, SEL pin. */
    RL_AY_YM2149,
} rl_ay_variant;

/** Chip parameters, fixed from init until the next init. */
typedef struct rl_ay_config {
    rl_ay_variant variant;
    /** Number of I/O ports with pins, 0 to 2: A first. */
    uint8_t ports;
    /** Chip clock in Hz is clock_num / clock_den. */
    uint32_t clock_num;
    /** 1 to 1000. */
    uint32_t clock_den;
} rl_ay_config;

/** One sample: each channel's output and their sum. */
typedef struct rl_ay_sample {
    uint16_t ch[3];
    uint16_t mix;
} rl_ay_sample;

/**
 * Everything a save state holds. It has no pointers and no padding that
 * matters: the guest may memcpy it.
 */
typedef struct rl_ay_state {
    PSG psg;
    rl_ay_config cfg;
    /** Registers as written, all 8 bits (the AY masks them on read). */
    uint8_t regs[16];
    /** The selected register, 0-15. */
    uint8_t reg;
    /** The pin levels last reported for ports A and B. */
    uint8_t pins[2];
    /** The YM2149 SEL pin: true halves the clock the core sees. */
    bool divided;
    /** Samples made since reset. */
    uint64_t samples;
    /** Time the next sample completes, ns. */
    uint64_t next_ns;
    /** (samples + 1) * period mod clock_num, the exact remainder. */
    uint64_t frac;
} rl_ay_state;

/**
 * Called for port A (0) or B (1) when its pins may have changed: after every
 * write to R14 or R15, and after a write to R7 that changes the level of a
 * port. pins is the level now: the latch of an output port, 0xFF of an input.
 */
typedef void (*rl_ay_write_fn)(void *user, uint64_t ns, unsigned port, uint8_t pins);
/** Reads the pins of an input port (0 or 1). */
typedef uint8_t (*rl_ay_read_fn)(void *user, unsigned port);

/** The device: state, port callbacks and the sample buffer. */
typedef struct rl_ay {
    rl_ay_state s;
    rl_ay_read_fn read_port;
    rl_ay_write_fn write_port;
    void *user;
    rl_ay_sample buf[RL_AY_BUF];
    size_t head;
    size_t count;
    /** Samples dropped from a full buffer since reset. */
    uint64_t dropped;
} rl_ay;

/** The port count the real part of that variant has. */
uint8_t rl_ay_default_ports(rl_ay_variant variant);
/**
 * Sets the parameters and callbacks (either callback may be NULL) and powers
 * on. Returns false, leaving the chip untouched, for a zero clock numerator,
 * a denominator outside 1 to 1000, more than 2 ports or an unknown variant.
 */
bool rl_ay_init(rl_ay *a, const rl_ay_config *cfg, rl_ay_read_fn read_port, rl_ay_write_fn write_port, void *user);
/** Power on: silent, time 0, empty buffer, all registers 0; parameters and callbacks are kept. */
void rl_ay_reset(rl_ay *a);
/** Replaces the callbacks (either may be NULL). */
void rl_ay_set_ports(rl_ay *a, rl_ay_read_fn read_port, rl_ay_write_fn write_port, void *user);
/** Makes every sample completed at or before ns. */
void rl_ay_catch_up(rl_ay *a, uint64_t ns);
/** Catches up to ns, then selects a register (the low 4 bits of value). */
void rl_ay_select(rl_ay *a, uint64_t ns, uint8_t value);
/** Catches up to ns, then writes the selected register. */
void rl_ay_write(rl_ay *a, uint64_t ns, uint8_t value);
/** Catches up to ns, then reads the selected register. */
uint8_t rl_ay_read(rl_ay *a, uint64_t ns);
/**
 * One bus cycle with BC2 high: catches up to ns, then acts by BDIR and BC1
 * (see the file comment). Returns what the chip drives onto the bus: the
 * register on a read, data_in otherwise (the chip leaves the bus alone).
 */
uint8_t rl_ay_bus(rl_ay *a, uint64_t ns, bool bdir, bool bc1, uint8_t data_in);
/** Catches up to ns, then sets the YM2149 SEL pin; ignored on the AY variants. */
void rl_ay_set_divider(rl_ay *a, uint64_t ns, bool divided);
/** The pins of port 0 (A) or 1 (B): its latch when an output, 0xFF when an input. */
uint8_t rl_ay_pins(const rl_ay *a, unsigned port);
/** The time the next sample completes, ns. */
uint64_t rl_ay_next_sample(const rl_ay *a);
/** The time sample k completes: floor(k * 8e9 * den / num) ns, by exact arithmetic. */
uint64_t rl_ay_sample_time(const rl_ay_config *cfg, uint64_t k);
/** Moves up to max samples, oldest first, out of the buffer; returns how many. */
size_t rl_ay_drain(rl_ay *a, rl_ay_sample *out, size_t max);
/** Copies the chip's state out (without the buffer and callbacks). */
void rl_ay_save(const rl_ay *a, rl_ay_state *out);
/** Loads a saved state and empties the buffer. */
void rl_ay_restore(rl_ay *a, const rl_ay_state *in);

#endif
