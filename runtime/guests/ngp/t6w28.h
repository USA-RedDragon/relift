/**
 * @file t6w28.h
 * @brief The Neo Geo Pocket sound: the T6W28 (an SN76489 with separate left
 * and right write ports, three tone channels and one noise channel, each with
 * its own left and right attenuation) and the two 8-bit DACs.
 *
 * Time is in system clocks (6.144 MHz, the TLCS-900H's clock), counted from
 * reset. The chip makes one sample every 32 clocks; sample k is complete at
 * clock 32k. A write at clock t first catches the chip up, so it is heard by
 * the samples completed after t, and by those only.
 *
 * The console plays either the PSG or the DACs. In PSG mode each sample is
 * the average of the four channels' levels per side; in DAC mode the chip is
 * not clocked and the sample is the DAC values over 255. Power on is DAC mode.
 * The caller drains the samples; relift's audio layer resamples them later.
 */
#ifndef RELIFT_NGP_T6W28_H
#define RELIFT_NGP_T6W28_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief System clocks per sample. */
#define NGP_T6W28_DIV 32u
/** @brief Samples the buffer holds before it drops the oldest. */
#define NGP_T6W28_BUF 4096u

/** @brief One sample: the attenuations as the chip outputs them and the mix. */
typedef struct ngp_t6w28_sample {
    /** @brief Channels 0-2 are the tones, 3 the noise, 4-7 the same on the right; 15 is silent. */
    uint8_t att[8];
    /** @brief The left output, 0.0 to 1.0. */
    double left;
    /** @brief The right output, 0.0 to 1.0. */
    double right;
} ngp_t6w28_sample;

/** @brief A tone channel. */
typedef struct ngp_t6w28_tone {
    uint16_t counter;
    uint16_t pitch;
    uint8_t output;
    uint8_t volume_left;
    uint8_t volume_right;
} ngp_t6w28_tone;

/** @brief The noise channel. */
typedef struct ngp_t6w28_noise {
    uint16_t counter;
    uint16_t pitch;
    uint8_t enable;
    uint8_t rate;
    uint16_t lfsr;
    uint8_t flip;
    uint8_t output;
    uint8_t volume_left;
    uint8_t volume_right;
} ngp_t6w28_noise;

/** @brief Everything a save state holds: all registers and the clock. */
typedef struct ngp_t6w28_state {
    ngp_t6w28_tone tone[3];
    ngp_t6w28_noise noise;
    uint8_t latch_type;
    uint8_t latch_channel;
    /** @brief True when the PSG is the output, false when the DACs are. */
    bool psg;
    uint8_t dac_left;
    uint8_t dac_right;
    /** @brief Samples made since reset. */
    uint64_t samples;
} ngp_t6w28_state;

/** @brief The device: the state, the output table and the sample buffer. */
typedef struct ngp_t6w28 {
    ngp_t6w28_state s;
    double level[16];
    ngp_t6w28_sample buf[NGP_T6W28_BUF];
    size_t head;
    size_t count;
    /** @brief Samples dropped from a full buffer since reset. */
    uint64_t dropped;
} ngp_t6w28;

/** @brief Power on: DAC mode, silent, clock 0, empty buffer. */
void ngp_t6w28_reset(ngp_t6w28 *d);
/**
 * @brief Makes every sample taken before clock until. Sample n is taken at clock 32n, after the writes at that
 * clock, as ares's PSG thread does (it runs while its clock is behind the CPU's, which it reaches before a write).
 */
void ngp_t6w28_catch_up(ngp_t6w28 *d, uint64_t until);
/** @brief Catches up to clock time, then writes the left port (I/O 0xA1, APU 0x4001). */
void ngp_t6w28_write_left(ngp_t6w28 *d, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then writes the right port (I/O 0xA0, APU 0x4000). */
void ngp_t6w28_write_right(ngp_t6w28 *d, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then writes the left DAC (I/O 0xA3). */
void ngp_t6w28_write_dac_left(ngp_t6w28 *d, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then writes the right DAC (I/O 0xA2). */
void ngp_t6w28_write_dac_right(ngp_t6w28 *d, uint64_t time, uint8_t data);
/** @brief Catches up to clock time, then selects the PSG as the output. */
void ngp_t6w28_enable_psg(ngp_t6w28 *d, uint64_t time);
/** @brief Catches up to clock time, then selects the DACs as the output. */
void ngp_t6w28_enable_dac(ngp_t6w28 *d, uint64_t time);
/** @brief Catches up to clock time, then writes I/O 0xB8: 0x55 selects the PSG, 0xAA the DACs, anything else nothing. */
void ngp_t6w28_select(ngp_t6w28 *d, uint64_t time, uint8_t data);
/** @brief The clock at which the next sample is taken: catching up past it makes the sample. */
uint64_t ngp_t6w28_next(const ngp_t6w28 *d);
/** @brief Moves up to max samples, oldest first, out of the buffer; returns how many. */
size_t ngp_t6w28_drain(ngp_t6w28 *d, ngp_t6w28_sample *out, size_t max);
/** @brief Copies the registers and the clock out. */
void ngp_t6w28_save(const ngp_t6w28 *d, ngp_t6w28_state *out);
/** @brief Loads a saved state and empties the buffer. */
void ngp_t6w28_restore(ngp_t6w28 *d, const ngp_t6w28_state *in);

#endif
