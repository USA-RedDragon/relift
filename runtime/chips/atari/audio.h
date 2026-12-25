/**
 * @file audio.h
 * @brief POKEY sound as 16-bit stereo at a host rate, for the runtime's
 * audio output (rl_audio_write): one or two POKEYs (left and right for a
 * stereo upgrade; one POKEY is centred on both sides), resampled.
 *
 * Output frame k covers the machine cycles from k * clock / rate up to
 * (k + 1) * clock / rate; it is the mean of the POKEY samples completed in
 * that span (a box filter), or the last sample when none completed, taken in
 * integers so every host makes the same frames, then a DC blocker. The
 * frames go to the caller's buffer, so a 7800 can mix them with TIA sound
 * before rl_audio_write.
 */
#ifndef RELIFT_CHIPS_ATARI_AUDIO_H
#define RELIFT_CHIPS_ATARI_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#include "antic.h"
#include "pokey.h"

/** @brief The default host rate. */
#define RL_ATARI_AUDIO_RATE 48000u
/** @brief POKEY samples drained and not yet resampled, per POKEY. */
#define RL_ATARI_AUDIO_HELD 512u

/** @brief The resampler's state. */
typedef struct rl_atari_audio {
    uint32_t rate;
    uint64_t clock_hz_numerator, clock_hz_denominator;
    unsigned chips;
    uint64_t frames;
    uint64_t n;
    int64_t sum[2];
    uint32_t count;
    int32_t last[2];
    uint16_t held[2][RL_ATARI_AUDIO_HELD];
    size_t at, len;
    int64_t dc_in[2], dc_out[2];
} rl_atari_audio;

/**
 * @brief Starts the resampler for chips POKEYs (1 or 2) clocked at
 * clock_hz_numerator / clock_hz_denominator POKEY cycles per second, at
 * rate frames per second.
 */
void rl_atari_audio_init_clock(rl_atari_audio *a, uint64_t clock_hz_numerator, uint64_t clock_hz_denominator,
                               uint32_t rate, unsigned chips);
/** @brief rl_atari_audio_init_clock with the machine clock of region's computers and 5200. */
void rl_atari_audio_init(rl_atari_audio *a, rl_atari_region region, uint32_t rate, unsigned chips);
/**
 * @brief Catches the POKEYs (pokey[0], and pokey[1] when there are two) up
 * to cycle now and writes up to max stereo frames completed by then into
 * out (interleaved left, right); returns how many. Call at least once per
 * frame so the POKEY rings do not fill.
 */
size_t rl_atari_audio_take(rl_atari_audio *a, rl_pokey *const *pokey, uint64_t now, int16_t *out, size_t max);

#endif
