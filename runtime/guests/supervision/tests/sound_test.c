/**
 * @file sound_test.c
 * @brief The Supervision sound unit at the DAC level: the square channels'
 * period, duty, volume, length and side, the noise LFSR's sequence and
 * period, the audio DMA's nibble order, rate, end and IRQ, the mix's clip,
 * and the host resampling.
 */
#include "machine.h"
#include "runner.h"

#include <string.h>

static sv_sound s;
static uint8_t sample_mem[0x10000];

static uint8_t fetch(void *opaque, uint16_t addr, uint8_t bank)
{
    (void)opaque;
    return (uint8_t)(sample_mem[addr] ^ (addr >= 0x8000u && addr < 0xC000u ? bank : 0u));
}

static void lr(uint64_t at, uint8_t *l, uint8_t *r) { sv_sound_level(&s, at, l, r); }

static uint8_t right_at(uint64_t at)
{
    uint8_t l, r;
    lr(at, &l, &r);
    return r;
}

static uint8_t left_at(uint64_t at)
{
    uint8_t l, r;
    lr(at, &l, &r);
    return l;
}

TEST(sv_square_period_duty_volume)
{
    sv_sound_init(&s, 44100, fetch, NULL);
    sv_sound_write(&s, 0, 0x2010, 99);
    sv_sound_write(&s, 0, 0x2011, 0);
    sv_sound_write(&s, 0, 0x2012, 0x40 | 0x20 | 9);
    CHECK_EQ(sv_square_period(&s.sq[0]), 3200u);
    CHECK_EQ(right_at(0), 9);
    CHECK_EQ(right_at(1599), 9);
    CHECK_EQ(right_at(1600), 0);
    CHECK_EQ(right_at(3199), 0);
    CHECK_EQ(right_at(3200), 9);
    CHECK_EQ(left_at(10), 0);
    for (uint8_t d = 0; d < 4; d++) {
        static const uint32_t high[4] = {400, 800, 1600, 2400};
        sv_sound_write(&s, 10000, 0x2012, (uint8_t)(0x40 | d << 4 | 15));
        sv_sound_write(&s, 10000, 0x2010, 99);
        uint32_t n = 0;
        for (uint32_t c = 0; c < 3200; c++)
            n += right_at(10000 + 3200 * (uint64_t)d + c) != 0;
        CHECK_EQ(n, high[d]);
    }
    sv_sound_write(&s, 30000, 0x2016, 0x40 | 0x20 | 4);
    sv_sound_write(&s, 30000, 0x2015, 0x07);
    sv_sound_write(&s, 30000, 0x2014, 0xFF);
    CHECK_EQ(sv_square_period(&s.sq[1]), 65536u);
    CHECK_EQ(left_at(30000 + 32767), 4);
    CHECK_EQ(left_at(30000 + 32768), 0);
    printf("    F=99: %u Hz; F=2047: %.4f Hz\n", SV_CLOCK_HZ / 3200u, 4e6 / 65536.0);
}

TEST(sv_square_length_counts_prescaler_expiries)
{
    sv_sound_init(&s, 44100, fetch, NULL);
    sv_sound_write(&s, 0, 0x2010, 0);
    sv_sound_write(&s, 0, 0x2012, 0x20 | 5);
    CHECK_EQ(right_at(1), 0);
    sv_sound_write(&s, 1000, 0x2013, 10);
    CHECK_EQ(right_at(1000), 5);
    CHECK_EQ(right_at(65536u * 12u - 32u), 5);
    CHECK_EQ(right_at(65536u * 12u), 0);
    sv_sound_write(&s, 65536u * 20u, 0x2013, 0);
    CHECK_EQ(right_at(65536u * 21u - 32u), 5);
    CHECK_EQ(right_at(65536u * 21u), 0);
    sv_sound_write(&s, 65536u * 30u, 0x2012, 0x40 | 0x20 | 5);
    CHECK_EQ(right_at(65536u * 40u), 5);
}

TEST(sv_noise_lfsr_sequences)
{
    uint16_t x = 0x7FFF;
    uint32_t n = 0;
    do {
        x = sv_lfsr_step(x, true);
        n++;
    } while (x != 0x7FFF && n < 70000);
    CHECK_EQ(n, 32767u);
    x = 0x7F;
    n = 0;
    do {
        x = sv_lfsr_step(x, false);
        n++;
    } while (x != 0x7F && n < 1000);
    CHECK_EQ(n, 127u);
    CHECK_EQ(sv_lfsr_step(0x7FFF, true), 0x7FFE);
    CHECK_EQ(sv_lfsr_step(0x4000, true), 0x0001);
    CHECK_EQ(sv_noise_divisor(0), 8u);
    CHECK_EQ(sv_noise_divisor(1), 32u);
    CHECK_EQ(sv_noise_divisor(13), 131072u);
    CHECK_EQ(sv_noise_divisor(14), 65536u);
    CHECK_EQ(sv_noise_divisor(15), 131072u);
}

TEST(sv_noise_channel_steps_at_its_divisor)
{
    sv_sound_init(&s, 44100, fetch, NULL);
    sv_sound_write(&s, 0, 0x2028, 0x10 | 7);
    sv_sound_write(&s, 0, 0x202A, 0x10 | 0x0C | 0x02 | 0x01);
    uint16_t ref = 0x7FFF;
    for (uint32_t k = 0; k < 200; k++) {
        uint64_t at = 32u * k + 31u;
        uint8_t want = ref >> 14 & 1u ? 7u : 0u;
        CHECK_EQ(left_at(at), want);
        CHECK_EQ(right_at(at), want);
        ref = sv_lfsr_step(ref, true);
    }
    sv_sound_write(&s, 64000, 0x202A, 0x10 | 0x08 | 0x02);
    CHECK_EQ(s.lfsr, 0x7F);
    CHECK_EQ(right_at(64000), 0);
    sv_sound_write(&s, 64000, 0x202A, 0x10 | 0x08 | 0x01);
    CHECK_EQ(left_at(64001), 0);
    sv_sound_write(&s, 64010, 0x2029, 0);
    CHECK_EQ(left_at(64040), 7);
    CHECK_EQ(left_at(2u * 65536u), 0);
}

TEST(sv_audio_dma_nibbles_rate_end_and_irq)
{
    sv_sound_init(&s, 44100, fetch, NULL);
    for (int i = 0; i < 16; i++)
        sample_mem[0x9000 + i] = (uint8_t)(0x10 * (i & 15) + (15 - (i & 15)));
    sv_sound_write(&s, 0, 0x2018, 0x00);
    sv_sound_write(&s, 0, 0x2019, 0x90);
    sv_sound_write(&s, 0, 0x201A, 1);
    sv_sound_write(&s, 0, 0x201B, 0x0C | 1 | (2 << 4));
    sv_sound_write(&s, 100, 0x201C, 0x80);
    CHECK_EQ(sv_sound_dma_end(&s), 100u + 33u * 512u);
    CHECK_EQ(left_at(100 + 511), 0);
    for (uint32_t i = 0; i < 16; i++) {
        uint8_t b = (uint8_t)(sample_mem[0x9000 + i] ^ 2);
        CHECK_EQ(left_at(100 + (2 * i + 1) * 512), b >> 4);
        CHECK_EQ(right_at(100 + (2 * i + 2) * 512 - 1), b >> 4);
        CHECK_EQ(left_at(100 + (2 * i + 2) * 512), b & 15);
    }
    sv_sound_dma_update(&s, 100 + 33 * 512 - 1);
    CHECK(!s.dma_irq);
    sv_sound_dma_update(&s, 100 + 33 * 512);
    CHECK(s.dma_irq);
    CHECK_EQ(s.dma_lo, 0x10);
    CHECK_EQ(s.dma_hi, 0x90);
    CHECK_EQ(s.dma_len, 0);
    sv_sound_write(&s, 40000, 0x201C, 0x80);
    CHECK_EQ(sv_sound_dma_end(&s), 40000u + 8193u * 512u);
}

TEST(sv_mix_adds_and_clips_at_15)
{
    sv_sound_init(&s, 44100, fetch, NULL);
    sv_sound_write(&s, 0, 0x2012, 0x40 | 0x30 | 12);
    sv_sound_write(&s, 0, 0x2028, 9);
    sv_sound_write(&s, 0, 0x202A, 0x10 | 0x04 | 0x02 | 0x01);
    CHECK_EQ(right_at(0), 15);
    CHECK_EQ(left_at(0), 0);
}

TEST(sv_sound_resamples_to_the_host_rate)
{
    sv_sound_init(&s, 40000, fetch, NULL);
    sv_sound_write(&s, 0, 0x2010, 99);
    sv_sound_write(&s, 0, 0x2012, 0x40 | 0x20 | 15);
    int16_t out[2 * 64];
    size_t n = sv_sound_take(&s, 6400, out, 64);
    CHECK_EQ(n, 64u);
    for (size_t k = 0; k < 64; k++) {
        int16_t want = (k * 100u) % 3200u < 1600u ? (int16_t)(15 * SV_SOUND_SCALE) : 0;
        CHECK_EQ(out[2 * k + 1], want);
        CHECK_EQ(out[2 * k], 0);
    }
}
