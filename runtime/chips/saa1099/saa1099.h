/**
 * @file saa1099.h
 * @brief Philips SAA1099 stereo sound generator: six square-wave tone
 * generators in two groups of three, two noise generators, two envelope
 * generators and per-channel left and right amplitude. A C port of MAME's
 * saa1099_device (src/devices/sound/saa1099.cpp, Juergen Buchmueller and
 * Manuel Abadia, BSD-3-Clause, see NOTICE): the same register map, square
 * wave counters, 18-bit noise polynomial, envelope tables and mixing.
 *
 * The chip makes one stereo sample every 256 input clocks (31250 Hz at the
 * SAM Coupe's 8 MHz). A sample is the sum of the six channels, each
 * amplitude * envelope / 16 (halved when tone and noise are both on and the
 * noise is high), scaled by 1/6 into a signed 16-bit range.
 */
#ifndef RELIFT_CHIPS_SAA1099_H
#define RELIFT_CHIPS_SAA1099_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RL_SAA1099_CLOCK_DIVIDER 256

typedef struct {
    uint8_t frequency;
    bool freq_enable;
    bool noise_enable;
    uint8_t octave;
    uint16_t amplitude[2];
    uint8_t envelope[2];
    int32_t counter;
    uint8_t level;
} rl_saa1099_channel;

typedef struct {
    int32_t counter;
    int32_t freq;
    uint32_t level;
} rl_saa1099_noise;

/** One chip. Fields are read-only outside saa1099.c. */
typedef struct {
    uint8_t noise_params[2];
    bool env_enable[2];
    bool env_reverse_right[2];
    uint8_t env_mode[2];
    bool env_bits[2];
    bool env_clock[2];
    uint8_t env_step[2];
    bool all_ch_enable;
    bool sync_state;
    uint8_t selected_reg;
    rl_saa1099_channel channels[6];
    rl_saa1099_noise noise[2];
} rl_saa1099;

/** Power-on state. */
void rl_saa1099_reset(rl_saa1099 *s);
/** Address (register select) write. */
void rl_saa1099_control_w(rl_saa1099 *s, uint8_t data);
/** Data write to the selected register. */
void rl_saa1099_data_w(rl_saa1099 *s, uint8_t data);
/** Make frames stereo samples (left, right interleaved) into out. Silence
 * when the all-channels enable bit is clear. */
void rl_saa1099_generate(rl_saa1099 *s, int16_t *out, size_t frames);
/** Half-period of a tone channel in input clocks, (511 - frequency) <<
 * (8 - octave). */
uint32_t rl_saa1099_tone_period(const rl_saa1099 *s, unsigned ch);

#endif
