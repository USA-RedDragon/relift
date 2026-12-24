/**
 * @file ym2612.h
 * @brief The Mega Drive's YM2612 (OPN2): six FM channels of four operators,
 * the LFO, the channel 3 special mode, SSG-EG, the DAC on channel 6, timers
 * A and B, the status read with the busy flag, and the stereo output at the
 * chip's own rate.
 *
 * Time is the master clock. The chip makes one stereo sample every 144
 * 68000 clocks (1008 master clocks); sample k is complete at master clock
 * 1008 (k + 1). A write at master clock t first catches the chip up, so it is
 * heard from the samples completed after t. A data write keeps the chip
 * busy for 32 internal cycles (6 chip clocks each, the chip clock being
 * the 68000's), during which the status read has bit 7 set.
 */
#ifndef RELIFT_GENESIS_YM2612_H
#define RELIFT_GENESIS_YM2612_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Master clocks per sample. */
#define MD_YM_SAMPLE_MCLK 1008u
/** @brief Master clocks a data write keeps the busy flag set: 32 internal cycles of 6 chip clocks. */
#define MD_YM_BUSY_MCLK (32u * 6u * 7u)
/** @brief Samples the buffer holds before it drops the oldest. */
#define MD_YM_BUF 4096u

/** @brief Timer A (10-bit, one count per sample) or B (8-bit, one count per 16 samples). */
typedef struct md_ym_timer {
    bool enable, enable_latch, irq, line;
    uint16_t period, counter;
    uint8_t divider;
} md_ym_timer;

/** @brief One operator. */
typedef struct md_ym_op {
    bool key_on, key_line, tremolo_enable;
    uint8_t key_scale, detune, multiple, total_level;
    uint16_t output_level;
    int16_t output, prior, prior_buffer;
    uint16_t pitch_value, pitch_reload, pitch_latch;
    uint8_t octave_value, octave_reload, octave_latch;
    uint32_t phase_value, phase_delta;
    uint8_t env_state;
    int32_t env_rate, env_divider;
    uint32_t env_steps;
    uint16_t env_value;
    uint8_t rate_scaling, attack_rate, decay_rate, sustain_rate, sustain_level, release_rate;
    bool ssg_enable, ssg_attack, ssg_alternate, ssg_hold, ssg_invert;
} md_ym_op;

/** @brief One channel. */
typedef struct md_ym_channel {
    bool left, right;
    uint8_t algorithm, feedback, vibrato, tremolo, mode;
    md_ym_op op[4];
} md_ym_channel;

/** @brief Everything a save state holds. */
typedef struct md_ym_state {
    uint16_t address;
    bool lfo_enable;
    uint8_t lfo_rate;
    uint32_t lfo_clock, lfo_divider;
    bool dac_enable;
    uint8_t dac_sample;
    uint16_t env_clock;
    uint32_t env_divider;
    md_ym_timer timer_a, timer_b;
    md_ym_channel ch[6];
    /** @brief Samples made since reset, and the master clock until which the chip is busy. */
    uint64_t samples;
    uint64_t busy_until;
} md_ym_state;

/** @brief The chip, its tables and the sample buffer (interleaved left, right). */
typedef struct md_ym2612 {
    md_ym_state s;
    uint16_t sine[0x400];
    int16_t pow2[0x200];
    int16_t buf[MD_YM_BUF * 2];
    size_t head, count;
    uint64_t dropped;
} md_ym2612;

/** @brief Power on: silent, clock 0, empty buffer. */
void md_ym_reset(md_ym2612 *y);
/** @brief The reset line was released: the registers power on, the clock and the buffer are kept. */
void md_ym_restart(md_ym2612 *y);
/** @brief Makes every sample completed by master clock now. */
void md_ym_catch_up(md_ym2612 *y, uint64_t now);
/** @brief A read of any port: bit 7 busy, bit 1 timer B, bit 0 timer A. */
uint8_t md_ym_read(md_ym2612 *y, uint64_t now, uint32_t port);
/** @brief A write of port (0 address bank 0, 1 data, 2 address bank 1, 3 data). */
void md_ym_write(md_ym2612 *y, uint64_t now, uint32_t port, uint8_t data);
/** @brief The master clock at which the next sample completes. */
uint64_t md_ym_next(const md_ym2612 *y);
/** @brief The master clock at which a timer next raises its status line, or UINT64_MAX (a sync deadline). */
uint64_t md_ym_next_timer(const md_ym2612 *y);
/** @brief Moves up to max stereo samples, oldest first, into out (interleaved); returns how many. */
size_t md_ym_drain(md_ym2612 *y, int16_t *out, size_t max);

#endif
