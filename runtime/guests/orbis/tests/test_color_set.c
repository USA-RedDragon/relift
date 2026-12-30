/** @file test_color_set.c
 * @brief Byte-level oracles for linear color images, including unaligned float channels. */
#include "color_set.h"
#include "runner.h"

#include <string.h>

TEST(color_set_masked_rows)
{
    const rl_orbis_color formats[] = {
        { .format = RL_ORBIS_RGBA8 }, { .format = RL_ORBIS_R8 },
        { .format = RL_ORBIS_RG8 }, { .format = RL_ORBIS_R32F },
        { .format = RL_ORBIS_RG16F }, { .format = RL_ORBIS_RGBA16F },
        { .format = RL_ORBIS_RGBA32F }, { .format = RL_ORBIS_RGBA8 },
    };
    const unsigned channels[] = { 4, 1, 2, 1, 2, 4, 4, 4 };
    const unsigned unit[] = { 1, 1, 1, 4, 2, 2, 4, 1 };
    rl_orbis_color colors[8];
    size_t padded = 0, tight = 0;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned width = i ? 5 : 1, height = i ? 3 : 1;
        unsigned bytes = channels[i] * unit[i], row = width * bytes, pitch = row + 3;
        size_t n = pitch * (height + 1), t = row * height;
        colors[i] = formats[i];
        colors[i].image = (rl_orbis_attachment){ .width = width, .height = height, .pitch = pitch,
            .storage_rows = height + 1, .bytes_per_pixel = bytes };
        padded += n;
        tight += t;
        rl_orbis_color_sizes sum;
        CHECK_EQ(rl_orbis_color_set_size(colors, i + 1, &sum), RL_COLOR_OK);
        CHECK_EQ(sum.padded, padded);
        CHECK_EQ(sum.tight, tight);
        CHECK_EQ(sum.total, padded * 2 + tight);
        uint8_t seed[340], pixels[242], out[340], expected[340];
        for (size_t j = 0; j < sizeof seed; ++j)
            seed[j] = (uint8_t)(31 * j + i);
        memset(pixels, 0xcd, sizeof pixels);
        CHECK_EQ(rl_orbis_color_unpack(&colors[i], seed + 1, n, pixels + 1, t), RL_COLOR_OK);
        CHECK_EQ(pixels[0], 0xcd);
        CHECK_EQ(pixels[t + 1], 0xcd);
        for (unsigned y = 0; y < height; ++y)
            CHECK(!memcmp(pixels + 1 + y * row, seed + 1 + y * pitch, row));
        colors[i].write_mask = 15;
        CHECK_EQ(rl_orbis_color_pack(&colors[i], seed + 1, n, pixels + 1, t, out + 1, n), RL_COLOR_OK);
        CHECK(!memcmp(out + 1, seed + 1, n));
        for (size_t j = 1; j <= t; ++j)
            pixels[j] ^= 0xff;
        for (unsigned mask = 0; mask < 16; ++mask) {
            colors[i].write_mask = mask;
            memset(out, 0x57, sizeof out);
            memset(expected, 0x57, sizeof expected);
            memcpy(expected + 1, seed + 1, n);
            for (size_t j = 0; j < t; ++j)
                if ((mask >> ((j / unit[i]) % channels[i])) & 1)
                    expected[1 + j / row * pitch + j % row] ^= 0xff;
            CHECK_EQ(rl_orbis_color_pack(&colors[i], seed + 1, n, pixels + 1, t, out + 1, n), RL_COLOR_OK);
            CHECK(!memcmp(out, expected, sizeof out));
        }
        for (size_t j = 0; j < sizeof seed; ++j)
            CHECK_EQ(seed[j], (uint8_t)(31 * j + i));
    }
}

TEST(color_set_refusals)
{
    rl_orbis_color c = { .image = { .width = 1, .height = 1, .pitch = 4, .storage_rows = 1 },
                         .format = RL_ORBIS_RGBA8, .write_mask = 15 };
    rl_orbis_color_sizes sizes;
    CHECK_EQ(rl_orbis_color_set_size(&c, 0, &sizes), RL_COLOR_COUNT);
    CHECK_EQ(rl_orbis_color_set_size(&c, 9, &sizes), RL_COLOR_COUNT);
    CHECK_EQ(rl_orbis_color_set_size(NULL, 1, &sizes), RL_COLOR_ARGUMENT);
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, NULL), RL_COLOR_ARGUMENT);
    uint8_t seed[4] = { 1, 2, 3, 4 }, pixels[4] = { 5, 6, 7, 8 }, out[4] = { 0 };
    CHECK_EQ(rl_orbis_color_unpack(&c, seed, 3, out, 4), RL_COLOR_BUFFER);
    CHECK_EQ(rl_orbis_color_unpack(&c, seed, 4, out, 3), RL_COLOR_BUFFER);
    CHECK_EQ(rl_orbis_color_pack(&c, seed, 3, pixels, 4, out, 4), RL_COLOR_BUFFER);
    CHECK_EQ(rl_orbis_color_pack(&c, seed, 4, pixels, 3, out, 4), RL_COLOR_BUFFER);
    CHECK_EQ(rl_orbis_color_pack(&c, seed, 4, pixels, 4, out, 3), RL_COLOR_BUFFER);
    CHECK_EQ(rl_orbis_color_pack(&c, seed, 4, NULL, 4, out, 4), RL_COLOR_BUFFER);
    const uint8_t zero[4] = { 0 };
    CHECK(!memcmp(out, zero, sizeof out));
    c.image.pitch = 3;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_PITCH);
    c.image.pitch = 4;
    c.image.storage_rows = 0;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_ROWS);
    c.image.storage_rows = 1;
    c.image.width = 0;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_EXTENT);
    c.image.width = 1;
    c.image.mode = 27;
    CHECK_EQ(rl_orbis_color_unpack(&c, seed, 4, out, 4), RL_COLOR_TILED);
    c.image.mode = 0;
    c.dcc_bytes = 1;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_COMPRESSION);
    c.dcc_bytes = 0;
    c.extra_layers = 1;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_LAYERS);
    c.extra_layers = 0;
    c.blend = true;
    CHECK_EQ(rl_orbis_color_pack(&c, seed, 4, pixels, 4, out, 4), RL_COLOR_BLEND);
    c.blend = false;
    c.write_mask = 16;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_MASK);
    c.write_mask = 15;
    c.swap_rb = true;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_FORMAT);
    c.swap_rb = false;
    c.format = RL_ORBIS_PACKED;
    c.packed_index = UINT32_MAX;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_PACKED);
    c.format = RL_ORBIS_A8;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_FORMAT);
    c.format = RL_ORBIS_RG32F;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_FORMAT);
    CHECK(!memcmp(out, zero, sizeof out));
}

TEST(color_set_overflow)
{
    rl_orbis_color c = { .format = RL_ORBIS_R8, .image = { .width = 1, .height = 1,
        .pitch = UINT32_MAX, .storage_rows = UINT32_MAX } };
    rl_orbis_color_sizes sizes;
    CHECK_EQ(rl_orbis_color_set_size(&c, 1, &sizes), RL_COLOR_OVERFLOW);
    c.image.storage_rows /= 3;
    rl_orbis_color pair[] = { c, c };
    CHECK_EQ(rl_orbis_color_set_size(pair, 2, &sizes), RL_COLOR_OVERFLOW);
}
