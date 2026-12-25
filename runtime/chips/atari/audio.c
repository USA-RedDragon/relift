/**
 * @file audio.c
 * @brief POKEY sound resampled to the host rate.
 */
#include "audio.h"

#include <relift/abi_core.h>

#include <string.h>

#define DC_KEEP 32604
#define MID 32768

void rl_atari_audio_init_clock(rl_atari_audio *a, uint64_t clock_hz_numerator, uint64_t clock_hz_denominator,
                               uint32_t rate, unsigned chips)
{
    memset(a, 0, sizeof *a);
    a->rate = rate ? rate : RL_ATARI_AUDIO_RATE;
    a->clock_hz_numerator = clock_hz_numerator;
    a->clock_hz_denominator = clock_hz_denominator ? clock_hz_denominator : 1;
    a->chips = chips == 2 ? 2 : 1;
}

void rl_atari_audio_init(rl_atari_audio *a, rl_atari_region region, uint32_t rate, unsigned chips)
{
    rl_atari_audio_init_clock(a, rl_atari_clock_hz_numerator(region), rl_atari_clock_hz_denominator(region), rate,
                              chips);
}

static uint64_t frame_end(const rl_atari_audio *a, uint64_t k)
{
    return rl_muladddiv64(k + 1, a->clock_hz_numerator, 0, (uint64_t)a->rate * a->clock_hz_denominator);
}

static int16_t clamp16(int64_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

static void emit(rl_atari_audio *a, int16_t *out)
{
    for (unsigned c = 0; c < 2; c++) {
        int64_t x = a->count ? a->sum[c] / (int64_t)a->count : a->last[c];
        int64_t y = x - a->dc_in[c] + a->dc_out[c] * DC_KEEP / 32768;
        a->dc_in[c] = x;
        a->dc_out[c] = y;
        out[c] = clamp16(y);
        a->sum[c] = 0;
    }
    a->count = 0;
    a->frames++;
}

static size_t refill(rl_atari_audio *a, rl_pokey *const *pokey)
{
    size_t n = rl_pokey_drain(pokey[0], a->held[0], RL_ATARI_AUDIO_HELD);
    if (a->chips == 2) {
        size_t m = rl_pokey_drain(pokey[1], a->held[1], n);
        for (size_t i = m; i < n; i++)
            a->held[1][i] = MID;
    } else {
        memcpy(a->held[1], a->held[0], n * sizeof a->held[0][0]);
    }
    return n;
}

size_t rl_atari_audio_take(rl_atari_audio *a, rl_pokey *const *pokey, uint64_t now, int16_t *out, size_t max)
{
    rl_pokey_catch_up(pokey[0], now);
    if (a->chips == 2)
        rl_pokey_catch_up(pokey[1], now);
    size_t made = 0;
    for (;;) {
        if (a->at == a->len) {
            a->len = refill(a, pokey);
            a->at = 0;
        }
        uint64_t ts = a->at < a->len ? rl_pokey_sample_end(a->n) : UINT64_MAX;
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
        for (unsigned c = 0; c < 2; c++) {
            a->last[c] = ((int32_t)a->held[c][a->at] - MID) / 2;
            a->sum[c] += a->last[c];
        }
        a->at++;
        a->count++;
        a->n++;
    }
    return made;
}
