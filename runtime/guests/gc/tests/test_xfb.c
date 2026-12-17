/**
 * @file test_xfb.c
 * @brief Display copies into guest RAM, including the VI's later selection of a field.
 */
#include "runner.h"

#include "gc.h"
#include "gxcopy.h"
#include "gxvk.h"
#include "hollywood.h"

#include <stdlib.h>
#include <string.h>

static void fill(rl_gxvk *g, unsigned x, unsigned y, unsigned w, unsigned h, uint32_t rgba)
{
    rlfl_copy c = { .to_texture = 1, .src = { x, y, w, h }, .clear_color = 1, .clear_rgba = rgba };
    rl_gxvk_copy(g, &c);
}

TEST(gx_half_tiles_average_before_packing_and_repeat_the_last_row)
{
    uint32_t words[7][32];
    for (unsigned i = 0; i < 7 * 32; i++)
        words[i / 32][i % 32] = i * 0x9e3779b9u;
    rlfl_copy c = { .filter = { 0, 64, 0 }, .half_scale = 1, .stride = 128 };
    gx_source s = { (const uint8_t *)words, 32, 7, 0, 0, &c };
    for (unsigned z = 0; z < 2; z++) {
        c.format = z ? 1 : 4;
        c.pixel_format = z ? 3 : 0;
        uint8_t out[128];
        memset(out, 0xcd, sizeof out);
        gx_texture_copy((gx_memory){out, sizeof out, NULL, NULL, 0, NULL}, &s);
        for (unsigned y = 0; y < 4; y++) {
            for (unsigned x = 0; x < 16; x++) {
                unsigned p[3] = {0};
                for (unsigned j = 0; j < 4; j++) {
                    unsigned sy = 2 * y + j / 2;
                    uint32_t w = words[sy > 6 ? 6 : sy][2 * x + j % 2];
                    for (unsigned k = 0; k < 3; k++)
                        p[k] += (w >> (16 - 8 * k)) & 255;
                }
                unsigned tw = z ? 8 : 4;
                unsigned i = (x / tw) * 32 + 8 * y + (x % tw) * (z ? 1 : 2);
                if (z) {
                    CHECK_EQ(out[i], p[0] >> 2);
                } else {
                    unsigned word = (p[0] >> 5) << 11 | (p[1] >> 4) << 5 | (p[2] >> 5);
                    CHECK_EQ(out[i] * 256u + out[i + 1], word);
                }
            }
        }
    }
}

TEST(gx_full_tiles_match_filtered_rows_including_partial_height)
{
    uint32_t words[5][8];
    for (unsigned i = 0; i < 40; i++)
        words[i / 8][i % 8] = i * 0x9e3779b9u;
    rlfl_copy c = { .filter = { 6, 52, 6 }, .stride = 72 };
    gx_source s = { (const uint8_t *)words, 8, 5, 0, 0, &c };
    for (unsigned z = 0; z < 2; z++) {
        c.format = z ? 11 : 4;
        c.pixel_format = z ? 3 : 1;
        uint8_t out[144];
        memset(out, 0xcd, sizeof out);
        gx_texture_copy((gx_memory){out, sizeof out, NULL, NULL, 0, NULL}, &s);
        for (unsigned y = 0; y < 8; y++) {
            uint8_t p[8][4];
            gx_filter_row(&s, y, p);
            for (unsigned x = 0; x < 8; x++) {
                unsigned i = (y / 4) * 72 + (x / 4) * 32 + (y % 4) * 8 + 2 * (x % 4);
                unsigned r = p[x][0], g = p[x][1], b = p[x][2];
                unsigned word = z ? (g << 8 | r) : ((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
                CHECK_EQ(out[i] * 256u + out[i + 1], word);
            }
            CHECK_EQ(out[64 + y], 0xcd);
        }
    }
}

TEST(gx_rgba6_rgb565_texels_match_full_precision_taps)
{
    static const unsigned widths[] = { 4, 8, 12, 24, 60, 64, 248, 640 };
    static const unsigned heights[] = { 1, 3, 4, 5 };
    static const uint32_t taps[][3] = { {0, 64, 0}, {6, 52, 6}, {10, 18, 16}, {64, 0, 0}, {0, 0, 64}, {0, 0, 0} };
    uint8_t words[1 + 7 * 640 * 4];
    uint8_t actual[2 + 2 * (640 * 8 + 9)];
    uint8_t expected[sizeof actual];
    uint32_t rng = 0x5a409c23u;
    for (unsigned wi = 0; wi < sizeof widths / sizeof widths[0]; wi++) {
        unsigned width = widths[wi];
        for (unsigned hi = 0; hi < sizeof heights / sizeof heights[0]; hi++) {
            unsigned height = heights[hi];
            for (unsigned edge = 0; edge < 4; edge++) {
                unsigned top = edge & 1, rows = top + height + (edge >> 1);
                for (unsigned i = 0; i < rows * width; i++) {
                    rng = rng * 1664525u + 1013904223u;
                    memcpy(words + 1 + 4 * i, &rng, 4);
                }
                for (unsigned fi = 0; fi < sizeof taps / sizeof taps[0]; fi++) {
                    rlfl_copy c = { .format = 4, .pixel_format = 1, .dest = 1, .stride = width * 8 + 9,
                                    .filter = { taps[fi][0], taps[fi][1], taps[fi][2] } };
                    gx_source s = { words + 1, width, height, top, edge >> 1, &c };
                    memset(actual, 0xcd, sizeof actual);
                    memset(expected, 0xcd, sizeof expected);
                    gx_texture_copy((gx_memory){ .bytes = actual, .size = sizeof actual }, &s);
                    for (unsigned y = 0; y < (height + 3) / 4 * 4; y++) {
                        for (unsigned x = 0; x < width; x++) {
                            uint32_t sum[3] = { 0 };
                            for (int tap = 0; tap < 3; tap++) {
                                int sy = (int)(y + top) + tap - 1;
                                sy = sy < 0 ? 0 : sy >= (int)rows ? (int)rows - 1 : sy;
                                uint32_t w;
                                memcpy(&w, words + 1 + 4 * ((unsigned)sy * width + x), 4);
                                for (unsigned k = 0; k < 3; k++) {
                                    uint32_t component = (w >> (18 - 6 * k)) & 63;
                                    sum[k] += taps[fi][tap] * (4 * component + component / 16);
                                }
                            }
                            uint32_t packed = (sum[0] / 512) * 2048 + (sum[1] / 256) * 32 + sum[2] / 512;
                            unsigned at = 1 + (y / 4) * c.stride + (x / 4) * 32 + (y % 4) * 8 + (x % 4) * 2;
                            expected[at] = (uint8_t)(packed / 256);
                            expected[at + 1] = (uint8_t)packed;
                        }
                    }
                    for (unsigned i = 0; i < sizeof actual; i++)
                        CHECK_EQ(actual[i], expected[i]);
                }
            }
        }
    }
}

TEST(gx_filter_row_matches_per_pixel_taps_and_preserves_center_alpha)
{
    enum { width = 37 };
    uint32_t words[3][width];
    for (unsigned i = 0; i < 3 * width; i++)
        words[i / width][i % width] = i * 0x9e3779b9u;
    /* Near-maximum taps exercise wrap past 16 bits in both SIMD lanes and the tail. */
    for (unsigned j = 0; j < 3; j++)
        words[j][0] = words[j][width - 1] = 0x00ffffff;
    rlfl_copy c = { .filter = { 126, 189, 125 } };
    gx_source s = { (const uint8_t *)words, width, 1, 1, 1, &c };
    uint8_t row[width][4];
    for (unsigned fmt = 0; fmt < 3; fmt++) {
        c.pixel_format = fmt;
        gx_filter_row(&s, 0, row);
        for (unsigned x = 0; x < width; x++) {
            uint8_t p[3][4];
            for (unsigned j = 0; j < 3; j++)
                gx_efb_rgba(words[j][x], fmt, p[j]);
            for (unsigned k = 0; k < 3; k++) {
                unsigned v = ((126 * p[0][k] + 189 * p[1][k] + 125 * p[2][k]) >> 6) & 511;
                CHECK_EQ(row[x][k], v > 255 ? 255 : v);
            }
            CHECK_EQ(row[x][3], p[1][3]);
        }
    }
}

TEST(gx_display_copy_can_match_an_unfiltered_software_reference)
{
    setenv("VK_LOADER_DRIVERS_SELECT", "*lvp*", 0);
    rl_gxvk_require();
    for (int disable = 0; disable <= 1; disable++) {
        setenv("RELIFT_GC_DISABLE_COPY_FILTER", disable ? "1" : "0", 1);
        rl_gxvk *g = rl_gxvk_create();
        unsetenv("RELIFT_GC_DISABLE_COPY_FILTER");
        if (!g)
            return;
        uint8_t mem[128] = { 0 };
        rl_gxvk_set_mem1(g, mem, sizeof mem, NULL);
        fill(g, 0, 0, 16, 3, 0x000000ffu);
        fill(g, 0, 1, 16, 1, 0xffffffffu);
        rlfl_copy c = { .dest = 32, .src = { 0, 0, 16, 3 }, .stride = 32, .filter = { 16, 32, 16 },
                        .clamp = 3, .y_scale = 256 };
        rl_gxvk_copy(g, &c);
        CHECK_EQ(mem[32], disable ? 16 : 70);
        CHECK_EQ(mem[64], disable ? 235 : 125);
        CHECK_EQ(mem[96], disable ? 16 : 70);
        rl_gxvk_destroy(g);
    }
}

TEST(gx_display_copy_writes_yuyv_and_preserves_partial_rows)
{
    setenv("VK_LOADER_DRIVERS_SELECT", "*lvp*", 0);
    rl_gxvk_require();
    rl_gxvk *g = rl_gxvk_create();
    if (!g)
        return;
    uint8_t mem[512];
    memset(mem, 0xa5, sizeof mem);
    rl_gxvk_set_mem1(g, mem, sizeof mem, NULL);
    for (unsigned x = 0; x < 16; x++)
        fill(g, x, 0, 1, 1, x & 1 ? 0x0000ffffu : 0xff0000ffu);
    fill(g, 0, 1, 16, 1, 0xffffffffu);
    rlfl_copy c = { .dest = 32, .src = { 0, 0, 16, 2 }, .stride = 96, .filter = { 0, 64, 0 },
                    .clamp = 3, .y_scale = 128, .invert = 1 };
    rl_gxvk_copy(g, &c);
    /* Dolphin SW EncodeXFB: U and V are both centred on the first pixel of a pair (1:2:1). */
    static const uint8_t bars[] = { 82, 127, 41, 207, 82, 165, 41, 175 };
    CHECK(memcmp(mem + 32, bars, sizeof bars) == 0);
    CHECK_EQ(mem[31], 0xa5);
    CHECK_EQ(mem[64], 0xa5);
    CHECK_EQ(mem[224], 235);
    CHECK_EQ(mem[320], 0xa5);
    c.dest = 64;
    c.src[1] = 1;
    c.src[3] = 1;
    rl_gxvk_copy(g, &c);
    CHECK(memcmp(mem + 32, bars, sizeof bars) == 0);
    CHECK_EQ(mem[64], 235);
    CHECK_EQ(mem[95], 128);
    CHECK_EQ(mem[96], 0xa5);
    CHECK_EQ(mem[160], 0xa5);
    uint8_t frame[512];
    uint32_t w, h;
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 0);
    rl_gc *machine = rl_gc_create();
    CHECK(machine != NULL);
    rl_gc_set_scanout(machine, rl_gxvk_scanout, g);
    rl_gc_write(machine, 0xcc002000u, 2, 1 << 4);
    rl_gc_write(machine, 0xcc002002u, 2, 5);
    rl_gc_write(machine, 0xcc002048u, 2, 0x103);
    rl_gc_write(machine, 0xcc00201cu, 4, 0x10000001);
    rl_gc_set_now(machine, RL_GC_VI_FIELD);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 1);
    CHECK_EQ(w, 16);
    CHECK_EQ(h, 1);
    /* A YUYV pair beginning with 82,127,41,207 decodes with truncation
     * (not round-to-nearest); studio white is likewise 254, not 255. */
    CHECK_EQ(frame[0], 202);
    CHECK_EQ(frame[1], 12);
    CHECK_EQ(frame[2], 74);
    rl_gc_write(machine, 0xcc00201cu, 4, 0x10000002);
    rl_gc_set_now(machine, RL_GC_VI_FIELD + 1);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 1);
    CHECK_EQ(frame[0], 202);
    rl_gc_set_now(machine, RL_GC_VI_FIELD * 2);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 2);
    CHECK_EQ(frame[0], 254);
    rl_gc_write(machine, 0xcc002002u, 2, 1);
    rl_gc_write(machine, 0xcc002024u, 4, 1);
    rl_gc_set_now(machine, RL_GC_VI_FIELD * 3);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 3);
    /* Separate, reversed field bases must be woven in display order, not
     * inferred from the current field's address or doubled by a scaler. */
    CHECK_EQ(h, 2);
    CHECK_EQ(frame[0], 254);
    CHECK_EQ(frame[16 * 4], 202);
    rl_gc_write(machine, 0xcc002024u, 4, 2);
    rl_gc_set_now(machine, RL_GC_VI_FIELD * 4);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 4);
    CHECK_EQ(h, 2);
    CHECK_EQ(frame[16 * 4], 254);
    /* Blank fields still elapse on the VI and input clocks. */
    rl_gc_write(machine, 0xcc002002u, 2, 0);
    rl_gc_set_now(machine, RL_GC_VI_FIELD * 5);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 4);
    rl_gc_write(machine, 0xcc002002u, 2, 1);
    rl_gc_set_now(machine, RL_GC_VI_FIELD * 6);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 6);
    rl_gc_destroy(machine);

    machine = rl_gc_create_model(RL_GC_WII);
    CHECK(machine != NULL);
    uint8_t *mem2 = rl_gc_ram(machine, 0x10000000, 512);
    CHECK(mem2 != NULL);
    rl_gxvk_set_mem2(g, mem2, 512);
    c.dest = 0x10000020;
    rl_gxvk_copy(g, &c);
    CHECK_EQ(mem2[32], 235);
    CHECK_EQ(mem[32], 82);
    rl_gc_set_scanout(machine, rl_gxvk_scanout, g);
    rl_gc_write(machine, 0xcc002000u, 2, 1 << 4);
    rl_gc_write(machine, 0xcc002002u, 2, 5);
    rl_gc_write(machine, 0xcc002048u, 2, 0x103);
    rl_gc_write(machine, 0xcc00201cu, 4, 0x10800001);
    rl_gc_set_now(machine, 1013513);
    CHECK_EQ(rl_gxvk_frame(g, frame, sizeof frame, &w, &h), 1);
    CHECK_EQ(frame[0], 254);
    rl_gxvk_destroy(g);
    rl_gc_destroy(machine);
}
