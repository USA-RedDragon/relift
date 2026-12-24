/**
 * @file ay8910.h
 * @brief The General Instrument AY-3-8910 sound chip of the MSX in catch-up
 * timing. The tone, noise, envelope and mixer core is emu2149 (MIT,
 * runtime/third_party/emu2149) run at the chip's own rate; this file adds the
 * clock, the register file the MSX sees, the two I/O ports as callbacks and
 * the sample buffer.
 *
 * Time is in CPU clocks (the Z80's T-states, 3.579545 MHz on an MSX1, which
 * feeds the chip half of that), counted from reset. The chip makes one sample
 * every 16 CPU clocks (8 chip clocks); sample k is complete at clock 16k. A
 * register access at clock t first catches the chip up, so a write is heard by
 * the samples completed after t, and by those only.
 *
 * Each sample holds the three channel outputs (0 to 0xFF0, the AY-3-8910
 * 16-step table of emu2149 shifted left by 4) and their sum, before any
 * resampling. The caller drains the samples.
 *
 * The MSX wires the chip to ports 0xA0 (register select), 0xA1 (write) and
 * 0xA2 (read): sms_ay_write_addr, sms_ay_write_data and sms_ay_read.
 */
#ifndef RELIFT_SMS_AY8910_H
#define RELIFT_SMS_AY8910_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "emu2149.h"

/** @brief CPU clocks per sample. */
#define SMS_AY_DIV 16u
/** @brief Samples the buffer holds before it drops the oldest. */
#define SMS_AY_BUF 4096u

/** @brief One sample: each channel's output and their sum. */
typedef struct sms_ay_sample {
    uint16_t ch[3];
    uint16_t mix;
} sms_ay_sample;

/** @brief Everything a save state holds: the emu2149 core, the registers it masks away and the clock. */
typedef struct sms_ay_state {
    PSG psg;
    /** @brief Register 7 as written: the port directions (bits 6, 7) emu2149 drops. */
    uint8_t mixer;
    /** @brief The last values written to ports A and B (registers 14 and 15). */
    uint8_t port[2];
    /** @brief The selected register, 0-15. */
    uint8_t reg;
    /** @brief Samples made since reset. */
    uint64_t samples;
} sms_ay_state;

/** @brief The device: state, port callbacks and the sample buffer. */
typedef struct sms_ay {
    sms_ay_state s;
    /** @brief Reads port 0 (register 14); NULL reads 0xFF. */
    uint8_t (*read_port)(void *user, unsigned port);
    /** @brief Called with the value written to register 14 or 15 (port 0 or 1). */
    void (*write_port)(void *user, unsigned port, uint8_t data);
    void *user;
    sms_ay_sample buf[SMS_AY_BUF];
    size_t head;
    size_t count;
    /** @brief Samples dropped from a full buffer since reset. */
    uint64_t dropped;
} sms_ay;

/** @brief Power on: silent, clock 0, empty buffer; the port callbacks are kept. */
void sms_ay_reset(sms_ay *a);
/** @brief Sets the port callbacks (either may be NULL). */
void sms_ay_set_ports(sms_ay *a, uint8_t (*read_port)(void *, unsigned), void (*write_port)(void *, unsigned, uint8_t), void *user);
/** @brief Makes every sample completed by clock until. */
void sms_ay_catch_up(sms_ay *a, uint64_t until);
/** @brief Catches up to clock time, then selects a register (the low 4 bits of data). */
void sms_ay_write_addr(sms_ay *a, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then writes the selected register. */
void sms_ay_write_data(sms_ay *a, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then reads the selected register. */
uint8_t sms_ay_read(sms_ay *a, uint64_t time);
/** @brief The clock at which the next sample completes. */
uint64_t sms_ay_next(const sms_ay *a);
/** @brief Moves up to max samples, oldest first, out of the buffer; returns how many. */
size_t sms_ay_drain(sms_ay *a, sms_ay_sample *out, size_t max);
/** @brief Copies the registers and the clock out. */
void sms_ay_save(const sms_ay *a, sms_ay_state *out);
/** @brief Loads a saved state and empties the buffer. */
void sms_ay_restore(sms_ay *a, const sms_ay_state *in);

#endif
