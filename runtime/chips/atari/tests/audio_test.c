/**
 * @file audio_test.c
 * @brief The POKEY resampler: frame count per second, silence on a constant
 * level, and a stereo second POKEY.
 */
#include "audio.h"
#include "runner.h"

static rl_pokey left, right;
static rl_atari_audio aud;
static int16_t out[2 * 4096];

TEST(one_second_makes_48000_frames)
{
    rl_pokey_reset(&left, NULL);
    rl_pokey *chips[1] = {&left};
    rl_atari_audio_init(&aud, RL_ATARI_NTSC, 48000, 1);
    uint64_t second = rl_muldiv64(1, 315000000u, 176u);
    size_t total = 0;
    for (uint64_t t = 0; t < second; t += 28 * 64)
        total += rl_atari_audio_take(&aud, chips, t, out, 4096);
    total += rl_atari_audio_take(&aud, chips, second, out, 4096);
    CHECK(total >= 47999 && total <= 48000);
}

TEST(constant_level_settles_to_silence)
{
    rl_pokey_reset(&left, NULL);
    rl_pokey *chips[1] = {&left};
    rl_atari_audio_init(&aud, RL_ATARI_NTSC, 48000, 1);
    rl_pokey_write(&left, 0, RL_POKEY_AUDC1, 0x1F);
    size_t n = rl_atari_audio_take(&aud, chips, 114 * 4000, out, 4096);
    CHECK(n > 1000);
    CHECK(out[2 * (n - 1)] > -64 && out[2 * (n - 1)] < 64);
    CHECK_EQ(out[2 * (n - 1)], out[2 * (n - 1) + 1]);
}

TEST(second_pokey_drives_the_right_side)
{
    rl_pokey_reset(&left, NULL);
    rl_pokey_reset(&right, NULL);
    rl_pokey *chips[2] = {&left, &right};
    rl_atari_audio_init(&aud, RL_ATARI_PAL, 48000, 2);
    rl_pokey_write(&right, 0, RL_POKEY_SKCTL, 3);
    rl_pokey_write(&right, 1, RL_POKEY_AUDF1, 40);
    rl_pokey_write(&right, 2, RL_POKEY_AUDC1, 0xAF);
    size_t n = rl_atari_audio_take(&aud, chips, 114 * 2000, out, 4096);
    int16_t lmax = 0, rmax = 0;
    for (size_t i = n / 2; i < n; i++) {
        if (out[2 * i] > lmax)
            lmax = out[2 * i];
        if (out[2 * i + 1] > rmax)
            rmax = out[2 * i + 1];
    }
    CHECK_EQ(lmax, 0);
    CHECK(rmax > 1000);
}
