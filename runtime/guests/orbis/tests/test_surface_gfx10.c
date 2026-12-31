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

/** @brief Slice-zero basis vectors transposed from PAL c5e800072a32 and Mesa
 * d31140da86c6 gfx10SwizzlePattern.h, PATINFO 20..24 and 4K_S. Include
 * coordinate bits above the tile boundary, notably X6/Y6 on wide R_X. */
TEST(pm4_gfx10_private_level)
{
    static const struct {
        uint32_t mode, format, bytes, tw, th;
        uint16_t x[8], y[8];
    } cases[] = {
        { 27, 1, 1, 256, 256,
          { 0x0001, 0x0002, 0x0004, 0x0140, 0x0200, 0x0800, 0x2400, 0x8000 },
          { 0x0010, 0x0008, 0x0020, 0x0100, 0x0280, 0x0400, 0x1800, 0x4000 } },
        { 27, 7, 2, 256, 128,
          { 0x0002, 0x0004, 0x0008, 0x0180, 0x0200, 0x0800, 0x2400, 0x8000 },
          { 0x0010, 0x0020, 0x0040, 0x0100, 0x1200, 0x0400, 0x4800, 0x0000 } },
        { 27, 20, 4, 128, 128,
          { 0x0004, 0x0008, 0x0080, 0x0100, 0x2200, 0x0800, 0x8400, 0x0000 },
          { 0x0010, 0x0020, 0x0040, 0x1100, 0x0200, 0x0400, 0x4800, 0x0000 } },
        { 27, 71, 8, 128, 64,
          { 0x0008, 0x0020, 0x0040, 0x2100, 0x0200, 0x0800, 0x8400, 0x0000 },
          { 0x0010, 0x0080, 0x1000, 0x0100, 0x4200, 0x0400, 0x0800, 0x0000 } },
        { 27, 77, 16, 64, 64,
          { 0x0010, 0x0040, 0x2000, 0x0100, 0x8200, 0x0800, 0x0400, 0x0000 },
          { 0x0020, 0x0080, 0x1000, 0x4100, 0x0200, 0x0400, 0x0800, 0x0000 } },
        { 5, 1, 1, 64, 64,
          { 0x0001, 0x0002, 0x0004, 0x0008, 0x0200, 0x0800, 0x0000, 0x0000 },
          { 0x0010, 0x0020, 0x0040, 0x0080, 0x0100, 0x0400, 0x0000, 0x0000 } },
        { 5, 7, 2, 64, 32,
          { 0x0002, 0x0004, 0x0008, 0x0080, 0x0200, 0x0800, 0x0000, 0x0000 },
          { 0x0010, 0x0020, 0x0040, 0x0100, 0x0400, 0x0000, 0x0000, 0x0000 } },
        { 5, 20, 4, 32, 32,
          { 0x0004, 0x0008, 0x0080, 0x0200, 0x0800, 0x0000, 0x0000, 0x0000 },
          { 0x0010, 0x0020, 0x0040, 0x0100, 0x0400, 0x0000, 0x0000, 0x0000 } },
        { 5, 71, 8, 32, 16,
          { 0x0008, 0x0040, 0x0080, 0x0200, 0x0800, 0x0000, 0x0000, 0x0000 },
          { 0x0010, 0x0020, 0x0100, 0x0400, 0x0000, 0x0000, 0x0000, 0x0000 } },
        { 5, 77, 16, 16, 16,
          { 0x0040, 0x0080, 0x0200, 0x0800, 0x0000, 0x0000, 0x0000, 0x0000 },
          { 0x0010, 0x0020, 0x0100, 0x0400, 0x0000, 0x0000, 0x0000, 0x0000 } },
    };
    static uint8_t pinned[262145], packed[262145], expected[262145], linear[262145], back[262145];
    for (size_t i = 0; i < sizeof pinned; i++)
        pinned[i] = (uint8_t)(i ^ (i >> 8) ^ (i >> 16));
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        uint32_t tw = cases[i].tw, th = cases[i].th, bytes = cases[i].bytes;
        size_t tile = tw * th * bytes, size = 4 * tile;
        rl_orbis_gfx10_view v = {
            .address = (UINT64_C(1) << 48) - size, .format = cases[i].format,
            .width = tw + 7, .height = th + 3, .mode = cases[i].mode,
            .pipe_bank_xor = cases[i].mode == 27 ? 0x89 : 0
        };
        rl_orbis_gfx10_level level;
        CHECK(!rl_orbis_gfx10_describe(&v, size, &level));
        CHECK_EQ(level.pitch, 2 * tw * bytes);
        CHECK_EQ(level.rows, 2 * th);
        CHECK_EQ(level.slice_stride, size);
        CHECK_EQ(level.bytes, bytes);
        CHECK_EQ(level.view.format, v.format);
        size_t stride = v.width * bytes + 3, end = stride * v.height - 3;
        memset(linear, 0x93, sizeof linear);
        memset(back, 0x93, sizeof back);
        memcpy(expected, pinned, sizeof pinned);
        memcpy(packed, pinned, sizeof pinned);
        CHECK(!rl_orbis_gfx10_gather(&level, pinned, size - 1, linear, end, stride));
        CHECK(!rl_orbis_gfx10_gather(&level, pinned, size, linear, end - 1, stride));
        CHECK(!memcmp(linear, back, sizeof back));
        CHECK(rl_orbis_gfx10_gather(&level, pinned, size, linear, end, stride));
        for (unsigned y = 0; y < v.height; y++) {
            for (unsigned x = 0; x < v.width; x++) {
                unsigned low = v.pipe_bank_xor << 8;
                for (unsigned bit = 0; bit < 8; bit++) {
                    if (x & (1u << bit))
                        low ^= cases[i].x[bit];
                    if (y & (1u << bit))
                        low ^= cases[i].y[bit];
                }
                size_t off = (2 * (y / th) + x / tw) * tile + low;
                size_t at = y * stride + x * bytes;
                memcpy(back + at, pinned + off, bytes);
                if ((x + y) % 5)
                    expected[off] ^= 0xbd;
            }
        }
        CHECK(!memcmp(linear, back, sizeof back));
        for (unsigned y = 0; y < v.height; y++) {
            for (unsigned x = 0; x < v.width; x++) {
                if ((x + y) % 5)
                    linear[y * stride + x * bytes] ^= 0xbd;
            }
        }
        CHECK(!rl_orbis_gfx10_scatter(&level, linear, end, stride, packed, size - 1));
        CHECK(!rl_orbis_gfx10_scatter(&level, linear, end - 1, stride, packed, size));
        CHECK(!memcmp(packed, pinned, sizeof packed));
        CHECK(rl_orbis_gfx10_scatter(&level, linear, end, stride, packed, size));
        CHECK(!memcmp(packed, expected, sizeof expected));
        CHECK(rl_orbis_gfx10_gather(&level, packed, size, back, end, stride));
        CHECK(!memcmp(back, linear, sizeof linear));
        CHECK(rl_orbis_gfx10_describe(&v, size - 1, &level));
        v.address += tile;
        CHECK(rl_orbis_gfx10_describe(&v, size, &level));
    }
}

TEST(pm4_gfx10_private_layout_limits)
{
    rl_orbis_gfx10_view v = { .address = 65536, .format = 20, .mode = 5, .width = 1, .height = 1 };
    rl_orbis_gfx10_level level;
    CHECK(!rl_orbis_gfx10_describe(&v, 4096, &level));
    uint8_t data[4096] = { 0 }, pixel[4] = { 0 };
    CHECK(!rl_orbis_gfx10_gather(&level, data, sizeof data, NULL, 4, 4));
    CHECK(!rl_orbis_gfx10_scatter(&level, pixel, 4, 3, data, 4096));
    v.height = 2;
    CHECK(!rl_orbis_gfx10_describe(&v, 4096, &level));
    CHECK(!rl_orbis_gfx10_scatter(&level, pixel, sizeof pixel, SIZE_MAX, data, 4096));
    v.pipe_bank_xor = 1;
    CHECK(rl_orbis_gfx10_describe(&v, 4096, &level));
    v.mode = 27;
    v.pipe_bank_xor = 16;
    CHECK(rl_orbis_gfx10_describe(&v, 65536, &level));
    v.pipe_bank_xor = 0;
    v.mip = true;
    CHECK(!strcmp(rl_orbis_gfx10_describe(&v, 65536, &level), "image_mip_tail"));
    v.mip = false;
    v.array = true;
    CHECK(!strcmp(rl_orbis_gfx10_describe(&v, 65536, &level), "image_array"));
    v.array = false;
    v.volume = true;
    CHECK(!strcmp(rl_orbis_gfx10_describe(&v, 65536, &level), "image_3d"));
    v.volume = false;
    v.dcc = true;
    CHECK(!strcmp(rl_orbis_gfx10_describe(&v, 65536, &level), "image_dcc"));
    v.dcc = false;
    v.htile = true;
    CHECK(!strcmp(rl_orbis_gfx10_describe(&v, 65536, &level), "image_htile"));
    v.htile = false;
    v.address++;
    CHECK(rl_orbis_gfx10_describe(&v, 65536, &level));
    v.address--;
    v.width = 16385;
    CHECK(rl_orbis_gfx10_describe(&v, SIZE_MAX, &level));
    v.width = 1;
    v.mode = 24;
    CHECK(rl_orbis_gfx10_describe(&v, 65536, &level));
    v.mode = 27;
    v.format = 0;
    CHECK(rl_orbis_gfx10_describe(&v, 65536, &level));
}
