/**
 * @file test_zelda.c
 * @brief Zelda DSP command lists and frame writeback through the mailbox.
 */
#include "runner.h"
#include "gc_int.h"

#include <string.h>

static void word(uint8_t *p, unsigned i, uint16_t v)
{
    p[2 * i] = (uint8_t)(v >> 8);
    p[2 * i + 1] = (uint8_t)v;
}

static int16_t sample(const uint8_t *p, unsigned i)
{
    return (int16_t)(p[2 * i] << 8 | p[2 * i + 1]);
}

static void start(rl_gc *m, unsigned frames)
{
    const uint32_t mail[] = {0x81000001, 0x80002000, 0x80003000, 0x80004000, 0x80005000,
                             0x82001000 | (frames << 16), 0x80006000, 0x80007000};
    m->dsp_hash = 0x42f64ac4;
    for (unsigned i = 0; i < sizeof mail / sizeof *mail; i++)
        rl_gc_dsp_mail(m, mail[i]);
}

TEST(gc_zelda_clock_advances_planar_output)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *p = m->mem1 + 0x2000;
    word(p, 0, 1);
    word(p, 6, 1);
    word(p, 0x33, 0x4000);
    word(p, 8, 0xd00);
    word(p, 9, 0x4000);
    word(p, 10, 0x4000);
    memset(m->mem1 + 0x7000, 0x55, 320);
    start(m, 2);
    CHECK_EQ(sample(m->mem1 + 0x7000, 0), 0x5555);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 79), 4096);
    CHECK_EQ(sample(m->mem1 + 0x7000, 79), 0);
    CHECK_EQ(sample(m->mem1 + 0x7000, 80), 0x5555);
    word(p, 0x33, 0xc000);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 79), 4096);
    CHECK_EQ(sample(m->mem1 + 0x6000, 80), -4096);
    CHECK_EQ(sample(m->mem1 + 0x7000, 159), 0);
    rl_gc_destroy(m);
}
/* Use a half-scale impulse in every interpolation phase. With a 1.0 ratio
 * the four history words precede the first sample in ARAM. */
static uint8_t *source(rl_gc *m, unsigned codec)
{
    uint8_t *p = m->mem1 + 0x2000;
    word(p, 0, 1);
    word(p, 2, 0x1000);
    word(p, 4, 1);
    word(p, 8, 0xd00);
    word(p, 9, 0x4000);
    word(p, 10, 0x4000);
    word(p, 0x80, (uint16_t)codec);
    word(p, 0x8b, 128);
    for (unsigned i = 0; i < 64; i++)
        word(m->mem1 + 0x3000, i * 4, 0x4000);
    return p;
}

TEST(gc_zelda_afc_history_fractional_phase_and_cache)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *p = source(m, 9);
    word(p, 2, 0x810);
    for (unsigned i = 0; i < 8; i++) {
        m->aram[i * 9] = 0xa0;
        memset(m->aram + i * 9 + 1, 0x1e, 8);
    }
    start(m, 2);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 7), 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 8), 128);
    CHECK_EQ(sample(m->mem1 + 0x6000, 10), -256);
    CHECK_EQ(sample(p, 4), 0);
    CHECK_EQ(sample(p, 0x30), 0x500);
    CHECK_EQ(sample(p, 0x32), 8);
    CHECK_EQ(sample(p, 0x39), 27);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(p, 0x30), 0xa00);
    CHECK_EQ(sample(p, 0x32), 0);
    CHECK_EQ(sample(p, 0x39), 45);
    rl_gc_destroy(m);
}
