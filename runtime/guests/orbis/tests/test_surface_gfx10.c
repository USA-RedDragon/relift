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
    CHECK(!rl_orbis_gfx10_offset(27, 2, 256, 0, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_offset(26, 4, 128, 0, 0, 0, &offset));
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
