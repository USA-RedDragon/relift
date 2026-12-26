/**
 * @file palette_test.c
 * @brief The colour table: pinned entries, the hash of the whole table and a
 * recomputation of every entry from ares's colour function (fc/ppu/model.cpp)
 * in floating point, which the table may differ from by one level of a
 * channel at most (host math libraries round sin and cos differently).
 */
#include "palette.h"
#include "runner.h"

#include <math.h>

#include "crc32.h"

static unsigned wave(int phase, int color) { return (color + phase + 8) % 12 < 6; }

static uint32_t channel(double v)
{
    if (v < 0.0)
        v = 0.0;
    v = 65535.0 * v;
    return v > 65535.0 ? 255u : (uint32_t)v >> 8;
}

static uint32_t reference(unsigned input)
{
    const double saturation = 1.5, black = 0.518, white = 1.962, attenuation = 0.746;
    static const double levels[8] = {0.350, 0.518, 0.962, 1.550, 1.094, 1.506, 1.962, 1.962};
    const double pi = 3.14159265358979323846;
    int color = (int)(input & 0x0f);
    int level = color < 0xe ? (int)(input >> 4 & 3) : 1;
    double lo_hi[2] = {levels[level + 4 * (color == 0x0)], levels[level + 4 * (color < 0xd)]};
    double y = 0.0, i = 0.0, q = 0.0;
    for (int phase = 0; phase < 12; phase++) {
        double spot = lo_hi[wave(phase, color)];
        if (((input & 0x040) && wave(phase, 12)) || ((input & 0x080) && wave(phase, 4)) ||
            ((input & 0x100) && wave(phase, 8)))
            spot *= attenuation;
        double value = (spot - black) / (white - black);
        value = (value - 0.5) + 0.5;
        value *= 1.0 / 12.0;
        y += value;
        i += value * cos((pi / 6.0) * phase);
        q += value * sin((pi / 6.0) * phase);
    }
    i *= saturation;
    q *= saturation;
    uint32_t r = channel(y + 0.946882 * i + 0.623557 * q);
    uint32_t g = channel(y + -0.274788 * i + -0.635691 * q);
    uint32_t b = channel(y + -1.108545 * i + 1.709007 * q);
    return r << 16 | g << 8 | b;
}

TEST(known_entries_are_pinned)
{
    CHECK_EQ(rl_nes_palette_rgb(0x00), 0x666666u);
    CHECK_EQ(rl_nes_palette_rgb(0x01), 0x002A84u);
    CHECK_EQ(rl_nes_palette_rgb(0x0f), 0x000000u);
    CHECK_EQ(rl_nes_palette_rgb(0x10), 0xAFAFAFu);
    CHECK_EQ(rl_nes_palette_rgb(0x20), 0xFFFFFFu);
    CHECK_EQ(rl_nes_palette_rgb(0x2d), 0x4E4E4Eu);
    CHECK_EQ(rl_nes_palette_rgb(0x40), 0x67433Eu);
    CHECK_EQ(rl_nes_palette_rgb(0x80), 0x395D2Du);
    CHECK_EQ(rl_nes_palette_rgb(0x100), 0x48477Cu);
    CHECK_EQ(rl_nes_palette_rgb(0x1c0), 0x343434u);
}

TEST(the_table_hash_is_pinned)
{
    uint8_t bytes[512 * 4];
    for (unsigned i = 0; i < 512; i++) {
        uint32_t c = rl_nes_palette_rgb(i);
        bytes[i * 4] = (uint8_t)c;
        bytes[i * 4 + 1] = (uint8_t)(c >> 8);
        bytes[i * 4 + 2] = (uint8_t)(c >> 16);
        bytes[i * 4 + 3] = (uint8_t)(c >> 24);
    }
    CHECK_EQ(rl_crc32(0, bytes, sizeof bytes), 0xE82BA3A7u);
}

TEST(every_entry_matches_ares_colour_function)
{
    for (unsigned i = 0; i < 512; i++) {
        uint32_t got = rl_nes_palette_rgb(i), want = reference(i);
        for (unsigned s = 0; s < 24; s += 8) {
            int d = (int)(got >> s & 0xff) - (int)(want >> s & 0xff);
            CHECK(d >= -1 && d <= 1);
        }
    }
}

TEST(a_frame_converts_pixel_by_pixel)
{
    uint16_t px[3] = {0x20, 0x1ff, 0x40};
    uint32_t out[3];
    rl_nes_palette_fill(out, px, 3);
    CHECK_EQ(out[0], 0xFFFFFFu);
    CHECK_EQ(out[1], 0x000000u);
    CHECK_EQ(out[2], 0x67433Eu);
    CHECK_EQ(rl_nes_palette_rgb(0x2ff), rl_nes_palette_rgb(0xff));
}
