/**
 * @file test_nvn_z24s8.c
 * @brief The guest texels of NVN DEPTH24_STENCIL8 (Z24S8: depth in bits 31:8, stencil in bits 7:0 of a little-endian
 * word) split into and joined from the planes of a Vulkan copy of each aspect, for D24S8 and D32 float hosts.
 */
#include "nvn/nvn_priv.h"
#include "runner.h"

#include <math.h>
#include <string.h>

static const uint8_t guest[12] = { 0x5a, 0xef, 0xcd, 0xab, 0x00, 0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00 };

TEST(nvn_z24s8_split_puts_depth_low_and_stencil_apart)
{
    uint8_t depth[12], stencil[3];
    memset(depth, 0xee, sizeof depth);
    nvn_z24s8_split(guest, 3, false, depth, stencil);
    static const uint8_t want[12] = { 0xef, 0xcd, 0xab, 0x00, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00 };
    CHECK(!memcmp(depth, want, sizeof want));
    CHECK_EQ(stencil[0], 0x5a);
    CHECK_EQ(stencil[1], 0x00);
    CHECK_EQ(stencil[2], 0x7f);
}

TEST(nvn_z24s8_join_ignores_the_unspecified_depth_byte)
{
    static const uint8_t depth[12] = { 0xef, 0xcd, 0xab, 0x99, 0xff, 0xff, 0xff, 0x12, 0x00, 0x00, 0x00, 0xff };
    static const uint8_t stencil[3] = { 0x5a, 0x00, 0x7f };
    uint8_t texels[12];
    memset(texels, 0xee, sizeof texels);
    nvn_z24s8_join(depth, stencil, 3, false, texels);
    CHECK(!memcmp(texels, guest, sizeof guest));
}

TEST(nvn_z24s8_float_host_holds_the_normalized_depth)
{
    uint8_t depth[12], stencil[3];
    nvn_z24s8_split(guest, 3, true, depth, stencil);
    float f[3];
    memcpy(f, depth, sizeof f);
    CHECK(f[0] == (float)(0xabcdef / 16777215.0));
    CHECK(f[1] == 1.0f);
    CHECK(f[2] == 0.0f);
    CHECK_EQ(stencil[0], 0x5a);
    CHECK_EQ(stencil[2], 0x7f);
    uint8_t texels[12];
    nvn_z24s8_join(depth, stencil, 3, true, texels);
    CHECK(!memcmp(texels, guest, sizeof guest));
}

TEST(nvn_z24s8_float_host_clamps_out_of_range_depth)
{
    const float f[4] = { -0.25f, 2.0f, NAN, 0.5f };
    static const uint8_t stencil[4] = { 1, 2, 3, 4 };
    uint8_t depth[16], texels[16];
    memcpy(depth, f, sizeof f);
    nvn_z24s8_join(depth, stencil, 4, true, texels);
    uint32_t w[4];
    memcpy(w, texels, sizeof w);
    CHECK_EQ(w[0], 0x00000001u);
    CHECK_EQ(w[1], 0xffffff02u);
    CHECK_EQ(w[2], 0x00000003u);
    CHECK_EQ(w[3], 0x80000004u);
}

TEST(nvn_z24s8_float_host_round_trips_every_depth)
{
    enum { N = 4096 };
    static uint8_t texels[N * 4], back[N * 4], depth[N * 4], stencil[N];
    uint32_t bad = 0;
    for (uint32_t base = 0; base < 1u << 24 && !bad; base += N) {
        for (uint32_t i = 0; i < N; i++) {
            uint32_t w = (base + i) << 8 | (i & 0xff);
            memcpy(texels + 4 * i, &w, 4);
        }
        nvn_z24s8_split(texels, N, true, depth, stencil);
        nvn_z24s8_join(depth, stencil, N, true, back);
        bad = memcmp(texels, back, sizeof back) ? base + 1 : 0;
    }
    CHECK_EQ(bad, 0u);
}
