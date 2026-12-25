/**
 * @file saa1099.h
 * @brief Philips SAA1099 stereo sound generator: six square-wave tone
 * generators in two groups of three, two noise generators, two envelope
 * generators and per-channel left and right amplitude. A C port of the
 * device in SAASound (Dave Hooper and Simon Owen, BSD-3-Clause, see NOTICE),
 * whose behaviour comes from Dave Hooper's measurements of a real chip
 * (Vogons "CMS/GameBlaster emulation thread", 2018, and SAASound's README)
 * and Jepael's recording of a real SAA1099P's noise generator (Vogons
 * viewtopic.php?f=9&t=51695: an 18-bit Galois shifter, x^18 + x^11 + x,
 * verified against the recorded noise), set against the Philips SAA1099
 * data sheets (1984, 1986): the 18-bit Galois noise
 * shifter, envelopes that act only on channels 2 and 5 through the chip's
 * pulse-density amplitude table, frequency and octave writes that take
 * effect at the next half-cycle, the sync bit that holds and silences every
 * generator, and the enable bit that only mutes the output.
 *
 * The chip makes one stereo sample every 256 input clocks (31250 Hz at the
 * SAM Coupe's 8 MHz). Each sample is the chip's state at that clock: the
 * six channel levels summed, eleven times SAASound's unscaled amplifier sum
 * (one channel at amplitude 15 without an envelope is 480 * 11 = 5280).
 */
#ifndef RELIFT_CHIPS_SAA1099_H
#define RELIFT_CHIPS_SAA1099_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RL_SAA1099_CLOCK_DIVIDER 256
#define RL_SAA1099_OUT_SCALE 11

typedef struct {
    uint64_t counter;
    uint64_t add;
    int level;
    uint8_t cur_offset, cur_octave, next_offset, next_octave;
    bool ignore_offset, new_data, sync;
} rl_saa1099_freq;

typedef struct {
    uint64_t counter;
    uint64_t add;
    bool sync;
    uint8_t source;
    uint32_t rand;
} rl_saa1099_noise;

typedef struct {
    bool enabled, ended, new_data, invert_right, external, looping;
    uint8_t phase, position, resolution, phases, mode;
    uint8_t next_data;
    int left, right;
} rl_saa1099_env;

typedef struct {
    uint8_t left, right;
    uint8_t mix;
    bool mute, sync;
    int intermediate;
} rl_saa1099_amp;

/** One chip. Fields are read-only outside saa1099.c. */
typedef struct {
    uint8_t selected_reg;
    bool output_enabled, sync;
    rl_saa1099_freq freq[6];
    rl_saa1099_noise noise[2];
    rl_saa1099_env env[2];
    rl_saa1099_amp amp[6];
} rl_saa1099;

/** Power-on state. */
void rl_saa1099_reset(rl_saa1099 *s);
/** Address (register select) write; selecting register 24 or 25 clocks an
 * externally clocked envelope. */
void rl_saa1099_control_w(rl_saa1099 *s, uint8_t data);
/** Data write to the selected register. */
void rl_saa1099_data_w(rl_saa1099 *s, uint8_t data);
/** Make frames stereo samples (left, right interleaved) into out. */
void rl_saa1099_generate(rl_saa1099 *s, int16_t *out, size_t frames);
/** Half-period of a tone channel in input clocks at its current octave and
 * frequency, (511 - frequency) << (8 - octave). */
uint32_t rl_saa1099_tone_period(const rl_saa1099 *s, unsigned ch);

#endif
