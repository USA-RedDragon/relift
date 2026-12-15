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
TEST(gc_zelda_pcm8_loop_and_pcm16_end)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *p = source(m, 8);
    m->aram[0] = 0xf0;
    m->aram[1] = 0x20;
    m->aram[2] = 0x30;
    word(p, 0x81, 1);
    word(p, 0x89, 1);
    word(p, 0x8b, 3);
    start(m, 2);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 4), -512);
    CHECK_EQ(sample(m->mem1 + 0x6000, 5), 1024);
    CHECK_EQ(sample(m->mem1 + 0x6000, 6), 1536);
    CHECK_EQ(sample(m->mem1 + 0x6000, 7), 1024);
    CHECK_EQ(sample(p, 0x39), 2);
    word(p, 4, 1);
    word(p, 0x35, 0);
    word(p, 0x80, 16);
    word(p, 0x81, 0);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 84), -508);
    CHECK_EQ(sample(m->mem1 + 0x6000, 85), 1536);
    CHECK_EQ(sample(m->mem1 + 0x6000, 87), 0);
    CHECK_EQ(sample(p, 1), 1);
    rl_gc_destroy(m);
}
TEST(gc_zelda_square_and_release_ramp)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *p = source(m, 0);
    word(p, 0x85, 1);
    start(m, 1);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 0), 4096);
    CHECK(sample(m->mem1 + 0x6000, 16) < 0);
    CHECK_EQ(sample(p, 9), 0x2000);
    CHECK_EQ(sample(p, 10), 0x2000);
    rl_gc_destroy(m);
}
TEST(gc_zelda_filter_history)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *p = source(m, 0);
    word(p, 6, 1);
    word(p, 0x33, 8192);
    word(p, 0xa8, 64);
    word(p, 0x84, 32);
    word(p, 0xa4, 16384);
    start(m, 1);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(p, 0x68), 4096);
    CHECK_EQ(sample(p, 0x69), 8192);
    CHECK_EQ(sample(p, 0x54), 4096);
    CHECK_EQ(sample(p, 0x56), 2048);
    CHECK_EQ(sample(m->mem1 + 0x6000, 0), 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 1), 512);
    rl_gc_destroy(m);
}
TEST(gc_zelda_reverb_ring_wrap_and_eight_sample_history)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *r = m->mem1 + 0x5000;
    word(r, 0, 1);
    word(r, 1, 1);
    word(r, 3, 0x8000);
    word(r, 4, 0xd60);
    word(r, 5, 0x4000);
    word(r, 8, 0x4000);
    word(m->mem1 + 0x8000, 0, 8000);
    word(m->mem1 + 0x8000, 72, 4000);
    start(m, 2);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x7000, 8), 2000);
    CHECK_EQ(sample(m->mem1 + 0x8000, 8), 4000);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x7000, 80), 1000);
    CHECK_EQ(sample(m->mem1 + 0x7000, 96), 1000);
    rl_gc_destroy(m);
}
TEST(gc_zelda_prefetches_next_return_before_sync)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *r = m->mem1 + 0x5000;
    word(r, 0, 2);
    word(r, 1, 2);
    word(r, 3, 0x8000);
    word(r, 4, 0xd60);
    word(r, 5, 0x4000);
    word(m->mem1 + 0x8000, 80, 8000);
    start(m, 2);
    rl_gc_dsp_mail(m, 0);
    word(r, 0, 0);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(m->mem1 + 0x7000, 88), 4000);
    rl_gc_destroy(m);
}
static uint32_t receive_mail(rl_gc *m)
{
    uint32_t hi = rl_gc_read(m, 0xcc005004, 2);
    return hi << 16 | rl_gc_read(m, 0xcc005006, 2);
}

static void upload(rl_gc *m, const uint8_t *id)
{
    memcpy(m->mem1 + 0x1000, id, 11);
    const uint32_t upload_words[] = {0x80f3a001, 0x1000, 0x80f3a002, 11, 0x80f3d001, 0};
    for (unsigned i = 0; i < sizeof upload_words / sizeof *upload_words; i++)
        rl_gc_dsp_mail(m, upload_words[i]);
}

TEST(gc_zelda_group_masks_and_reply_queue)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    /* Generated Ector preimage, not an executable DSP program. */
    const uint8_t id[] = {0, 2, 0, 6, 4, 1, 0, 0, 3, 5, 0};
    upload(m, id);
    CHECK_EQ(m->dsp_hash, 0x86840740);
    CHECK_EQ(receive_mail(m), 0xdcd10000);
    CHECK_EQ(receive_mail(m), 0xf3551111);
    uint8_t *p = source(m, 0);
    memcpy(p + 16 * 384, p, 384);
    const uint32_t setup[] = {5, 0x81000011, 0x2000, 0x3000, 0x4000, 0x5000};
    for (unsigned i = 0; i < sizeof setup / sizeof *setup; i++)
        rl_gc_dsp_mail(m, setup[i]);
    CHECK_EQ(receive_mail(m), 0xdcd10004);
    CHECK_EQ(receive_mail(m), 0xf3558100);
    rl_gc_dsp_mail(m, 3);
    rl_gc_dsp_mail(m, 0x82011000);
    rl_gc_dsp_mail(m, 0x6000);
    rl_gc_dsp_mail(m, 0x7000);
    rl_gc_dsp_mail(m, 0);
    rl_gc_dsp_mail(m, 0x8000);
    CHECK_EQ(sample(p, 4), 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 0), 0);
    CHECK(!m->dsp_mail);
    rl_gc_dsp_mail(m, 0);
    rl_gc_dsp_mail(m, 0x10000);
    CHECK_EQ(sample(p + 16 * 384, 4), 1);
    CHECK_EQ(sample(m->mem1 + 0x6000, 0), 4096);
    CHECK_EQ(receive_mail(m), 0xdcd10004);
    CHECK_EQ(receive_mail(m), 0xf355ff00);
    CHECK_EQ(receive_mail(m), 0xdcd10005);
    rl_gc_dsp_mail(m, 1);
    rl_gc_dsp_mail(m, 0x80000000);
    CHECK(!m->dsp_mail);
    rl_gc_dsp_mail(m, 0xcdd10003);
    CHECK_EQ(receive_mail(m), 0xdcd10004);
    CHECK_EQ(receive_mail(m), 0xf3558000);
    rl_gc_destroy(m);
}
TEST(gc_zelda_whole_frame_spatial_mix)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    const uint8_t id[] = {1, 1, 2, 6, 6, 4, 6, 6, 0, 1, 2};
    upload(m, id);
    CHECK_EQ(receive_mail(m), 0xdcd10000);
    CHECK_EQ(receive_mail(m), 0xf3551111);
    uint8_t *p = source(m, 0);
    word(p, 0x2c, 1);
    word(p, 0x2a, 0x4000);
    word(p, 0x2b, 0x2000);
    word(m->mem1 + 0x3400, 127, 0x4000);
    const uint32_t setup[] = {5, 0x81000001, 0x2000, 0x3000, 0x4000, 0x5000};
    for (unsigned i = 0; i < sizeof setup / sizeof *setup; i++)
        rl_gc_dsp_mail(m, setup[i]);
    CHECK_EQ(receive_mail(m), 0xdcd10004);
    CHECK_EQ(receive_mail(m), 0xf3558100);
    const uint32_t begin[] = {3, 0x82011000, 0x6000, 0x7000, 0, 0x80000000};
    for (unsigned i = 0; i < sizeof begin / sizeof *begin; i++)
        rl_gc_dsp_mail(m, begin[i]);
    CHECK_EQ(sample(p, 4), 1);
    CHECK(!m->dsp_mail);
    rl_gc_dsp_mail(m, 0);
    CHECK_EQ(sample(p, 4), 0);
    CHECK_EQ(sample(m->mem1 + 0x6000, 0), 256);
    CHECK_EQ(sample(m->mem1 + 0x7000, 0), 0);
    CHECK_EQ(sample(p, 0x2a), 0x2000);
    CHECK_EQ(receive_mail(m), 0xdcd10004);
    CHECK_EQ(receive_mail(m), 0xf355ff00);
    CHECK_EQ(receive_mail(m), 0xdcd10005);
    rl_gc_destroy(m);
}
TEST(gc_zelda_compact_voice_and_explicit_step)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    const uint8_t id[] = {0, 0, 4, 4, 5, 4, 4, 2, 0, 0, 7};
    upload(m, id);
    CHECK_EQ(receive_mail(m), 0x88881111);
    uint8_t *p = m->mem1 + 0x2000 + 0x100;
    word(p, 0, 1);
    word(p, 6, 1);
    word(p, 8, 0xd00);
    word(p, 9, 0x1000);
    word(p, 10, 0x4000);
    word(p, 0x1b, 0x4000);
    word(p, 0x40, 0x1234);
    const uint32_t cmd[] = {0x81000002, 0x2000, 0x3000, 0x4000, 0x5000,
                            0x82011000, 0x6000, 0x7000, 0};
    for (unsigned i = 0; i < sizeof cmd / sizeof *cmd; i++)
        rl_gc_dsp_mail(m, cmd[i]);
    CHECK_EQ(sample(m->mem1 + 0x6000, 0), 4096);
    CHECK_EQ(sample(p, 10), 0x4fff);
    CHECK_EQ(sample(p, 0x40), 0x1234);
    rl_gc_destroy(m);
}
