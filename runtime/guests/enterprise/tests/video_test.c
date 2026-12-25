/**
 * @file video_test.c
 * @brief Nick from synthetic line parameter tables and video RAM: the
 * table walk (scanline counts, reload, forced reload through LPH, VINT),
 * VSYNC rows, margins and border, every video mode in its colour modes,
 * the palette, FIXBIAS, MSBALT/LSBALT, ALTIND0/ALTIND1, VRES, and the
 * RGB888 frame.
 */
#include <stdlib.h>
#include <string.h>

#include "ep.h"
#include "runner.h"

#define W RL_NICK_FRAME_W

static uint8_t *vram(rl_ep *m)
{
    return m->ram + m->ram_size - 0x10000u;
}

static void lpb(uint8_t *v, uint16_t at, unsigned lines, uint8_t mb, uint8_t lm, uint8_t rm, uint16_t ld1,
                uint16_t ld2, const uint8_t col[8])
{
    v[at] = (uint8_t)(256u - lines);
    v[at + 1] = mb;
    v[at + 2] = lm;
    v[at + 3] = rm;
    v[at + 4] = (uint8_t)ld1;
    v[at + 5] = (uint8_t)(ld1 >> 8);
    v[at + 6] = (uint8_t)ld2;
    v[at + 7] = (uint8_t)(ld2 >> 8);
    for (unsigned i = 0; i < 8; i++)
        v[at + 8 + i] = col ? col[i] : 0;
}

static const uint8_t pal[8] = {0x00, 0xFF, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20};

static void table(rl_ep *m, unsigned lines, uint8_t mb, uint8_t lm, uint8_t rm, uint16_t ld1, uint16_t ld2)
{
    uint8_t *v = vram(m);
    lpb(v, 0x0000, 1, 0x00, 0x3F, 0x00, 0, 0, NULL);
    lpb(v, 0x0010, lines, mb, lm, rm, ld1, ld2, pal);
    lpb(v, 0x0020, 150u, 0x02, 0x20, 0x10, 0, 0, NULL);
    lpb(v, 0x0030, 161u - lines, 0x02 | RL_NICK_MB_RELOAD, 0x20, 0x10, 0, 0, NULL);
    rl_nick_write(&m->nick, 2, 0x00);
    rl_nick_write(&m->nick, 3, 0xC0);
}

static void frame(rl_ep *m, uint64_t *t)
{
    *t += (uint64_t)RL_NICK_FRAME_H * RL_NICK_LINE_T;
    rl_ep_catch_up(m, *t - 1u);
}

static const uint8_t *row(const rl_ep *m, unsigned y)
{
    return m->frame + (size_t)y * W;
}

static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static bool open_ep(rl_ep *m)
{
    if (!rl_ep_init(m, RL_EP_128, NULL, 0, 0))
        return false;
    rl_nick_write(&m->nick, 1, 0x6C);
    return true;
}

TEST(lpt_walk_counts_vsync_and_reload)
{
    rl_ep m;
    CHECK(open_ep(&m));
    table(&m, 20, 0x02, 0x08, 0x36, 0x1000, 0);
    uint64_t t = 0;
    frame(&m, &t);
    CHECK_EQ(m.nick.lines, (uint64_t)RL_NICK_FRAME_H);
    CHECK_EQ(m.nick.lpt_addr, 0u);
    CHECK_EQ(m.nick.render_line, RL_NICK_FRAME_H - 1u);
    for (unsigned x = 0; x < W; x++)
        CHECK_EQ(row(&m, 0)[x], 0);
    CHECK_EQ(row(&m, 21)[0], 0x6C);
    CHECK_EQ(row(&m, 311)[W - 1], 0x6C);
    frame(&m, &t);
    CHECK_EQ(m.nick.lines, 2u * RL_NICK_FRAME_H);
    CHECK_EQ(m.nick.lpt_addr, 0u);
    CHECK_EQ(m.nick.lines_remaining, 0);
    uint8_t *v = vram(&m);
    lpb(v, 0x0100, 1, 0x00, 0x3F, 0x00, 0, 0, NULL);
    lpb(v, 0x0110, 311, 0x02 | RL_NICK_MB_RELOAD, 0x20, 0x10, 0, 0, NULL);
    rl_ep_out(&m, 0x0082, 0x10, t - 1u);
    rl_ep_out(&m, 0x0083, 0x00, t - 1u);
    rl_ep_out(&m, 0x0083, 0x40, t - 1u);
    rl_ep_out(&m, 0x0083, 0xC0, t - 1u);
    t += RL_NICK_LINE_T;
    rl_ep_catch_up(&m, t - 1u);
    CHECK_EQ(m.nick.lpt_addr, 0x0100u);
    rl_ep_catch_up(&m, t);
    CHECK_EQ(m.nick.lpt_addr, 0x0110u);
    rl_ep_free(&m);
}

TEST(lpt_clock_inhibit_holds_block)
{
    rl_ep m;
    CHECK(open_ep(&m));
    table(&m, 2, 0x02, 0x08, 0x36, 0x1000, 0);
    rl_ep_out(&m, 0x0083, 0x80, 0);
    uint64_t t = 0;
    frame(&m, &t);
    CHECK_EQ(m.nick.lpt_addr, 0x0010u);
    CHECK_EQ(m.nick.lines, (uint64_t)RL_NICK_FRAME_H);
    rl_ep_free(&m);
}

TEST(vint_marks_mode_line)
{
    rl_ep m;
    CHECK(open_ep(&m));
    table(&m, 7, 0x02 | RL_NICK_MB_VINT, 0x08, 0x36, 0x1000, 0);
    rl_ep_catch_up(&m, 0);
    CHECK(!m.nick.virq);
    rl_ep_catch_up(&m, RL_NICK_LINE_T);
    CHECK(m.nick.virq);
    rl_ep_catch_up(&m, 7u * RL_NICK_LINE_T);
    CHECK(m.nick.virq);
    rl_ep_catch_up(&m, 8u * RL_NICK_LINE_T);
    CHECK(!m.nick.virq);
    rl_ep_free(&m);
}

static void expect_two_colour(const uint8_t *r, unsigned x0, uint8_t byte, uint8_t c0, uint8_t c1, unsigned w)
{
    for (unsigned b = 0; b < 8; b++)
        for (unsigned k = 0; k < w; k++)
            CHECK_EQ(r[x0 + b * w + k], (byte & (0x80u >> b)) ? c1 : c0);
}

TEST(pixel_2_colour_margins_border_and_vres)
{
    rl_ep m;
    CHECK(open_ep(&m));
    uint8_t *v = vram(&m);
    for (unsigned i = 0; i < 0x400; i++)
        v[0x1000 + i] = (uint8_t)(i * 37 + 11);
    table(&m, 4, RL_NICK_MB_VRES | (RL_NICK_PIXEL << 1), 0x0A, 0x30, 0x1000, 0);
    uint64_t t = 0;
    frame(&m, &t);
    for (unsigned y = 0; y < 4; y++) {
        const uint8_t *r = row(&m, 1 + y);
        for (unsigned x = 0; x < 32; x++)
            CHECK_EQ(r[x], 0x6C);
        for (unsigned i = 0; i < 2u * (0x30 - 0x0A); i++)
            expect_two_colour(r, 32 + i * 8, v[0x1000 + y * 2u * (0x30 - 0x0A) + i], pal[0], pal[1], 1);
        for (unsigned x = (0x30 - 8) * 16; x < W; x++)
            CHECK_EQ(r[x], 0x6C);
    }
    table(&m, 4, RL_NICK_PIXEL << 1, 0x0A, 0x30, 0x1000, 0);
    frame(&m, &t);
    CHECK(memcmp(row(&m, 1), row(&m, 4), W) == 0);
    uint32_t h = fnv(m.frame, (size_t)W * RL_NICK_FRAME_H);
    t_note("pixel frame fnv %08x", h);
    rl_ep_free(&m);
}

TEST(pixel_msbalt_lsbalt)
{
    rl_ep m;
    CHECK(open_ep(&m));
    uint8_t *v = vram(&m);
    v[0x1000] = 0x81;
    v[0x1001] = 0x3C;
    table(&m, 1, RL_NICK_PIXEL << 1, 0x08 | 0xC0, 0x09, 0x1000, 0);
    uint64_t t = 0;
    frame(&m, &t);
    const uint8_t *r = row(&m, 1);
    expect_two_colour(r, 0, 0x00, pal[6], pal[7], 1);
    expect_two_colour(r, 8, 0x3C, pal[0], pal[1], 1);
    table(&m, 1, RL_NICK_PIXEL << 1, 0x08 | 0x80, 0x09, 0x1000, 0);
    frame(&m, &t);
    expect_two_colour(row(&m, 1), 0, 0x01, pal[2], pal[3], 1);
    rl_ep_free(&m);
}

TEST(pixel_4_16_256_colour_and_fixbias)
{
    rl_ep m;
    CHECK(open_ep(&m));
    uint8_t *v = vram(&m);
    v[0x1000] = 0x88;
    v[0x1001] = 0x1B;
    table(&m, 1, (RL_NICK_4_COLOUR << 5) | (RL_NICK_PIXEL << 1), 0x08, 0x09, 0x1000, 0);
    uint64_t t = 0;
    frame(&m, &t);
    const uint8_t *r = row(&m, 1);
    CHECK_EQ(r[0], pal[3]);
    CHECK_EQ(r[1], pal[3]);
    CHECK_EQ(r[2], pal[0]);
    CHECK_EQ(r[8], pal[2]);
    CHECK_EQ(r[10], pal[0]);
    CHECK_EQ(r[12], pal[2]);
    CHECK_EQ(r[14], pal[3]);
    rl_ep_out(&m, 0x0080, 0x15, t);
    v[0x1000] = 0x8A;
    v[0x1001] = 0x25;
    table(&m, 1, (RL_NICK_16_COLOUR << 5) | (RL_NICK_PIXEL << 1), 0x08, 0x09, 0x1000, 0);
    frame(&m, &t);
    r = row(&m, 1);
    CHECK_EQ(r[0], (uint8_t)((0x15 << 3) | 3));
    CHECK_EQ(r[3], (uint8_t)((0x15 << 3) | 3));
    CHECK_EQ(r[4], pal[0]);
    CHECK_EQ(r[8], pal[4]);
    CHECK_EQ(r[12], (uint8_t)((0x15 << 3) | 2));
    v[0x1001] = 0x02;
    frame(&m, &t);
    CHECK_EQ(row(&m, 1)[8], (uint8_t)(0x15 << 3));
    CHECK_EQ(row(&m, 1)[12], pal[0]);
    v[0x1000] = 0x9E;
    v[0x1001] = 0x47;
    table(&m, 1, (RL_NICK_256_COLOUR << 5) | (RL_NICK_PIXEL << 1), 0x08, 0x09, 0x1000, 0);
    frame(&m, &t);
    r = row(&m, 1);
    for (unsigned x = 0; x < 8; x++) {
        CHECK_EQ(r[x], 0x9E);
        CHECK_EQ(r[8 + x], 0x47);
    }
    CHECK_EQ(r[16], 0x6C);
    rl_ep_free(&m);
}

TEST(lpixel_modes)
{
    rl_ep m;
    CHECK(open_ep(&m));
    uint8_t *v = vram(&m);
    v[0x2000] = 0xC3;
    v[0x2001] = 0x5A;
    table(&m, 2, RL_NICK_MB_VRES | (RL_NICK_LPIXEL << 1), 0x08, 0x09, 0x2000, 0);
    uint64_t t = 0;
    frame(&m, &t);
    expect_two_colour(row(&m, 1), 0, 0xC3, pal[0], pal[1], 2);
    expect_two_colour(row(&m, 2), 0, 0x5A, pal[0], pal[1], 2);
    v[0x2000] = 0x77;
    table(&m, 1, (RL_NICK_256_COLOUR << 5) | (RL_NICK_LPIXEL << 1), 0x08, 0x09, 0x2000, 0);
    frame(&m, &t);
    for (unsigned x = 0; x < 16; x++)
        CHECK_EQ(row(&m, 1)[x], 0x77);
    v[0x2000] = 0x80;
    table(&m, 1, (RL_NICK_4_COLOUR << 5) | (RL_NICK_LPIXEL << 1), 0x08, 0x09, 0x2000, 0);
    frame(&m, &t);
    CHECK_EQ(row(&m, 1)[0], pal[1]);
    CHECK_EQ(row(&m, 1)[3], pal[1]);
    CHECK_EQ(row(&m, 1)[4], pal[0]);
    v[0x2000] = 0x20;
    table(&m, 1, (RL_NICK_16_COLOUR << 5) | (RL_NICK_LPIXEL << 1), 0x08, 0x09, 0x2000, 0);
    frame(&m, &t);
    CHECK_EQ(row(&m, 1)[0], pal[4]);
    CHECK_EQ(row(&m, 1)[7], pal[4]);
    CHECK_EQ(row(&m, 1)[8], pal[0]);
    rl_ep_free(&m);
}

TEST(attribute_mode)
{
    rl_ep m;
    CHECK(open_ep(&m));
    uint8_t *v = vram(&m);
    v[0x3000] = 0x29;
    v[0x3001] = 0x10;
    v[0x3002] = 0x34;
    v[0x3003] = 0x45;
    v[0x4000] = 0xF0;
    v[0x4001] = 0x0F;
    v[0x4002] = 0xAA;
    v[0x4003] = 0x55;
    table(&m, 2, RL_NICK_MB_VRES | (RL_NICK_ATTRIBUTE << 1), 0x08, 0x0A, 0x3000, 0x4000);
    rl_ep_out(&m, 0x0080, 0x02, 0);
    uint64_t t = 0;
    frame(&m, &t);
    expect_two_colour(row(&m, 1), 0, 0xF0, pal[2], (uint8_t)((0x02 << 3) | 1), 2);
    expect_two_colour(row(&m, 1), 16, 0x0F, pal[1], pal[0], 2);
    expect_two_colour(row(&m, 2), 0, 0xAA, pal[3], pal[4], 2);
    expect_two_colour(row(&m, 2), 16, 0x55, pal[4], pal[5], 2);
    t_note("attribute frame fnv %08x", fnv(m.frame, (size_t)W * RL_NICK_FRAME_H));
    rl_ep_free(&m);
}

static void font_test(unsigned vmode, unsigned bits, uint16_t ld2, uint16_t font, uint8_t code)
{
    rl_ep m;
    CHECK(open_ep(&m));
    uint8_t *v = vram(&m);
    unsigned chars = 1u << bits;
    v[0x5000] = code;
    v[0x5001] = (uint8_t)(code + 1u);
    for (unsigned line = 0; line < 4; line++) {
        v[font + line * chars + (code & (chars - 1u))] = (uint8_t)(0x81u + line * 0x10u);
        v[font + line * chars + ((code + 1u) & (chars - 1u))] = (uint8_t)(0x3Cu ^ line);
    }
    table(&m, 4, (uint8_t)(vmode << 1), 0x08, 0x0A, 0x5000, ld2);
    uint64_t t = 0;
    frame(&m, &t);
    for (unsigned line = 0; line < 4; line++) {
        expect_two_colour(row(&m, 1 + line), 0, (uint8_t)(0x81u + line * 0x10u), pal[0], pal[1], 2);
        expect_two_colour(row(&m, 1 + line), 16, (uint8_t)(0x3Cu ^ line), pal[0], pal[1], 2);
    }
    rl_ep_free(&m);
}

TEST(ch256_ch128_ch64_fonts)
{
    font_test(RL_NICK_CH256, 8, 0x60, 0x6000, 0x41);
    font_test(RL_NICK_CH128, 7, 0x0C1, 0x6080, 0x22);
    font_test(RL_NICK_CH64, 6, 0x181, 0x6040, 0x05);
}

TEST(char_altind_and_colour_modes)
{
    rl_ep m;
    CHECK(open_ep(&m));
    uint8_t *v = vram(&m);
    v[0x5000] = 0x80;
    v[0x5001] = 0x40;
    v[0x6000 + 0x80] = 0xF0;
    v[0x6000 + 0x40] = 0x0F;
    table(&m, 1, RL_NICK_CH256 << 1, 0x08, 0x0A | 0xC0, 0x5000, 0x60);
    uint64_t t = 0;
    frame(&m, &t);
    expect_two_colour(row(&m, 1), 0, 0xF0, pal[2], pal[3], 2);
    expect_two_colour(row(&m, 1), 16, 0x0F, pal[4], pal[5], 2);
    table(&m, 1, (RL_NICK_256_COLOUR << 5) | (RL_NICK_CH256 << 1), 0x08, 0x0A, 0x5000, 0x60);
    frame(&m, &t);
    for (unsigned x = 0; x < 16; x++) {
        CHECK_EQ(row(&m, 1)[x], 0xF0);
        CHECK_EQ(row(&m, 1)[16 + x], 0x0F);
    }
    rl_ep_free(&m);
}

TEST(rgb_palette_and_render)
{
    uint8_t c[3];
    rl_nick_colour(0x00, c);
    CHECK(c[0] == 0 && c[1] == 0 && c[2] == 0);
    rl_nick_colour(0xFF, c);
    CHECK(c[0] == 255 && c[1] == 255 && c[2] == 255);
    rl_nick_colour(0x01, c);
    CHECK_EQ(c[0], (4u * 255u + 3u) / 7u);
    CHECK_EQ(c[1], 0);
    rl_nick_colour(0x40, c);
    CHECK_EQ(c[0], (1u * 255u + 3u) / 7u);
    rl_nick_colour(0x02, c);
    CHECK_EQ(c[1], (4u * 255u + 3u) / 7u);
    rl_nick_colour(0x80, c);
    CHECK_EQ(c[1], (1u * 255u + 3u) / 7u);
    rl_nick_colour(0x04, c);
    CHECK_EQ(c[2], (2u * 255u + 1u) / 3u);
    rl_nick_colour(0x20, c);
    CHECK_EQ(c[2], 85);
    rl_ep m;
    CHECK(open_ep(&m));
    table(&m, 4, RL_NICK_PIXEL << 1, 0x08, 0x08, 0x1000, 0);
    uint64_t t = 0;
    frame(&m, &t);
    size_t stride = W * 3u;
    uint8_t *rgb = malloc(stride * RL_NICK_FRAME_H);
    CHECK(rgb != NULL);
    CHECK(!rl_ep_render(&m, rgb, stride - 1u, stride * RL_NICK_FRAME_H));
    CHECK(rl_ep_render(&m, rgb, stride, stride * RL_NICK_FRAME_H));
    rl_nick_colour(0x6C, c);
    CHECK(memcmp(rgb + stride * 2u + 30u, c, 3) == 0);
    CHECK(rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0);
    free(rgb);
    rl_ep_free(&m);
}

TEST(video_writes_land_at_line_time)
{
    rl_ep m;
    CHECK(open_ep(&m));
    table(&m, 10, (RL_NICK_256_COLOUR << 5) | (RL_NICK_LPIXEL << 1), 0x08, 0x09, 0x1000, 0);
    rl_ep_out(&m, 0x00B0, 0xFC, 0);
    rl_ep_write(&m, 0x1000, 0x11, 0);
    rl_ep_write(&m, 0x1000, 0x22, 5u * RL_NICK_LINE_T + 3u);
    rl_ep_catch_up(&m, 11u * RL_NICK_LINE_T);
    CHECK_EQ(row(&m, 1)[0], 0x11);
    CHECK_EQ(row(&m, 5)[0], 0x11);
    CHECK_EQ(row(&m, 6)[0], 0x22);
    rl_ep_free(&m);
}
