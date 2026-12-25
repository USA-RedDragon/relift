/**
 * @file video_test.c
 * @brief SAM Coupe screen modes 1-4 drawn from synthetic screen memory,
 * the CLUT and its 128 colours, the mode 3 CLUT bits in HMPR, the border
 * colour and screen off.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "sam.h"
#include "video.h"

#define STRIDE (RL_SAM_FRAME_W * 3u)
#define FRAME_LEN (STRIDE * RL_SAM_FRAME_H)

static uint8_t frame[FRAME_LEN];

static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static const uint8_t *px(unsigned x, unsigned y)
{
    return frame + (size_t)(y + RL_SAM_BORDER_Y) * STRIDE + (size_t)(x + RL_SAM_BORDER_X) * 3u;
}

static bool is_colour(const uint8_t *p, uint8_t colour)
{
    uint8_t c[3];
    rl_sam_colour(colour, c);
    return memcmp(p, c, 3) == 0;
}

static void set_clut(rl_sam *m)
{
    for (unsigned i = 0; i < 16; i++)
        rl_sam_out(m, (uint16_t)((i << 8) | 0xF8u), (uint8_t)(i * 8 + 1), 1);
}

static uint8_t *page_byte(rl_sam *m, unsigned page, uint32_t off)
{
    return &m->ram[(size_t)page * RL_SAM_PAGE + off];
}

TEST(clut_colours_from_seven_bits)
{
    uint8_t c[3];
    rl_sam_colour(0, c);
    CHECK(c[0] == 0 && c[1] == 0 && c[2] == 0);
    rl_sam_colour(127, c);
    CHECK(c[0] == 255 && c[1] == 255 && c[2] == 255);
    rl_sam_colour(0x20, c);
    CHECK(c[0] == (4 * 255 + 3) / 7 && c[1] == 0 && c[2] == 0);
    rl_sam_colour(0x02, c);
    CHECK(c[0] == (2 * 255 + 3) / 7 && c[1] == 0 && c[2] == 0);
    rl_sam_colour(0x40 | 0x04 | 0x20 | 0x01, c);
    CHECK(c[0] == (4 * 255 + 3) / 7 && c[1] == (6 * 255 + 3) / 7 && c[2] == (2 * 255 + 3) / 7);
    rl_sam_colour(0x40 | 0x04 | 0x20 | 0x01 | 0x08, c);
    CHECK(c[0] == (5 * 255 + 3) / 7 && c[1] == 255 && c[2] == (3 * 255 + 3) / 7);
    rl_sam_colour(0x10, c);
    CHECK(c[0] == 0 && c[1] == 0 && c[2] == (4 * 255 + 3) / 7);

    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    rl_sam_out(&m, 0x03F8, 0xB3, 1);
    CHECK_EQ(m.clut[3], 0x33);
    rl_sam_out(&m, 0xFFF8, 0x11, 2);
    CHECK_EQ(m.clut[15], 0x11);
    rl_sam_out(&m, 0x10F8, 0x22, 3);
    CHECK_EQ(m.clut[0], 0x22);
    rl_sam_free(&m);
}

TEST(mode4_sixteen_colours_and_page_wrap)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    set_clut(&m);
    rl_sam_out(&m, 0x00FC, 0x60 | 5, 2);
    for (unsigned y = 0; y < 192; y++)
        for (unsigned xb = 0; xb < 128; xb++)
            *page_byte(&m, 4 + (y * 128 + xb) / RL_SAM_PAGE, (y * 128 + xb) % RL_SAM_PAGE) =
                (uint8_t)((xb + y) * 0x11u + 1);
    *page_byte(&m, 4, 0) = 0x3C;
    *page_byte(&m, 5, 0x0000) = 0xE1;
    uint8_t idx[512];
    rl_sam_screen_line(&m, 0, idx);
    CHECK_EQ(idx[0], 3);
    CHECK_EQ(idx[1], 3);
    CHECK_EQ(idx[2], 12);
    CHECK_EQ(idx[3], 12);
    rl_sam_screen_line(&m, 128, idx);
    CHECK_EQ(idx[0], 14);
    CHECK_EQ(idx[2], 1);
    CHECK(rl_sam_render(&m, frame, STRIDE, sizeof frame));
    CHECK(is_colour(px(0, 0), 3 * 8 + 1));
    CHECK(is_colour(px(3, 0), 12 * 8 + 1));
    CHECK(is_colour(px(511, 191), (uint8_t)((((127 + 191) * 0x11 + 1) & 15) * 8 + 1)));
    uint32_t h = fnv(frame, sizeof frame);
    CHECK_EQ(h, 0xcc43ff1du);
    rl_sam_out(&m, 0x00FC, 0x60 | 4, 3);
    CHECK(rl_sam_render(&m, frame, STRIDE, sizeof frame));
    CHECK_EQ(fnv(frame, sizeof frame), h);
    CHECK(!rl_sam_render(&m, frame, STRIDE, sizeof frame - 1));
    rl_sam_free(&m);
}

TEST(mode3_four_colours_with_hmpr_clut_bits)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    set_clut(&m);
    rl_sam_out(&m, 0x00FC, 0x40 | 2, 2);
    *page_byte(&m, 2, 0) = 0x1B;
    *page_byte(&m, 2, 127) = 0xC0;
    *page_byte(&m, 2, 191 * 128) = 0x80;
    uint8_t idx[512];
    rl_sam_screen_line(&m, 0, idx);
    CHECK_EQ(idx[0], 0);
    CHECK_EQ(idx[1], 2);
    CHECK_EQ(idx[2], 1);
    CHECK_EQ(idx[3], 3);
    CHECK_EQ(idx[508], 3);
    CHECK_EQ(idx[509], 0);
    rl_sam_out(&m, 0x00FB, 0x20, 3);
    rl_sam_screen_line(&m, 0, idx);
    CHECK_EQ(idx[0], 4);
    CHECK_EQ(idx[3], 7);
    rl_sam_out(&m, 0x00FB, 0x60, 4);
    rl_sam_screen_line(&m, 191, idx);
    CHECK_EQ(idx[0], 13);
    CHECK_EQ(idx[1], 12);
    CHECK(rl_sam_render(&m, frame, STRIDE, sizeof frame));
    CHECK(is_colour(px(0, 191), 13 * 8 + 1));
    CHECK(is_colour(px(1, 191), 12 * 8 + 1));
    rl_sam_free(&m);
}

TEST(mode1_spectrum_layout)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    set_clut(&m);
    rl_sam_out(&m, 0x00FC, 0x00 | 3, 2);
    *page_byte(&m, 3, 0x0000) = 0x80;
    *page_byte(&m, 3, 0x1800) = 0x0A;
    unsigned y = 75, cx = 7;
    uint32_t pix = ((y & 0xC0u) << 5) | ((y & 7u) << 8) | ((y & 0x38u) << 2) | cx;
    CHECK_EQ(pix, 0x0B27u);
    *page_byte(&m, 3, pix) = 0x01;
    *page_byte(&m, 3, 0x1800 + (y / 8) * 32 + cx) = 0x40 | (5 << 3) | 6;
    uint8_t idx[512];
    rl_sam_screen_line(&m, 0, idx);
    CHECK_EQ(idx[0], 2);
    CHECK_EQ(idx[1], 2);
    CHECK_EQ(idx[2], 1);
    rl_sam_screen_line(&m, 7, idx);
    CHECK_EQ(idx[0], 1);
    rl_sam_screen_line(&m, y, idx);
    CHECK_EQ(idx[cx * 16 + 14], 14);
    CHECK_EQ(idx[cx * 16 + 15], 14);
    CHECK_EQ(idx[cx * 16 + 13], 13);
    CHECK(rl_sam_render(&m, frame, STRIDE, sizeof frame));
    CHECK(is_colour(px(cx * 16 + 15, y), 14 * 8 + 1));
    CHECK(is_colour(px(0, 0), 2 * 8 + 1));
    rl_sam_free(&m);
}

TEST(mode2_attribute_per_line)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    set_clut(&m);
    rl_sam_out(&m, 0x00FC, 0x20 | 9, 2);
    *page_byte(&m, 9, 5 * 32 + 2) = 0xF0;
    *page_byte(&m, 9, 0x2000 + 5 * 32 + 2) = (3 << 3) | 4;
    *page_byte(&m, 9, 0x2000 + 6 * 32 + 2) = (1 << 3) | 2;
    uint8_t idx[512];
    rl_sam_screen_line(&m, 5, idx);
    CHECK_EQ(idx[32], 4);
    CHECK_EQ(idx[39], 4);
    CHECK_EQ(idx[40], 3);
    rl_sam_screen_line(&m, 6, idx);
    CHECK_EQ(idx[32], 1);
    rl_sam_free(&m);
}

TEST(border_colour_and_screen_off)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x40000, 0));
    set_clut(&m);
    rl_sam_out(&m, 0x00FE, 0x20 | 0x05, 2);
    CHECK_EQ(rl_sam_border_index(&m), 13);
    rl_sam_out(&m, 0x00FC, 0x60, 3);
    memset(m.ram, 0x77, 0x6000);
    CHECK(rl_sam_render(&m, frame, STRIDE, sizeof frame));
    CHECK(is_colour(frame, 13 * 8 + 1));
    CHECK(is_colour(frame + (size_t)(RL_SAM_FRAME_H - 1) * STRIDE + (RL_SAM_FRAME_W - 1) * 3u, 13 * 8 + 1));
    CHECK(is_colour(px(0, 0) - 3, 13 * 8 + 1));
    CHECK(is_colour(px(0, 0), 7 * 8 + 1));
    rl_sam_out(&m, 0x00FE, RL_SAM_BORDER_SOFF | 0x20 | 0x05, 4);
    CHECK(rl_sam_render(&m, frame, STRIDE, sizeof frame));
    CHECK(is_colour(px(0, 0), 0));
    CHECK(is_colour(px(200, 100), 0));
    CHECK(is_colour(frame, 0));
    rl_sam_out(&m, 0x00FC, 0x00, 5);
    CHECK(rl_sam_render(&m, frame, STRIDE, sizeof frame));
    CHECK(!is_colour(px(0, 0), 0));
    rl_sam_free(&m);
}
