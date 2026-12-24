/**
 * @file audio.c
 * @brief The TIA's sound resampled to the host rate.
 */
#include "audio.h"

#include <relift/abi_core.h>

#include <string.h>

#define DC_KEEP 32604
#define MID 32768

void a2600_audio_init(a2600_audio *a, const a2600_tia *t, a2600_region region, uint32_t rate)
{
    memset(a, 0, sizeof *a);
    a->rate = rate ? rate : A2600_AUDIO_RATE;
    a->clock_hz_numerator = a2600_clock_hz_numerator(region);
    a->clock_hz_denominator = a2600_clock_hz_denominator(region);
    a->n = t->s.samples - t->count;
}

/** @brief The color clock at which output frame k ends. */
static uint64_t frame_end(const a2600_audio *a, uint64_t k)
{
    return rl_muladddiv64(k + 1, a->clock_hz_numerator, 0, (uint64_t)a->rate * a->clock_hz_denominator);
}

static int16_t clamp16(int64_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

static void emit(a2600_audio *a, int16_t *out)
{
    int64_t x = a->count ? a->sum / (int64_t)a->count : a->last;
    int64_t y = x - a->dc_in + a->dc_out * DC_KEEP / 32768;
    a->dc_in = x;
    a->dc_out = y;
    out[0] = out[1] = clamp16(y);
    a->sum = 0;
    a->count = 0;
    a->frames++;
}

size_t a2600_audio_take(a2600_audio *a, a2600_tia *t, uint64_t now, int16_t *out, size_t max)
{
    a2600_tia_catch_up(t, now);
    size_t made = 0;
    for (;;) {
        if (a->at == a->len) {
            a->len = a2600_tia_drain(t, a->held, A2600_AUDIO_HELD);
            a->at = 0;
        }
        uint64_t ts = a->at < a->len ? a2600_tia_sample_end(a->n) : UINT64_MAX;
        uint64_t end = frame_end(a, a->frames);
        if (end < ts && end <= now) {
            if (made == max)
                break;
            emit(a, out + 2 * made);
            made++;
            continue;
        }
        if (ts == UINT64_MAX)
            break;
        a->last = ((int32_t)a->held[a->at++] - MID) / 2;
        a->sum += a->last;
        a->count++;
        a->n++;
    }
    return made;
}
