/**
 * @file psg_test.c
 * @brief The PSG through its ports: a known waveform stepping one sample
 * every frequency-register PSG steps (6 master clocks each), direct (DDA)
 * output, the main and channel balance, noise, the LFO muting channel 2,
 * and the resampler's frame count over a second.
 *
 * Full volume everywhere gives level 2731/16 per unit of a 5-bit sample.
 */
#include "machine.h"
#include "runner.h"

static pce_machine m;
static int16_t out[2 * 4096];

#define PSG 0x1fe800u
#define STEP PCE_PSG_DIVIDER

static void reset(void) { pce_machine_reset(&m, NULL, 0, PCE_MAPPER_PLAIN, 48000); }

static void psg(uint64_t now, uint8_t a, uint8_t d) { pce_write(&m, now, PSG + a, d); }

static void square(uint16_t freq)
{
    psg(0, 1, 0xff);
    psg(0, 0, 0);
    psg(0, 4, 0x00);
    for (unsigned i = 0; i < 32; i++)
        psg(0, 6, i < 16 ? 0x1f : 0x00);
    psg(0, 2, (uint8_t)freq);
    psg(0, 3, (uint8_t)(freq >> 8));
    psg(0, 5, 0xff);
    psg(0, 4, 0x9f);
}

static int32_t left(void)
{
    int32_t l, r;
    pce_psg_mix(&m.psg, &l, &r);
    return l;
}

static int32_t right(void)
{
    int32_t l, r;
    pce_psg_mix(&m.psg, &l, &r);
    return r;
}

TEST(waveform_steps_at_the_frequency_register)
{
    reset();
    square(0x100);
    CHECK_EQ(m.psg.ch[0].offset, 1);
    CHECK_EQ(left(), 31 * 2731 / 16);
    CHECK_EQ(right(), 31 * 2731 / 16);
    pce_psg_run(&m.psg, (15u * 256u - 1u) * STEP);
    CHECK_EQ(m.psg.ch[0].offset, 15);
    CHECK_EQ(left(), 31 * 2731 / 16);
    pce_psg_run(&m.psg, 15u * 256u * STEP);
    CHECK_EQ(m.psg.ch[0].offset, 16);
    CHECK_EQ(left(), 0);
    pce_psg_run(&m.psg, 31u * 256u * STEP);
    CHECK_EQ(m.psg.ch[0].offset, 0);
    CHECK_EQ(left(), 31 * 2731 / 16);
}

TEST(direct_mode_outputs_the_written_value)
{
    reset();
    psg(0, 1, 0xff);
    psg(0, 0, 2);
    psg(0, 5, 0xff);
    psg(0, 4, 0xdf);
    psg(0, 6, 0x10);
    CHECK_EQ(left(), 16 * 2731 / 16);
    pce_psg_run(&m.psg, 100000);
    CHECK_EQ(left(), 16 * 2731 / 16);
}

TEST(balance_and_volume_attenuate)
{
    reset();
    square(0x100);
    psg(0, 1, 0x0f);
    CHECK_EQ(left(), 0);
    CHECK_EQ(right(), 31 * 2731 / 16);
    psg(0, 1, 0xff);
    psg(0, 4, 0x9e);
    CHECK_EQ(left(), 31 * 2298 / 16);
    psg(0, 5, 0xef);
    CHECK_EQ(left(), 31 * 1627 / 16);
}

TEST(noise_on_channel_five)
{
    reset();
    psg(0, 1, 0xff);
    psg(0, 0, 4);
    psg(0, 5, 0xff);
    psg(0, 4, 0x9f);
    psg(0, 7, 0x9e);
    unsigned hi = 0, lo = 0;
    for (unsigned i = 1; i <= 2000; i++) {
        pce_psg_run(&m.psg, (uint64_t)i * 128u * STEP);
        if (left())
            hi++;
        else
            lo++;
    }
    CHECK(hi > 500);
    CHECK(lo > 500);
}

TEST(noise_register_only_on_five_and_six)
{
    reset();
    psg(0, 0, 3);
    psg(0, 7, 0x80);
    CHECK_EQ(m.psg.ch[3].noise_enable, 0);
    psg(0, 0, 5);
    psg(0, 7, 0x80);
    CHECK_EQ(m.psg.ch[5].noise_enable, 1);
}

TEST(lfo_mutes_channel_two)
{
    reset();
    psg(0, 1, 0xff);
    psg(0, 0, 1);
    psg(0, 5, 0xff);
    psg(0, 4, 0xdf);
    psg(0, 6, 0x1f);
    CHECK_EQ(left(), 31 * 2731 / 16);
    psg(0, 9, 0x01);
    CHECK_EQ(left(), 0);
}

TEST(one_second_makes_rate_frames)
{
    reset();
    square(0x80);
    uint64_t second = PCE_MASTER_HZ_NUM / PCE_MASTER_HZ_DEN;
    size_t total = 0;
    int16_t lo = 0, hi = 0;
    for (uint64_t now = 0; now < second; now += PCE_LINE_CLOCKS * 64u) {
        size_t n = pce_psg_take(&m.psg, now, out, 4096);
        for (size_t i = 0; i < n; i++) {
            if (out[2 * i] < lo)
                lo = out[2 * i];
            if (out[2 * i] > hi)
                hi = out[2 * i];
        }
        total += n;
    }
    total += pce_psg_take(&m.psg, second, out, 4096);
    CHECK(total >= 47999 && total <= 48000);
    CHECK(hi > 1000);
    CHECK(lo < -1000);
    CHECK_EQ(m.psg.dropped, 0);
}
