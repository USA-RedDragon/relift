/**
 * @file psg.h
 * @brief The HuC6280's sound generator (PSG): six channels with 32-sample
 * 5-bit wave RAM, direct (DDA) mode, noise on channels 5 and 6, the LFO
 * (channel 2 modulating channel 1's frequency), per-channel and main
 * left/right volume. It steps once every PCE_PSG_DIVIDER master clocks.
 *
 * pce_psg_run catches it up (call it before every register write);
 * the mixed stereo output is kept as one sample per PCE_PSG_SPAN steps
 * and pce_psg_take resamples it to the host rate (box filter, then a DC
 * blocker), as runtime/guests/a2600/audio.c does.
 */
#ifndef RELIFT_PCE_PSG_H
#define RELIFT_PCE_PSG_H

#include <stddef.h>
#include <stdint.h>

/** @brief PSG steps averaged into one held sample. */
#define PCE_PSG_SPAN 32u
/** @brief Held samples kept between takes. */
#define PCE_PSG_HELD 8192u
/** @brief The default host rate. */
#define PCE_PSG_RATE 48000u

/** @brief One channel. */
typedef struct pce_psg_channel {
    uint16_t freq, period;
    uint8_t volume, direct, enable, vol_l, vol_r;
    uint8_t wave[32];
    uint8_t offset, sample;
    uint8_t noise_freq, noise_enable, noise_sample;
    uint16_t noise_period;
    uint16_t lfsr;
} pce_psg_channel;

/** @brief The PSG and its resampler. */
typedef struct pce_psg {
    pce_psg_channel ch[6];
    uint8_t select, main_l, main_r, lfo_freq, lfo_ctrl;
    uint16_t lfo_count;
    /** @brief Master clocks done (a multiple of PCE_PSG_DIVIDER). */
    uint64_t time;
    /** @brief PSG steps done. */
    uint64_t steps;
    int64_t span_l, span_r;
    uint32_t span_n;
    int32_t held[PCE_PSG_HELD][2];
    size_t head, len;
    uint64_t dropped;

    uint32_t rate;
    uint64_t frames;
    uint64_t taken;
    int64_t sum_l, sum_r;
    uint32_t count;
    int32_t last_l, last_r;
    int64_t dc_in[2], dc_out[2];
} pce_psg;

/** @brief Powers the PSG on, with the resampler at rate frames per second. */
void pce_psg_reset(pce_psg *p, uint32_t rate);
/** @brief Runs every step that completes by master clock now. */
void pce_psg_run(pce_psg *p, uint64_t now);
/** @brief Writes register a (0-15 of the $0800 page) at master clock now. */
void pce_psg_write(pce_psg *p, uint64_t now, uint8_t a, uint8_t data);
/** @brief The mixed output of the channels as they are now (left, right). */
void pce_psg_mix(const pce_psg *p, int32_t *left, int32_t *right);
/**
 * @brief Catches up to now and writes up to max stereo frames (interleaved)
 * completed by then; returns how many.
 */
size_t pce_psg_take(pce_psg *p, uint64_t now, int16_t *out, size_t max);

#endif
