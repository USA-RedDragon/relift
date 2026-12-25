/**
 * @file video_test.c
 * @brief TRS-80 video from synthetic video RAM: relift's font in 64x16
 * on the Model I, 2x3 block graphics, 32-character mode, a user character
 * generator with lowered descenders, Model 4 80x24 with inverse video and
 * the CRTC start address, and the III/4 alternate set.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "trs80.h"
#include "video.h"

static uint8_t frame[640 * 240 * 3];

static bool px(unsigned w, unsigned x, unsigned y) { return frame[((size_t)y * w + x) * 3] != 0; }

static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static unsigned lit(unsigned w, unsigned x0, unsigned y0, unsigned cw, unsigned ch)
{
    unsigned n = 0;
    for (unsigned y = y0; y < y0 + ch; y++)
        for (unsigned x = x0; x < x0 + cw; x++)
            n += px(w, x, y);
    return n;
}

static void blank(rl_trs80 *m) { memset(m->vram, 0x20, sizeof m->vram); }

static unsigned font_bits(uint8_t c)
{
    unsigned n = 0;
    for (unsigned r = 0; r < RL_TRS80_FONT_ROWS; r++)
        for (unsigned b = 0; b < 5; b++)
            n += (rl_trs80_font[c - 0x20][r] >> b) & 1u;
    return n;
}

TEST(model1_64x16_text_in_relift_font)
{
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    blank(&m);
    const char *s = "HELLO, relift 0123";
    for (size_t i = 0; s[i]; i++)
        rl_trs80_write(&m, (uint16_t)(0x3C00 + i), (uint8_t)s[i], 1);
    rl_trs80_write(&m, 0x3C00 + 64 * 15 + 63, 'Z', 1);
    unsigned w, h;
    rl_trs80_screen_size(&m, &w, &h);
    CHECK_EQ(w, 384u);
    CHECK_EQ(h, 192u);
    CHECK(!rl_trs80_render(&m, frame, w * 3, 100));
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    for (unsigned x = 0; x < 6; x++)
        CHECK(!px(w, x, 0));
    CHECK(px(w, 0, 1));
    CHECK(!px(w, 1, 1));
    CHECK(px(w, 4, 1));
    CHECK(!px(w, 5, 1));
    CHECK(px(w, 1, 4));
    CHECK(px(w, 3, 4));
    CHECK_EQ(lit(w, 0, 0, 6, 12), font_bits('H'));
    CHECK_EQ(lit(w, 6 * 5, 0, 6, 12), font_bits(','));
    CHECK_EQ(lit(w, 6 * 7, 0, 6, 12), font_bits('r'));
    CHECK_EQ(lit(w, 63 * 6, 15 * 12, 6, 12), font_bits('Z'));
    CHECK(px(w, 63 * 6, 15 * 12 + 1));
    CHECK(px(w, 63 * 6 + 4, 15 * 12 + 1));
    CHECK_EQ(lit(w, 6 * 20, 0, 6, 12), 0u);
    uint32_t before = fnv(frame, (size_t)w * h * 3);
    rl_trs80_write(&m, 0x3C00, 0x08, 2);
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK_EQ(fnv(frame, (size_t)w * h * 3), before);
    rl_trs80_write(&m, 0x3C00, 'I', 3);
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK(fnv(frame, (size_t)w * h * 3) != before);
    CHECK_EQ(lit(w, 0, 0, 6, 12), font_bits('I'));
    rl_trs80_free(&m);
}

TEST(model1_block_graphics_2x3)
{
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    blank(&m);
    rl_trs80_write(&m, 0x3C00, 0x81, 1);
    rl_trs80_write(&m, 0x3C01, 0xBF, 1);
    rl_trs80_write(&m, 0x3C02, 0xA4, 1);
    unsigned w = 384;
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK_EQ(lit(w, 0, 0, 3, 4), 12u);
    CHECK_EQ(lit(w, 3, 0, 3, 4), 0u);
    CHECK_EQ(lit(w, 0, 4, 6, 8), 0u);
    CHECK_EQ(lit(w, 6, 0, 6, 12), 72u);
    CHECK_EQ(lit(w, 12, 0, 6, 4), 0u);
    CHECK_EQ(lit(w, 12, 4, 3, 4), 12u);
    CHECK_EQ(lit(w, 15, 4, 3, 4), 0u);
    CHECK_EQ(lit(w, 12, 8, 3, 4), 0u);
    CHECK_EQ(lit(w, 15, 8, 3, 4), 12u);
    rl_trs80_free(&m);
}

TEST(model1_32_character_mode_doubles_even_cells)
{
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    blank(&m);
    rl_trs80_write(&m, 0x3C00, 'H', 1);
    rl_trs80_write(&m, 0x3C01, 0xBF, 1);
    rl_trs80_write(&m, 0x3C02, 0xBF, 1);
    rl_trs80_out(&m, 0xFF, 0x08, 2);
    CHECK_EQ(rl_trs80_in(&m, 0xFF, 3) & 0x40, 0);
    unsigned w = 384;
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK(px(w, 0, 1));
    CHECK(px(w, 1, 1));
    CHECK(!px(w, 2, 1));
    CHECK(px(w, 8, 1));
    CHECK(px(w, 9, 1));
    CHECK(!px(w, 10, 1));
    CHECK_EQ(lit(w, 0, 0, 12, 12), 2 * font_bits('H'));
    CHECK_EQ(lit(w, 12, 0, 12, 12), 144u);
    CHECK_EQ(lit(w, 24, 0, 12, 12), 0u);
    rl_trs80_free(&m);
}

TEST(model1_user_chargen_lowers_descenders)
{
    static uint8_t cg[1024];
    memset(cg, 0, sizeof cg);
    cg[('A' << 3) | 0] = 0x21;
    cg[('g' << 3) | 0] = 0x3F;
    cg[('@' << 3) | 1] = 0x01;
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, cg, sizeof cg, 0x4000));
    blank(&m);
    rl_trs80_write(&m, 0x3C00, 'A', 1);
    rl_trs80_write(&m, 0x3C01, 'g', 1);
    rl_trs80_write(&m, 0x3C02, 0x00, 1);
    unsigned w = 384;
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK(px(w, 0, 0));
    CHECK(px(w, 5, 0));
    CHECK_EQ(lit(w, 0, 0, 6, 12), 2u);
    CHECK_EQ(lit(w, 6, 0, 6, 2), 0u);
    CHECK_EQ(lit(w, 6, 2, 6, 1), 6u);
    CHECK(px(w, 17, 1));
    rl_trs80_free(&m);
}

TEST(model4_80x24_inverse_and_start_address)
{
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL4, NULL, 0, NULL, 0, 0x10000));
    blank(&m);
    unsigned w, h;
    rl_trs80_screen_size(&m, &w, &h);
    CHECK_EQ(w, 512u);
    CHECK_EQ(h, 192u);
    rl_trs80_out(&m, 0x84, 0x06, 1);
    rl_trs80_screen_size(&m, &w, &h);
    CHECK_EQ(w, 640u);
    CHECK_EQ(h, 240u);
    rl_trs80_write(&m, 0xF800 + 80, 'H', 2);
    rl_trs80_write(&m, 0xF800 + 81, 'H' | 0x80, 2);
    rl_trs80_write(&m, 0xF800 + 80 * 23 + 79, 0x83, 2);
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK(!px(w, 0, 10));
    CHECK(px(w, 1, 10));
    CHECK(px(w, 5, 10));
    CHECK(!px(w, 6, 10));
    CHECK_EQ(lit(w, 0, 10, 8, 10), font_bits('H'));
    CHECK_EQ(lit(w, 8, 10, 8, 10), font_bits('H'));
    CHECK_EQ(lit(w, 79 * 8, 23 * 10, 8, 4), 32u);
    CHECK_EQ(lit(w, 79 * 8, 23 * 10 + 4, 8, 6), 0u);
    uint32_t plain = fnv(frame, (size_t)w * h * 3);
    rl_trs80_out(&m, 0x84, 0x0E, 3);
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK(fnv(frame, (size_t)w * h * 3) != plain);
    CHECK(px(w, 8, 10));
    CHECK(!px(w, 9, 10));
    CHECK(!px(w, 13, 10));
    CHECK(px(w, 14, 10));
    CHECK_EQ(lit(w, 8, 10, 8, 10), 80u - font_bits('H'));
    CHECK_EQ(lit(w, 79 * 8, 23 * 10, 8, 10), 80u - font_bits('C'));
    rl_trs80_out(&m, 0x88, 12, 4);
    rl_trs80_out(&m, 0x89, 0x00, 4);
    rl_trs80_out(&m, 0x88, 13, 4);
    rl_trs80_out(&m, 0x89, 80, 4);
    CHECK_EQ(m.start_address, 80u);
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK_EQ(lit(w, 0, 0, 8, 10), font_bits('H'));
    rl_trs80_out(&m, 0x84, 0x0F, 5);
    rl_trs80_screen_size(&m, &w, &h);
    CHECK_EQ(w, 640u);
    rl_trs80_free(&m);
}

TEST(model3_wide_blocks_and_alternate_set)
{
    static uint8_t cg[2048];
    memset(cg, 0, sizeof cg);
    cg[(0xC1 << 3) | 0] = 0xF0;
    cg[(0x81 << 3) | 0] = 0x0F;
    cg[('A' << 3) | 0] = 0x81;
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL3, NULL, 0, cg, sizeof cg, 0xC000));
    rl_trs80_write(&m, 0x3C00, 0xC1, 1);
    rl_trs80_write(&m, 0x3C01, 'A', 1);
    rl_trs80_write(&m, 0x3C02, 0x81, 1);
    unsigned w = 512;
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK_EQ(lit(w, 0, 0, 4, 1), 4u);
    CHECK_EQ(lit(w, 4, 0, 4, 1), 0u);
    CHECK(px(w, 8, 0));
    CHECK(px(w, 15, 0));
    CHECK_EQ(lit(w, 16, 0, 4, 4), 16u);
    CHECK_EQ(lit(w, 20, 0, 4, 4), 0u);
    rl_trs80_out(&m, 0xEC, 0x08, 2);
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK_EQ(lit(w, 0, 0, 4, 1), 0u);
    CHECK_EQ(lit(w, 4, 0, 4, 1), 4u);
    rl_trs80_out(&m, 0xEC, 0x04, 3);
    CHECK(rl_trs80_render(&m, frame, w * 3, sizeof frame));
    CHECK_EQ(lit(w, 0, 0, 8, 1), 8u);
    CHECK_EQ(lit(w, 16, 0, 16, 4), 32u);
    rl_trs80_free(&m);
}
