/**
 * @file audio_test.c
 * @brief The TIA's sound resampled to the host rate: frame count over a
 * second of color clocks, silence at a constant DAC level, a square wave
 * passing the DC blocker.
 */
#include "audio.h"
#include "runner.h"

static a2600_tia tia;
static a2600_audio aud;
static int16_t out[2 * 4096];

TEST(one_second_makes_rate_frames)
{
    a2600_tia_reset(&tia);
    a2600_audio_init(&aud, &tia, A2600_NTSC, 48000);
    uint64_t second = a2600_clock_hz_numerator(A2600_NTSC) / a2600_clock_hz_denominator(A2600_NTSC);
    size_t total = 0;
    for (uint64_t now = 0; now <= second; now += 228 * 64) {
        uint64_t t = now < second ? now : second;
        total += a2600_audio_take(&aud, &tia, t, out, 4096);
    }
    total += a2600_audio_take(&aud, &tia, second, out, 4096);
    CHECK(total >= 47999 && total <= 48000);
}

TEST(constant_level_settles_to_silence)
{
    a2600_tia_reset(&tia);
    a2600_audio_init(&aud, &tia, A2600_NTSC, 48000);
    a2600_tia_write(&tia, 0, 0x19, 15);
    size_t n = a2600_audio_take(&aud, &tia, 228 * 2000, out, 4096);
    CHECK(n > 1000);
    CHECK(out[2 * (n - 1)] > -64 && out[2 * (n - 1)] < 64);
    CHECK_EQ(out[2 * (n - 1)], out[2 * (n - 1) + 1]);
}

TEST(square_wave_swings_both_ways)
{
    a2600_tia_reset(&tia);
    a2600_audio_init(&aud, &tia, A2600_NTSC, 48000);
    a2600_tia_write(&tia, 0, 0x15, 4);
    a2600_tia_write(&tia, 0, 0x17, 31);
    a2600_tia_write(&tia, 0, 0x19, 15);
    size_t n = a2600_audio_take(&aud, &tia, 228 * 2000, out, 4096);
    int16_t lo = 0, hi = 0;
    for (size_t i = n / 2; i < n; i++) {
        if (out[2 * i] < lo)
            lo = out[2 * i];
        if (out[2 * i] > hi)
            hi = out[2 * i];
    }
    CHECK(hi > 1000);
    CHECK(lo < -1000);
}
