/**
 * @file test_nvn_prim.c
 * @brief The primitive modes the host has no topology of (line loop, quads, quad strip, polygon) drawn as lists
 * (nvn_prim_expand): the triangles or lines the console's GPU makes of each, in the winding it gives them, with the
 * provoking vertex of the GL rules in the host's provoking slot, split at primitive restart.
 */
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <string.h>

static uint32_t expand(uint32_t mode, const void *idx, uint32_t itype, uint32_t count, bool restart, bool guest_last,
                       bool host_last, uint32_t *out)
{
    memset(out, 0xee, 4u * 3u * (count + 1));
    return nvn_prim_expand(mode, idx, itype, count, restart, guest_last, host_last, out);
}

static bool same(const uint32_t *a, const uint32_t *b, uint32_t n) { return !memcmp(a, b, 4u * n); }

TEST(nvn_prim_modes_without_a_host_topology_are_the_ones_expanded)
{
    for (uint32_t mode = 0; mode < 16; mode++)
        CHECK_EQ(nvn_prim_expands(mode), mode == NVN_DRAW_LINE_LOOP || mode == NVN_DRAW_QUADS ||
                                             mode == NVN_DRAW_QUAD_STRIP || mode == NVN_DRAW_POLYGON);
    CHECK_EQ(nvn_prim_expand_max(7), 21ull);
}

TEST(nvn_prim_polygon_is_a_fan_from_its_first_vertex_which_provokes)
{
    uint32_t out[64];
    static const uint32_t first[] = { 0, 1, 2, 0, 2, 3, 0, 3, 4 };
    CHECK_EQ(expand(NVN_DRAW_POLYGON, NULL, 0, 5, false, false, false, out), 9u);
    CHECK(same(out, first, 9));
    /* the host's last slot: each triangle turned, winding kept, vertex 0 last */
    static const uint32_t last[] = { 1, 2, 0, 2, 3, 0, 3, 4, 0 };
    CHECK_EQ(expand(NVN_DRAW_POLYGON, NULL, 0, 5, false, true, true, out), 9u);
    CHECK(same(out, last, 9));
    CHECK_EQ(expand(NVN_DRAW_POLYGON, NULL, 0, 5, false, false, true, out), 9u);
    CHECK(same(out, last, 9));
    CHECK_EQ(expand(NVN_DRAW_POLYGON, NULL, 0, 2, false, false, false, out), 0u);
}

TEST(nvn_prim_quads_split_along_v0_v2_with_the_provoking_vertex_in_the_hosts_slot)
{
    uint32_t out[64];
    /* first vertex convention: v0 provokes both triangles */
    static const uint32_t first[] = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
    CHECK_EQ(expand(NVN_DRAW_QUADS, NULL, 0, 9, false, false, false, out), 12u);
    CHECK(same(out, first, 12));
    static const uint32_t first_on_last[] = { 1, 2, 0, 2, 3, 0, 5, 6, 4, 6, 7, 4 };
    CHECK_EQ(expand(NVN_DRAW_QUADS, NULL, 0, 8, false, false, true, out), 12u);
    CHECK(same(out, first_on_last, 12));
    /* last vertex convention: the same split, v3 in the provoking slot of the triangle that has it */
    CHECK_EQ(expand(NVN_DRAW_QUADS, NULL, 0, 8, false, true, true, out), 12u);
    CHECK(same(out, first, 12));
    static const uint32_t last_on_first[] = { 2, 0, 1, 3, 0, 2, 6, 4, 5, 7, 4, 6 };
    CHECK_EQ(expand(NVN_DRAW_QUADS, NULL, 0, 8, false, true, false, out), 12u);
    CHECK(same(out, last_on_first, 12));
}

TEST(nvn_prim_quad_strip_quads_take_the_strip_order_and_provoke_at_2i_plus_3)
{
    uint32_t out[64];
    /* quads (0 1 3 2) and (2 3 5 4); last convention: 3 and 5 provoke */
    static const uint32_t last[] = { 0, 1, 3, 2, 0, 3, 2, 3, 5, 4, 2, 5 };
    CHECK_EQ(expand(NVN_DRAW_QUAD_STRIP, NULL, 0, 7, false, true, true, out), 12u);
    CHECK(same(out, last, 12));
    static const uint32_t first[] = { 0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4 };
    CHECK_EQ(expand(NVN_DRAW_QUAD_STRIP, NULL, 0, 6, false, false, false, out), 12u);
    CHECK(same(out, first, 12));
    static const uint32_t last_on_first[] = { 3, 0, 1, 3, 2, 0, 5, 2, 3, 5, 4, 2 };
    CHECK_EQ(expand(NVN_DRAW_QUAD_STRIP, NULL, 0, 6, false, true, false, out), 12u);
    CHECK(same(out, last_on_first, 12));
    CHECK_EQ(expand(NVN_DRAW_QUAD_STRIP, NULL, 0, 3, false, false, false, out), 0u);
}

TEST(nvn_prim_line_loop_is_its_strip_and_the_closing_segment)
{
    uint32_t out[64];
    static const uint32_t loop[] = { 0, 1, 1, 2, 2, 3, 3, 0 };
    CHECK_EQ(expand(NVN_DRAW_LINE_LOOP, NULL, 0, 4, false, false, false, out), 8u);
    CHECK(same(out, loop, 8));
    /* segments keep their direction whatever the provoking slot: the host's convention must be the guest's */
    CHECK_EQ(expand(NVN_DRAW_LINE_LOOP, NULL, 0, 4, false, true, true, out), 8u);
    CHECK(same(out, loop, 8));
    static const uint32_t two[] = { 0, 1, 1, 0 };
    CHECK_EQ(expand(NVN_DRAW_LINE_LOOP, NULL, 0, 2, false, false, false, out), 4u);
    CHECK(same(out, two, 4));
    CHECK_EQ(expand(NVN_DRAW_LINE_LOOP, NULL, 0, 1, false, false, false, out), 0u);
}

TEST(nvn_prim_indices_of_each_size_are_read_and_restart_starts_a_new_primitive)
{
    uint32_t out[64];
    static const uint16_t i16[] = { 10, 11, 12, 13, 14, 0xffff, 20, 21, 22, 0xffff, 30, 31 };
    static const uint32_t poly[] = { 10, 11, 12, 10, 12, 13, 10, 13, 14, 20, 21, 22 };
    CHECK_EQ(expand(NVN_DRAW_POLYGON, i16, 1, 12, true, false, false, out), 12u);
    CHECK(same(out, poly, 12));
    /* without restart 0xffff is a vertex like any other */
    CHECK_EQ(expand(NVN_DRAW_POLYGON, i16, 1, 6, false, false, false, out), 12u);
    CHECK_EQ(out[11], 0xffffu);
    static const uint8_t i8[] = { 1, 2, 3, 0xff, 4, 5, 6, 7, 8, 9 };
    /* a quad cut short by restart draws nothing; counting starts again after it */
    static const uint32_t quads[] = { 4, 5, 6, 4, 6, 7 };
    CHECK_EQ(expand(NVN_DRAW_QUADS, i8, 0, 10, true, false, false, out), 6u);
    CHECK(same(out, quads, 6));
    static const uint32_t i32[] = { 0x10000, 0x10001, 0x10002, 0xffffffffu, 7, 8, 9 };
    static const uint32_t loops[] = { 0x10000, 0x10001, 0x10001, 0x10002, 0x10002, 0x10000, 7, 8, 8, 9, 9, 7 };
    CHECK_EQ(expand(NVN_DRAW_LINE_LOOP, i32, 2, 7, true, false, false, out), 12u);
    CHECK(same(out, loops, 12));
}

TEST(nvn_prim_expansion_never_writes_past_its_bound)
{
    uint32_t out[3 * 64 + 8];
    for (uint32_t mode = 0; mode < 16; mode++) {
        if (!nvn_prim_expands(mode))
            continue;
        for (uint32_t n = 0; n <= 64; n++) {
            memset(out, 0xee, sizeof out);
            uint32_t got = nvn_prim_expand(mode, NULL, 0, n, false, true, false, out);
            CHECK(got <= nvn_prim_expand_max(n));
            CHECK_EQ(out[nvn_prim_expand_max(n)], 0xeeeeeeeeu);
        }
    }
}

TEST(nvn_prim_what_no_list_repeats_is_named)
{
    nvn_prim_draw d = { .fill = true };
    for (uint32_t mode = 0; mode < 16; mode++)
        CHECK(!nvn_prim_inexact(mode, true, &d));
    d.flat_inputs = true;
    CHECK(nvn_prim_inexact(NVN_DRAW_QUADS, true, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_QUADS, false, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_QUAD_STRIP, true, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_POLYGON, true, &d));
    d = (nvn_prim_draw){ .fill = true, .primitive_id = true };
    CHECK(nvn_prim_inexact(NVN_DRAW_POLYGON, false, &d));
    CHECK(nvn_prim_inexact(NVN_DRAW_QUAD_STRIP, false, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_LINE_LOOP, false, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_TRIANGLES, false, &d));
    d = (nvn_prim_draw){ .fill = false };
    CHECK(nvn_prim_inexact(NVN_DRAW_POLYGON, false, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_LINE_LOOP, false, &d));
    d = (nvn_prim_draw){ .fill = true, .xfb = true };
    CHECK(nvn_prim_inexact(NVN_DRAW_LINE_LOOP, false, &d));
    d = (nvn_prim_draw){ .fill = true, .vertex_atomics = true };
    CHECK(nvn_prim_inexact(NVN_DRAW_QUADS, false, &d));
}
