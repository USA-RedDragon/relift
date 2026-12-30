/** @file test_surface_gfx10.c
 * @brief Independent addrlib tile checks.
 */
#include "surface_gfx10.h"
#include "runner.h"
#include <string.h>

/** @brief Row-major offset folds of the complete 64 KiB tile from AMD
 * gfx10SwizzlePattern.h, Navi1x 16 pipes, 1xaa, slice zero. */
TEST(pm4_gfx10_addrlib_tiles)
{
    const uint64_t hashes[] = { UINT64_C(0x6986008f7247e325), UINT64_C(0x641dea300d3ac325), UINT64_C(0xdb4f0efb9b912325),
                                UINT64_C(0xb51065f3e906c325), UINT64_C(0xb877537d8f74c325), UINT64_C(0x29676db164fb6325) };
    uint64_t offset;
    const unsigned modes[] = { 27, 24, 24, 27, 27, 24 };
    const unsigned sizes[] = { 4, 4, 2, 8, 16, 1 };
    for (unsigned i = 0; i < sizeof hashes / sizeof *hashes; i++) {
        unsigned mode = modes[i], bytes = sizes[i];
        unsigned height = bytes == 1 ? 256 : bytes >= 8 ? 64 : 128, width = 65536 / height / bytes;
        uint64_t hash = UINT64_C(14695981039346656037);
        for (unsigned y = 0; y < height; y++) {
            for (unsigned x = 0; x < width; x++) {
                CHECK(rl_orbis_gfx10_offset(mode, bytes, width, x, y, 0, &offset));
                hash = (hash ^ offset) * UINT64_C(1099511628211);
            }
        }
        CHECK(hash == hashes[i]);
        CHECK(rl_orbis_gfx10_offset(mode, bytes, 3 * width, width, height, 0xCF, &offset));
        CHECK(offset == (bytes == 8 ? 0x4C700 : bytes == 16 ? 0x4C300 : 0x4CF00));
    }
    CHECK(!rl_orbis_gfx10_offset(27, 4, 130, 0, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_offset(27, 4, 128, 128, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_offset(27, 4, 128, 0, 0, 16, &offset));
    CHECK(!rl_orbis_gfx10_offset(27, 3, 256, 0, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_offset(26, 4, 128, 0, 0, 0, &offset));
}

/** @brief AMD PAL c5e800072a32 and Mesa d31140da86c6 gfx10SwizzlePattern.h,
 * Navi1x 16 pipes, slice zero. Fold each PATINFO-expanded address in tile
 * (1,1) of a three-tile pitch, row major, with external XOR 0x89 for X modes. */
TEST(pm4_gfx10_addrlib_nonzero_tile)
{
    static const struct { uint32_t mode, bytes, width, height; uint64_t expected; } cases[] = {
        { 27, 1, 256, 256, UINT64_C(0x00b1d5e1df134325) },
        { 24, 1, 256, 256, UINT64_C(0xc686995931f2e325) },
        { 24, 2, 256, 128, UINT64_C(0x75dbfd8057212325) },
        { 27, 8, 128, 64, UINT64_C(0x868e48f66ceb8325) },
        { 27, 16, 64, 64, UINT64_C(0x05e5e18a9d1f4325) },
        { 5, 2, 64, 32, UINT64_C(0xdb8c04e07961ab25) },
        { 5, 8, 32, 16, UINT64_C(0x911ce985f79ddb25) },
        { 5, 16, 16, 16, UINT64_C(0xdb343bd900726f25) },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        uint32_t mode = cases[i].mode, bytes = cases[i].bytes, w = cases[i].width, h = cases[i].height;
        rl_orbis_gfx10_layout layout;
        if (mode != RL_ORBIS_4KB_S)
            CHECK(rl_orbis_gfx10_layout_init(&layout, mode, bytes, 3 * w, 0x89));
        uint64_t hash = UINT64_C(14695981039346656037);
        for (uint32_t y = h; y < 2 * h; y++) {
            for (uint32_t x = w; x < 2 * w; x++) {
                uint64_t offset;
                if (mode == RL_ORBIS_4KB_S) {
                    CHECK(rl_orbis_gfx10_4kb_s_2d_offset(bytes, 3 * w, x, y, &offset));
                } else {
                    CHECK(rl_orbis_gfx10_address(&layout, x, y, &offset));
                }
                hash = (hash ^ offset) * UINT64_C(1099511628211);
            }
        }
        CHECK_EQ(hash, cases[i].expected);
    }
}

TEST(pm4_gfx10_transfer_offsets)
{
    const unsigned modes[] = { 27, 24, 24, 27, 27, 24 };
    const unsigned sizes[] = { 4, 4, 2, 8, 16, 1 };
    rl_orbis_gfx10_layout layout;
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        uint32_t mode = modes[i], bytes = sizes[i];
        uint32_t height = bytes == 1 ? 256 : bytes >= 8 ? 64 : 128, width = 65536 / height / bytes;
        for (unsigned mask = 0; mask <= 0xcf; mask++) {
            if (mask & ~0xcfu)
                continue;
            uint32_t pitch = width * (1 + mask % 5);
            CHECK(rl_orbis_gfx10_layout_init(&layout, mode, bytes, pitch, mask));
            for (unsigned y = 0; y < 256; y++) {
                for (unsigned x = 0; x < 256; x++) {
                    uint64_t slow, fast;
                    CHECK(rl_orbis_gfx10_offset(mode, bytes, pitch, x % pitch, y, mask, &slow));
                    CHECK(rl_orbis_gfx10_address(&layout, x % pitch, y, &fast));
                    CHECK_EQ(fast, slow);
                }
            }
            uint64_t slow = 0, fast = 0;
            CHECK(!rl_orbis_gfx10_address(&layout, pitch, 0, &fast));
            pitch = UINT32_MAX - (width - 1);
            CHECK(rl_orbis_gfx10_layout_init(&layout, mode, bytes, pitch, mask));
            CHECK_EQ(rl_orbis_gfx10_offset(mode, bytes, pitch, pitch - 1, UINT32_MAX, mask, &slow),
                     rl_orbis_gfx10_address(&layout, pitch - 1, UINT32_MAX, &fast));
            CHECK_EQ(fast, slow);
        }
        CHECK(!rl_orbis_gfx10_layout_init(&layout, mode, bytes, width - 1, 0));
        CHECK(!rl_orbis_gfx10_layout_init(&layout, mode, bytes, width, 0x10));
    }
}

TEST(pm4_gfx10_64kb_detile_all_formats)
{
    static uint8_t tile[65536], expected[65536 + 256], actual[65536 + 256];
    static uint8_t stored[65536], scalar[65536];
    const uint32_t modes[] = { 27, 27, 27, 27, 24, 24, 24 };
    const uint32_t sizes[] = { 1, 4, 8, 16, 1, 2, 4 };
    for (unsigned i = 0; i < sizeof tile; i++)
        tile[i] = (uint8_t)(i ^ (i >> 6) ^ (i >> 13));
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        uint32_t mode = modes[i], bytes = sizes[i];
        uint32_t th = bytes == 1 ? 256 : bytes >= 8 ? 64 : 128, tw = 65536 / th / bytes;
        size_t stride = tw * bytes + 1;
        for (unsigned edge = 0; edge < tw + 64; edge++) {
            unsigned w = 1 + edge % tw;
            unsigned h = w == tw ? th : th - w % th;
            uint32_t mask = edge & 0xcfu;
            if (edge >= tw) {
                unsigned n = edge - tw;
                mask = (n & 15u) | ((n & 48u) << 2);
                w = tw - n % 8;
                h = th - n % 17;
            }
            rl_orbis_gfx10_layout layout;
            CHECK(rl_orbis_gfx10_layout_init(&layout, mode, bytes, 3 * tw, mask));
            unsigned tiles = edge < tw ? 1 : 4;
            for (unsigned t = 0; t < tiles; t++) {
                unsigned left = (t & 1u) * tw, top = (t >> 1) * th;
                uint64_t start;
                CHECK(rl_orbis_gfx10_address(&layout, left, top, &start));
                memset(expected, 0xb1, sizeof expected);
                memset(actual, 0xb1, sizeof actual);
                memset(stored, 0x73, sizeof stored);
                memset(scalar, 0x73, sizeof scalar);
                for (unsigned y = 0; y < h; y++) {
                    for (unsigned x = 0; x < w; x++) {
                        uint64_t off;
                        CHECK(rl_orbis_gfx10_offset(mode, bytes, 3 * tw, x + left, y + top, mask, &off));
                        memcpy(expected + y * stride + x * bytes, tile + (off & 65535), bytes);
                        memcpy(scalar + (off & 65535), tile + (y * tw + x) * bytes, bytes);
                    }
                }
                rl_orbis_gfx10_detile_64kb(&layout, actual, stride, tile, w, h, mode, bytes, (uint16_t)start);
                CHECK(!memcmp(actual, expected, sizeof expected));
                rl_orbis_gfx10_tile_64kb(&layout, stored, tile, tw * bytes, w, h, mode, bytes, (uint16_t)start);
                CHECK(!memcmp(stored, scalar, sizeof stored));
            }
        }
    }
}

TEST(pm4_gfx10_rgba8_block_transfers)
{
    static uint8_t linear[131072], block[65536], expected[65536], back[131072];
    for (unsigned i = 0; i < sizeof linear; i++)
        linear[i] = (uint8_t)(i ^ (i >> 8) ^ (i >> 16));
    for (unsigned edge = 1; edge <= 128; edge++) {
        unsigned w = edge, h = edge == 128 ? 128 : 129 - edge;
        uint32_t mask = edge & 0xcf;
        rl_orbis_gfx10_layout layout;
        CHECK(rl_orbis_gfx10_layout_init(&layout, 27, 4, 384, mask));
        memset(expected, 0x5a, sizeof expected);
        memset(block, 0x5a, sizeof block);
        memset(back, 0x81, sizeof back);
        for (unsigned y = 0; y < h; y++) {
            for (unsigned x = 0; x < w; x++) {
                uint64_t offset;
                CHECK(rl_orbis_gfx10_offset(27, 4, 384, x + 128, y + 128, mask, &offset));
                memcpy(expected + (offset & 65535), linear + y * 1024 + x * 4, 4);
            }
        }
        rl_orbis_gfx10_tile_rgba8(&layout, block, linear, 1024, w, h);
        CHECK(!memcmp(block, expected, sizeof block));
        rl_orbis_gfx10_detile_rgba8(&layout, back, 1024, expected, w, h);
        for (unsigned row = 0; row < 128; row++) {
            unsigned bytes = row < h ? w * 4 : 0;
            CHECK(!memcmp(back + row * 1024, linear + row * 1024, bytes));
            for (unsigned x = bytes; x < 1024; x++)
                CHECK_EQ(back[row * 1024 + x], 0x81);
        }
    }
}
