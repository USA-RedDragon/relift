/**
 * @file audio.h
 * @brief The Mega Drive's sound as 16-bit stereo at a host rate: the YM2612
 * (one stereo sample per 1008 master clocks) and the PSG (one per 240),
 * mixed and resampled the way runtime/guests/sms/audio.c does it.
 *
 * Output frame k covers the master clocks from k * mclk / rate up to
 * (k + 1) * mclk / rate; per chip it is the mean of the samples completed in
 * that span (a box filter), or the last sample when none completed, taken in
 * integers so every host makes the same frames. The PSG's level (0 to 0.625
 * after the console's gain) is scaled to MD_AUDIO_PSG_SCALE and added to
 * both sides; a DC blocker follows.
 */
#ifndef RELIFT_GENESIS_AUDIO_H
#define RELIFT_GENESIS_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#include "mdpsg.h"
#include "ym2612.h"

/** @brief The default host rate. */
#define MD_AUDIO_RATE 48000u
/** @brief Chip samples drained and not yet resampled. */
#define MD_AUDIO_HELD 256u
/** @brief The PSG's full-scale contribution, against the YM2612's 16-bit sum. */
#define MD_AUDIO_PSG_SCALE 8192.0

/** @brief The resampler's state. */
typedef struct md_audio {
    const struct md_cart_audio *cart;
    uint32_t rate, mclk;
    uint64_t frames;
    uint64_t psg_n, ym_n;
    uint64_t epoch_master, epoch_zclk;
    uint32_t zclk_div;
    int64_t psg_sum, ym_sum_l, ym_sum_r;
    uint32_t psg_count, ym_count;
    int32_t psg, ym_l, ym_r;
    sms_psg_sample psg_held[MD_AUDIO_HELD];
    int16_t ym_held[MD_AUDIO_HELD * 2];
    size_t psg_at, psg_len, ym_at, ym_len;
    int64_t dc_in[2], dc_out[2];
} md_audio;

/** @brief Clock since reset, keeping the completed ticks at the last divider change. */
static inline uint64_t md_audio_zclk(const md_audio *a, uint64_t now)
{
    return a->epoch_zclk + (now > a->epoch_master ? (now - a->epoch_master) / a->zclk_div : 0);
}

/** @brief Starts the resampler at rate frames per second for a console of master clock mclk. */
void md_audio_init(md_audio *a, const sms_psg *psg, const md_ym2612 *ym, uint32_t mclk, uint32_t rate);
/**
 * @brief Catches both chips up to master clock now and writes up to max stereo frames completed by then into out
 * (interleaved left, right); returns how many. Call at least once a frame so the chips' buffers do not fill.
 */
size_t md_audio_take(md_audio *a, sms_psg *psg, md_ym2612 *ym, uint64_t now, int16_t *out, size_t max);

#endif
