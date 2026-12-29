/**
 * @file audio_test.c
 * @brief The console's sound at the host rate: one second of CPU clocks
 * makes exactly the host rate's frames in pieces of any size, a PSG tone is
 * heard and its pitch is kept, the FM unit is heard on a Japanese Master
 * System when the audio control port unmutes it, and silence stays silent.
 */
#include "audio.h"
#include "runner.h"

#include <math.h>
#include <stdlib.h>

static sms m;
static sms_audio a;
static uint8_t rom[0x8000];
static int16_t pcm[2 * 44100 + 64];

static void boot(sms_region region)
{
    sms_config cfg = {.system = SMS_SYSTEM_MS, .region = region, .mapper = SMS_MAPPER_SEGA};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, sizeof rom), 0);
    sms_audio_init(&a, &m, SMS_AUDIO_RATE);
}

static void pcm_tone(unsigned channel)
{
    sms_out(&m, 0x7f, (uint8_t)(0x81u | channel << 5), 0);
    sms_out(&m, 0x7f, 0, 0);
}

static size_t pcm_cell(uint64_t start, sms_psg_sample out[2])
{
    sms_psg_catch_up(&m.psg, start + 2u * SMS_PSG_DIV);
    return sms_psg_drain(&m.psg, out, 2);
}

static double pcm_peak(const sms_psg_sample pair[2])
{
    return pair[0].left > pair[1].left ? pair[0].left : pair[1].left;
}

TEST(audio_psg_packed_nibbles_make_four_distinct_pcm_levels)
{
    boot(SMS_REGION_NTSC_U);
    pcm_tone(0);
    const uint8_t stream[] = {0x06, 0x3f};
    const double peaks[] = {0.25, 0.0625, 0.125, 0};
    for (unsigned i = 0; i < 4; ++i) {
        uint64_t start = i * 2u * SMS_PSG_DIV;
        uint8_t level = (stream[i / 2] >> ((i & 1u) ? 0 : 4)) & 15u;
        sms_out(&m, 0x7f, (uint8_t)(0x90u | level), start);
        sms_psg_sample pair[2];
        CHECK_EQ(pcm_cell(start, pair), 2u);
        CHECK(fabs(pcm_peak(pair) - peaks[i]) < 0.003);
        CHECK(pair[0].left == pair[0].right && pair[1].left == pair[1].right);
    }
}

TEST(audio_psg_packed_bits_alternate_full_and_silent_cells)
{
    boot(SMS_REGION_NTSC_U);
    pcm_tone(1);
    const uint8_t stream = 0xb4;
    const double peaks[] = {0.25, 0, 0.25, 0.25, 0, 0.25, 0, 0};
    for (unsigned i = 0; i < 8; ++i) {
        uint64_t start = i * 2u * SMS_PSG_DIV;
        sms_out(&m, 0x7f, (stream & (0x80u >> i)) ? 0xb0 : 0xbf, start);
        sms_psg_sample pair[2];
        CHECK_EQ(pcm_cell(start, pair), 2u);
        CHECK(pcm_peak(pair) == peaks[i]);
        CHECK_EQ(pair[0].att[0], 15);
        CHECK_EQ(pair[1].att[2], 15);
    }
}

TEST(audio_psg_lookup_pcm_combines_three_attenuations)
{
    boot(SMS_REGION_NTSC_U);
    for (unsigned channel = 0; channel < 3; ++channel)
        pcm_tone(channel);
    const uint8_t lookup[256][3] = {[0x41] = {0x90, 0xb3, 0xd6}, [0xf2] = {0x9f, 0xb6, 0xd9}};
    const uint8_t stream[] = {0xf2, 0x41, 0xf2};
    const double peaks[] = {0.09375, 0.4375, 0.09375};
    for (unsigned i = 0; i < 3; ++i) {
        uint64_t start = i * 2u * SMS_PSG_DIV;
        for (unsigned channel = 0; channel < 3; ++channel)
            sms_out(&m, 0x7f, lookup[stream[i]][channel], start + channel);
        sms_psg_sample pair[2];
        CHECK_EQ(pcm_cell(start, pair), 2u);
        CHECK(fabs(pcm_peak(pair) - peaks[i]) < 0.004);
    }
}

static size_t take_second(void)
{
    size_t n = 0;
    for (uint64_t t = 12345;; t += 12345) {
        uint64_t now = t < 3579545 ? t : 3579545;
        n += sms_audio_take(&a, &m, now, pcm + 2 * n, 44100 + 32 - n);
        if (now == 3579545)
            return n;
    }
}

TEST(audio_a_second_of_clocks_makes_a_second_of_frames)
{
    boot(SMS_REGION_NTSC_U);
    CHECK_EQ(take_second(), 44100);
    int peak = 0;
    for (size_t i = 0; i < 2 * 44100; i++)
        peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
    CHECK_EQ(peak, 0);
}

TEST(audio_ntsc_sample_boundary_uses_the_exact_cpu_clock)
{
    boot(SMS_REGION_NTSC_U);
    /* At (315/88 MHz)/44100 Hz, sample 77 ends at CPU T-state 6250,
     * not 6249 as predicted by the rounded 3579545 Hz clock. */
    CHECK_EQ(sms_audio_take(&a, &m, 6249, pcm, 44100), 76u);
    CHECK_EQ(sms_audio_take(&a, &m, 6250, pcm, 44100), 1u);
}

TEST(audio_a_psg_tone_keeps_its_pitch)
{
    boot(SMS_REGION_NTSC_U);
    sms_out(&m, 0x7F, 0x80 | 0x0E, 0);
    sms_out(&m, 0x7F, 0x07, 0);
    sms_out(&m, 0x7F, 0x90, 0);
    CHECK_EQ(take_second(), 44100);
    int crossings = 0;
    for (size_t i = 1; i < 44100; i++)
        crossings += (pcm[2 * (i - 1)] < 0) != (pcm[2 * i] < 0);
    int hz = crossings / 2;
    int want = (int)(3579545 / (32 * 0x7E));
    CHECK(hz >= want - 4 && hz <= want + 4);
    CHECK(pcm[2000] == pcm[2001]);
}

static void render_f2_mode(uint8_t mode, bool psg, bool fm)
{
    boot(SMS_REGION_NTSC_J);
    if (psg) {
        sms_out(&m, 0x7f, 0x8e, 0);
        sms_out(&m, 0x7f, 0x07, 0);
        sms_out(&m, 0x7f, 0x96, 0);
    }
    if (fm) {
        sms_out(&m, 0xf0, 0x30, 0);
        sms_out(&m, 0xf1, 0x14, 0);
        sms_out(&m, 0xf0, 0x10, 0);
        sms_out(&m, 0xf1, 0xac, 0);
        sms_out(&m, 0xf0, 0x20, 0);
        sms_out(&m, 0xf1, 0x17, 0);
    }
    sms_out(&m, 0xf2, mode, 0);
    CHECK_EQ(sms_audio_take(&a, &m, 30000, pcm, 600), 369u);
}

TEST(audio_japanese_f2_mute_modes_select_the_expected_mix)
{
    static int16_t reference[4][738];
    const bool psg[] = {true, false, false, true};
    const bool fm[] = {false, true, false, true};
    for (unsigned i = 0; i < 4; ++i) {
        render_f2_mode(3, psg[i], fm[i]);
        for (unsigned k = 0; k < 738; ++k)
            reference[i][k] = pcm[k];
    }
    for (unsigned i = 0; i < 4; ++i) {
        unsigned audible = 0;
        render_f2_mode((uint8_t)i, true, true);
        for (unsigned k = 0; k < 738; ++k) {
            CHECK_EQ(pcm[k], reference[i][k]);
            audible += pcm[k] != 0;
        }
        CHECK_EQ(audible != 0, i != 2);
    }
    bool different = false;
    for (unsigned k = 0; k < 738; ++k)
        different |= reference[1][k] != reference[3][k];
    CHECK(different);
}

TEST(audio_fm_detection_requires_repeated_low_bit_readback)
{
    const uint8_t pattern[] = {1, 0, 1, 1, 0, 0, 1, 0};
    for (unsigned profile = 0; profile < 3; ++profile) {
        sms_config cfg = {.system = profile == 2 ? SMS_SYSTEM_GG : SMS_SYSTEM_MS,
                          .region = profile == 0 ? SMS_REGION_NTSC_J : SMS_REGION_NTSC_U};
        sms_free(&m);
        CHECK_EQ(sms_init(&m, &cfg, rom, sizeof rom), 0);
        sms_out(&m, 0x3e, 0x04, 0);
        unsigned matches = 0;
        for (unsigned i = 0; i < sizeof pattern; ++i) {
            uint64_t time = 160u + i * 256u;
            sms_out(&m, 0xf2, pattern[i], time);
            uint8_t read = sms_in(&m, 0xf2, time + 64u) & 7u;
            matches += read == pattern[i];
        }
        CHECK_EQ(matches, profile == 0 ? sizeof pattern : 0);
    }
}

TEST(audio_fm_is_heard_on_a_japanese_console_when_unmuted)
{
    boot(SMS_REGION_NTSC_J);
    sms_out(&m, 0xF2, 0x01, 0);
    sms_out(&m, 0xF0, 0x30, 0);
    sms_out(&m, 0xF1, 0x10, 0);
    sms_out(&m, 0xF0, 0x10, 0);
    sms_out(&m, 0xF1, 0xAC, 0);
    sms_out(&m, 0xF0, 0x20, 0);
    sms_out(&m, 0xF1, 0x17, 0);
    CHECK_EQ(take_second(), 44100);
    int peak = 0;
    for (size_t i = 0; i < 2 * 44100; i++)
        peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
    CHECK(peak > 100);
    boot(SMS_REGION_NTSC_J);
    sms_out(&m, 0xF0, 0x30, 0);
    sms_out(&m, 0xF1, 0x10, 0);
    sms_out(&m, 0xF0, 0x20, 0);
    sms_out(&m, 0xF1, 0x17, 0);
    CHECK_EQ(take_second(), 44100);
    peak = 0;
    for (size_t i = 0; i < 2 * 44100; i++)
        peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
    CHECK_EQ(peak, 0);
}
