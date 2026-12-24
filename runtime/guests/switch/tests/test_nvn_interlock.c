/**
 * @file test_nvn_interlock.c
 * @brief The exact fallback of a fragment program's ordered pixel lock on a device without
 * fragmentShaderPixelInterlock: the primitives of a draw, one tuple each in the host's own vertex order
 * (nvn_interlock_prims), what the fallback refuses (nvn_interlock_refuse) and the RELIFT_NVN_INTERLOCK setting.
 */
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <string.h>

static uint32_t prims(VkPrimitiveTopology t, const void *idx, uint32_t itype, uint32_t first, uint32_t count,
                      bool restart, uint32_t marker, bool last, uint32_t *out)
{
    memset(out, 0xee, 4u * 3u * (count + 1));
    return nvn_interlock_prims(t, idx, itype, first, count, restart, marker, last, out);
}

TEST(nvn_interlock_sizes)
{
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_POINT_LIST), 1u);
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_LINE_LIST), 2u);
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_LINE_STRIP), 2u);
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST), 3u);
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP), 3u);
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN), 3u);
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY), 0u);
    CHECK_EQ(nvn_interlock_size(VK_PRIMITIVE_TOPOLOGY_PATCH_LIST), 0u);
}

TEST(nvn_interlock_list_drops_a_partial_primitive)
{
    uint32_t out[32];
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, NULL, 0, 10, 8, false, 0, false, out), 2u);
    const uint32_t want[] = { 10, 11, 12, 13, 14, 15 };
    CHECK(!memcmp(out, want, sizeof want));
    CHECK_EQ(out[6], 0xeeeeeeeeu);
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_POINT_LIST, NULL, 0, 3, 2, false, 0, false, out), 2u);
    CHECK_EQ(out[0], 3u);
    CHECK_EQ(out[1], 4u);
}

TEST(nvn_interlock_strip_keeps_each_triangles_order)
{
    uint32_t out[32];
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, NULL, 0, 0, 5, false, 0, false, out), 3u);
    const uint32_t first[] = { 0, 1, 2, 1, 3, 2, 2, 3, 4 };
    CHECK(!memcmp(out, first, sizeof first));
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, NULL, 0, 0, 5, false, 0, true, out), 3u);
    const uint32_t last[] = { 0, 1, 2, 2, 1, 3, 2, 3, 4 };
    CHECK(!memcmp(out, last, sizeof last));
}

TEST(nvn_interlock_restart_ends_a_strip_and_its_parity)
{
    const uint16_t idx[] = { 5, 6, 7, 8, 0xffff, 9, 10, 11, 12 };
    uint32_t out[48];
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, idx, 1, 0, 9, true, 0xffffffffu, false, out), 4u);
    const uint32_t want[] = { 5, 6, 7, 6, 8, 7, 9, 10, 11, 10, 12, 11 };
    CHECK(!memcmp(out, want, sizeof want));
    const uint32_t wide[] = { 1, 2, 0xffffffffu, 4 };
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, wide, 2, 0, 4, false, 0xffffffffu, false, out), UINT32_MAX);
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, wide, 2, 0, 4, true, 0xffffffffu, false, out), 0u);
}

TEST(nvn_interlock_fan_keeps_its_centre)
{
    const uint32_t idx[] = { 1, 2, 3, 4, 7, 9, 10, 11 };
    uint32_t out[48];
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, idx, 2, 0, 8, true, 7, false, out), 3u);
    const uint32_t want[] = { 1, 2, 3, 1, 3, 4, 9, 10, 11 };
    CHECK(!memcmp(out, want, sizeof want));
}

TEST(nvn_interlock_line_strip_and_list_restart)
{
    const uint8_t idx[] = { 1, 2, 3, 0xff, 4, 5, 6, 7 };
    uint32_t out[48];
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, idx, 0, 0, 8, true, 0xff, false, out), 5u);
    const uint32_t strip[] = { 1, 2, 2, 3, 4, 5, 5, 6, 6, 7 };
    CHECK(!memcmp(out, strip, sizeof strip));
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_LINE_LIST, idx, 0, 0, 8, true, 0xff, false, out), 3u);
    const uint32_t list[] = { 1, 2, 4, 5, 6, 7 };
    CHECK(!memcmp(out, list, sizeof list));
}

TEST(nvn_interlock_first_index_offsets_the_reads)
{
    const uint16_t idx[] = { 9, 9, 1, 2, 3 };
    uint32_t out[16];
    CHECK_EQ(prims(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, idx, 1, 2, 3, false, 0, false, out), 1u);
    CHECK_EQ(out[0], 1u);
    CHECK_EQ(out[2], 3u);
}

TEST(nvn_interlock_refuses_what_it_cannot_order)
{
    nvn_interlock_draw d = { .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    CHECK(nvn_interlock_refuse(&d) == NULL);
    nvn_interlock_draw e = d;
    e.geometry = true;
    CHECK(nvn_interlock_refuse(&e) != NULL);
    e = d;
    e.tessellation = true;
    CHECK(nvn_interlock_refuse(&e) != NULL);
    e = d;
    e.primitive_id = true;
    CHECK(strstr(nvn_interlock_refuse(&e), "PrimitiveId") != NULL);
    e = d;
    e.feedback = true;
    CHECK(nvn_interlock_refuse(&e) != NULL);
    e = d;
    e.counting = true;
    CHECK(nvn_interlock_refuse(&e) != NULL);
    e = d;
    e.depth_bounds = true;
    CHECK(nvn_interlock_refuse(&e) != NULL);
    e = d;
    e.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    CHECK(nvn_interlock_refuse(&e) != NULL);
}

TEST(nvn_interlock_setting)
{
    CHECK_EQ(nvn_interlock_mode(NULL), NVN_INTERLOCK_AUTO);
    CHECK_EQ(nvn_interlock_mode("auto"), NVN_INTERLOCK_AUTO);
    CHECK_EQ(nvn_interlock_mode("fallback"), NVN_INTERLOCK_FALLBACK);
    CHECK_EQ(nvn_interlock_mode("junk"), NVN_INTERLOCK_AUTO);
}
