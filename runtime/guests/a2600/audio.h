/**
 * @file audio.h
 * @brief The 2600's sound as 16-bit stereo at a host rate: the TIA's mixed
 * channel samples (two per line), centred on both sides and resampled.
 *
 * Output frame k covers the color clocks from k * clock / rate up to
 * (k + 1) * clock / rate; it is the mean of the TIA samples completed in
 * that span (a box filter), or the last sample when none completed. The
 * mean is taken in integers, so every host makes the same frames. A DC
 * blocker follows, as the console's output capacitor does.
 */
#ifndef RELIFT_A2600_AUDIO_H
#define RELIFT_A2600_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#include "tia.h"

/** @brief The default host rate. */
#define A2600_AUDIO_RATE 44100u

/** @brief TIA samples drained and not yet resampled. */
#define A2600_AUDIO_HELD 256u

/** @brief The resampler's state. */
typedef struct a2600_audio {
    uint32_t rate;
    uint64_t clock_hz_numerator, clock_hz_denominator;
    /** @brief Output frames made. */
    uint64_t frames;
    /** @brief TIA samples taken so far. */
    uint64_t n;
    int64_t sum;
    uint32_t count;
    int32_t last;
    uint16_t held[A2600_AUDIO_HELD];
    size_t at, len;
    int64_t dc_in, dc_out;
} a2600_audio;

/** @brief Starts the resampler for t on region's clock at rate frames per second. */
void a2600_audio_init(a2600_audio *a, const a2600_tia *t, a2600_region region, uint32_t rate);
/**
 * @brief Catches the TIA up to color clock now and writes up to max stereo
 * frames completed by then into out (interleaved left, right); returns how
 * many. Call at least once per frame so the TIA's buffer does not fill.
 */
size_t a2600_audio_take(a2600_audio *a, a2600_tia *t, uint64_t now, int16_t *out, size_t max);

#endif
