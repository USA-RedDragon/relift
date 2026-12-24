/**
 * @file test_gsp_engines.c
 * @brief The GPU's memory-side engines over host buffers: each pixel format's
 * bytes, the 8x8 tile order, display transfer in both tiling directions with
 * format conversion, flip and 2x1 and 2x2 downscale, texture copy with gaps,
 * memory fill of each width and the framebuffer's rotation to the screen.
 */
#include "gsp.h"
#include "runner.h"

#include <string.h>

static void px_bytes_are(uint32_t fmt, const uint8_t rgba[4], const uint8_t *want, uint32_t n)
{
    uint8_t got[4] = { 0 };
    CHECK_EQ(ctr_px_bytes(fmt), n);
    ctr_px_encode(fmt, rgba, got);
    CHECK(!memcmp(got, want, n));
}

TEST(rgba8_stores_alpha_blue_green_red)
{
    static const uint8_t c[4] = { 0x11, 0x22, 0x33, 0x44 }, b[4] = { 0x44, 0x33, 0x22, 0x11 };
    px_bytes_are(CTR_PX_RGBA8, c, b, 4);
    uint8_t back[4];
    ctr_px_decode(CTR_PX_RGBA8, b, back);
    CHECK(!memcmp(back, c, 4));
}

TEST(rgb8_stores_blue_green_red_and_reads_opaque)
{
    static const uint8_t c[4] = { 0x11, 0x22, 0x33, 0x44 }, b[3] = { 0x33, 0x22, 0x11 };
    px_bytes_are(CTR_PX_RGB8, c, b, 3);
    uint8_t back[4];
    ctr_px_decode(CTR_PX_RGB8, b, back);
    CHECK_EQ(back[0], 0x11);
    CHECK_EQ(back[2], 0x33);
    CHECK_EQ(back[3], 0xFF);
}

TEST(rgb565_packs_red_high_and_widens_by_repeating_bits)
{
    static const uint8_t c[4] = { 0xFF, 0x80, 0x08, 0xFF };
    uint16_t want = (uint16_t)(0x1Fu << 11 | 0x20u << 5 | 0x01u);
    uint8_t b[2] = { (uint8_t)want, (uint8_t)(want >> 8) };
    px_bytes_are(CTR_PX_RGB565, c, b, 2);
    uint8_t back[4];
    ctr_px_decode(CTR_PX_RGB565, b, back);
    CHECK_EQ(back[0], 0xFF);
    CHECK_EQ(back[1], 0x82);
    CHECK_EQ(back[2], 0x08);
    CHECK_EQ(back[3], 0xFF);
}

TEST(rgb5a1_keeps_alpha_in_bit_0)
{
    static const uint8_t c[4] = { 0x08, 0x10, 0xF8, 0x80 };
    uint16_t want = (uint16_t)(0x01u << 11 | 0x02u << 6 | 0x1Fu << 1 | 1u);
    uint8_t b[2] = { (uint8_t)want, (uint8_t)(want >> 8) };
    px_bytes_are(CTR_PX_RGB5A1, c, b, 2);
    uint8_t back[4];
    ctr_px_decode(CTR_PX_RGB5A1, b, back);
    CHECK_EQ(back[3], 0xFF);
    CHECK_EQ(back[2], 0xFF);
    static const uint8_t clear[4] = { 0, 0, 0, 0x7F };
    ctr_px_encode(CTR_PX_RGB5A1, clear, b);
    CHECK_EQ(b[0] & 1u, 0);
}

TEST(rgba4_packs_nibbles_and_widens_by_17)
{
    static const uint8_t c[4] = { 0xA0, 0xB0, 0xC0, 0xD0 };
    uint8_t b[2] = { 0xCD, 0xAB };
    px_bytes_are(CTR_PX_RGBA4, c, b, 2);
    uint8_t back[4];
    ctr_px_decode(CTR_PX_RGBA4, b, back);
    CHECK_EQ(back[0], 0xAA);
    CHECK_EQ(back[3], 0xDD);
}

TEST(tiles_go_row_by_row_in_morton_order)
{
    CHECK_EQ(ctr_tile_index(0, 0, 16), 0);
    CHECK_EQ(ctr_tile_index(1, 0, 16), 1);
    CHECK_EQ(ctr_tile_index(0, 1, 16), 2);
    CHECK_EQ(ctr_tile_index(1, 1, 16), 3);
    CHECK_EQ(ctr_tile_index(2, 0, 16), 4);
    CHECK_EQ(ctr_tile_index(7, 7, 16), 63);
    CHECK_EQ(ctr_tile_index(8, 0, 16), 64);
    CHECK_EQ(ctr_tile_index(0, 8, 16), 128);
    CHECK_EQ(ctr_tile_index(9, 9, 16), 128 + 64 + 3);
}

/** @brief A tiled RGBA8 16x16 image whose pixel (x, y) is (x, y, x + y, 0xFF). */
static void tiled_pattern(uint8_t *img)
{
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++) {
            uint8_t c[4] = { (uint8_t)x, (uint8_t)y, (uint8_t)(x + y), 0xFF };
            ctr_px_encode(CTR_PX_RGBA8, c, img + 4u * ctr_tile_index(x, y, 16));
        }
}

TEST(display_transfer_untiles_and_converts_rgba8_to_rgb8)
{
    static uint8_t in[16 * 16 * 4], out[16 * 16 * 3];
    tiled_pattern(in);
    ctr_xfer x = { 16, 16, 16, 16, CTR_PX_RGBA8 << 8 | CTR_PX_RGB8 << 12 };
    CHECK(ctr_display_transfer(in, sizeof in, out, sizeof out, &x));
    const uint8_t *p = out + 3u * (5u * 16u + 9u);
    CHECK_EQ(p[2], 9);
    CHECK_EQ(p[1], 5);
    CHECK_EQ(p[0], 14);
}

TEST(display_transfer_tiles_linear_input_with_out_tiled)
{
    static uint8_t in[16 * 16 * 4], out[16 * 16 * 4];
    for (uint32_t i = 0; i < 256; i++) {
        uint8_t c[4] = { (uint8_t)i, 0, 0, 0xFF };
        ctr_px_encode(CTR_PX_RGBA8, c, in + 4u * i);
    }
    ctr_xfer x = { 16, 16, 16, 16, CTR_XF_OUT_TILED };
    CHECK(ctr_display_transfer(in, sizeof in, out, sizeof out, &x));
    uint8_t c[4];
    ctr_px_decode(CTR_PX_RGBA8, out + 4u * ctr_tile_index(3, 9, 16), c);
    CHECK_EQ(c[0], 9 * 16 + 3);
}

TEST(display_transfer_flips_rows)
{
    static uint8_t in[16 * 16 * 4], out[16 * 16 * 4];
    tiled_pattern(in);
    ctr_xfer x = { 16, 16, 16, 16, CTR_XF_FLIP_V };
    CHECK(ctr_display_transfer(in, sizeof in, out, sizeof out, &x));
    uint8_t c[4];
    ctr_px_decode(CTR_PX_RGBA8, out + 4u * (0u * 16u + 2u), c);
    CHECK_EQ(c[0], 2);
    CHECK_EQ(c[1], 15);
}

TEST(display_transfer_averages_2x1_blocks)
{
    static uint8_t in[16 * 16 * 4], out[8 * 16 * 4];
    tiled_pattern(in);
    ctr_xfer x = { 16, 16, 8, 16, CTR_XF_SCALE_X << 24 };
    CHECK(ctr_display_transfer(in, sizeof in, out, sizeof out, &x));
    uint8_t c[4];
    ctr_px_decode(CTR_PX_RGBA8, out + 4u * (3u * 8u + 2u), c);
    CHECK_EQ(c[0], 5);
    CHECK_EQ(c[1], 3);
}

TEST(display_transfer_averages_2x2_blocks_into_rgb565)
{
    static uint8_t in[16 * 16 * 4], out[8 * 8 * 2];
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++) {
            uint8_t v = (x + y) & 1u ? 0xFF : 0x00;
            uint8_t c[4] = { v, v, v, 0xFF };
            ctr_px_encode(CTR_PX_RGBA8, c, in + 4u * ctr_tile_index(x, y, 16));
        }
    ctr_xfer x = { 16, 16, 8, 8, CTR_XF_SCALE_XY << 24 | CTR_PX_RGB565 << 12 };
    CHECK(ctr_display_transfer(in, sizeof in, out, sizeof out, &x));
    uint8_t c[4];
    ctr_px_decode(CTR_PX_RGB565, out + 2u * (4u * 8u + 4u), c);
    CHECK_EQ(c[0], 0x84);
    CHECK_EQ(c[1], 0x82);
}

TEST(display_transfer_refuses_a_short_buffer)
{
    static uint8_t in[16 * 16 * 4], out[16 * 16 * 3];
    memset(out, 0xAA, sizeof out);
    ctr_xfer x = { 16, 16, 16, 16, CTR_PX_RGB8 << 12 };
    CHECK(!ctr_display_transfer(in, sizeof in - 1u, out, sizeof out, &x));
    CHECK_EQ(out[0], 0xAA);
}

TEST(texture_copy_skips_the_gaps_on_each_side)
{
    uint8_t in[96], out[96];
    for (uint32_t i = 0; i < sizeof in; i++)
        in[i] = (uint8_t)i;
    memset(out, 0, sizeof out);
    CHECK(ctr_texture_copy(in, sizeof in, out, sizeof out, 32, 1u << 16 | 1u, 0u << 16 | 2u));
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[15], 15);
    CHECK_EQ(out[16], 32);
    CHECK_EQ(out[31], 47);
    CHECK_EQ(out[32], 0);
}

TEST(memory_fill_writes_each_width)
{
    uint8_t b[12];
    ctr_memory_fill(b, sizeof b, 0x11223344u, 2);
    CHECK_EQ(b[0], 0x44);
    CHECK_EQ(b[3], 0x11);
    CHECK_EQ(b[8], 0x44);
    ctr_memory_fill(b, sizeof b, 0x00AABBCCu, 1);
    CHECK_EQ(b[0], 0xCC);
    CHECK_EQ(b[2], 0xAA);
    CHECK_EQ(b[3], 0xCC);
    CHECK_EQ(b[11], 0xAA);
    ctr_memory_fill(b, sizeof b, 0x5566u, 0);
    CHECK_EQ(b[0], 0x66);
    CHECK_EQ(b[1], 0x55);
    CHECK_EQ(b[10], 0x66);
}

TEST(a_framebuffer_turns_from_columns_to_screen_rows)
{
    enum { W = 4, H = 3 };
    uint8_t fb[W * H * 3] = { 0 }, rgb[W * H * 3];
    uint8_t red[4] = { 0xFF, 0, 0, 0xFF };
    ctr_px_encode(CTR_PX_RGB8, red, fb + 3u * (1u * H + (H - 1u - 0u)));
    ctr_fb_to_rgb(CTR_PX_RGB8, fb, H * 3, W, H, rgb);
    CHECK_EQ(rgb[3 * (0 * W + 1) + 0], 0xFF);
    CHECK_EQ(rgb[3 * (0 * W + 0) + 0], 0);
    CHECK_EQ(rgb[3 * (1 * W + 1) + 0], 0);
}
