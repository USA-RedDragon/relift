/**
 * @file test_nvn_prim.c
 * @brief The primitive modes the host has no topology of (line loop, quads, quad strip, polygon) drawn as lists
 * (nvn_prim_expand): the triangles or lines the console's GPU makes of each, in the winding it gives them, with the
 * provoking vertex of the GL rules in the host's provoking slot, split at primitive restart.
 */
#include "nvn/nvn_index.h"
#include "nvn/nvn_pipe.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <string.h>
#include <sys/mman.h>

/* Reserve address space, not 4 GiB of physical pages. The wrapped low offset is deliberately
 * readable and different, so truncation fails on the value, not on a page fault. */
static void index_past_4g(uint32_t type)
{
    uint64_t boundary = 1ull << 32;
    uint32_t width = 1u << type, i = (uint32_t)(boundary / width);
    uint64_t size = boundary + width;
    uint8_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    p[0] = 0xff;
    p[boundary] = 0x12;
    p[size - 1] = 0x34;
    uint32_t x;
    CHECK(nvn_index_read(p, size, type, i, &x));
    CHECK_EQ(x, type == 1 ? 0x3412u : 0x34000012u);
    CHECK(!nvn_index_read(p, size - 1, type, i, &x));
    CHECK(!nvn_index_read(p, size, type, i + 1, &x));
    CHECK_EQ(munmap(p, size), 0);
}

TEST(nvn_index_read_halfwords_past_4g) { index_past_4g(1); }
TEST(nvn_index_read_words_past_4g) { index_past_4g(2); }

TEST(nvn_index_read_rejects_short_and_invalid_spans)
{
    const uint8_t bytes[] = { 1, 2, 3, 4, 5 };
    uint32_t x;
    CHECK(nvn_index_read(bytes + 1, 4, 2, 0, &x));
    CHECK_EQ(x, 0x05040302u);
    CHECK(!nvn_index_read(bytes, 3, 2, 0, &x));
    CHECK(!nvn_index_read(bytes, 0, 0, 0, &x));
    CHECK(!nvn_index_read(bytes, sizeof bytes, 3, 0, &x));
}

TEST(nvn_index_read_object_motion_uses_the_declared_width)
{
    const uint8_t raw[] = { 0xff, 1, 0, 0, 0, 2, 0, 0, 1 };
    CHECK_EQ(nvn_objmotion_span(raw + 1, 1, 4, false), 257u);
    CHECK_EQ(nvn_objmotion_span(raw + 1, 2, 2, false), 0x01000003u);
    CHECK_EQ(nvn_objmotion_span(raw + 1, 3, 2, false), 0u);
}

static uint32_t expand(uint32_t mode, const void *idx, uint32_t itype, uint32_t count, bool restart, bool guest_last,
                       bool host_last, uint32_t *out)
{
    memset(out, 0xee, 4u * 3u * (count + 1));
    return nvn_prim_expand_marker(mode, idx, itype, count, restart, 0xffffffffu, guest_last, host_last, out);
}

static bool same(const uint32_t *a, const uint32_t *b, uint32_t n) { return !memcmp(a, b, 4u * n); }

TEST(nvn_prim_modes_without_a_host_topology_are_the_ones_expanded)
{
    for (uint32_t mode = 0; mode < 16; mode++)
        CHECK_EQ(nvn_prim_expands(mode), mode == NVN_DRAW_LINE_LOOP || mode == NVN_DRAW_QUADS ||
                                             mode == NVN_DRAW_QUAD_STRIP || mode == NVN_DRAW_POLYGON);
    CHECK_EQ(nvn_prim_expand_max(7), 21ull);
}

TEST(nvn_prim_modes_route_to_exactly_one_host_path)
{
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    for (uint32_t mode = 0; mode <= NVN_DRAW_PATCHES; mode++) {
        nvn_pipe_key key = { 0 };
        CHECK(nvn_draw_topology(&st, mode, &key) != nvn_prim_expands(mode));
    }
    const uint32_t invalid[] = { NVN_DRAW_PATCHES + 1u, UINT32_MAX };
    nvn_pipe_key key = { 0 };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        CHECK(!nvn_draw_topology(&st, invalid[i], &key));
        CHECK(!nvn_prim_expands(invalid[i]));
    }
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
    unsigned checked_modes = 0;
    for (uint32_t mode = 0; mode < 16; mode++) {
        if (!nvn_prim_expands(mode))
            continue;
        checked_modes++;
        for (uint32_t n = 0; n <= 64; n++) {
            memset(out, 0xee, sizeof out);
            uint32_t got = nvn_prim_expand_marker(mode, NULL, 0, n, false, 0xffffffffu, true, false, out);
            CHECK(got <= nvn_prim_expand_max(n));
            CHECK_EQ(out[nvn_prim_expand_max(n)], 0xeeeeeeeeu);
        }
    }
    CHECK(checked_modes != 0);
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
    CHECK(!nvn_prim_inexact(NVN_DRAW_LINE_LOOP, false, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_QUADS, true, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_QUAD_STRIP, true, &d));
    CHECK(!nvn_prim_inexact(NVN_DRAW_POLYGON, true, &d));
    d.flat_inputs = true;
    CHECK(nvn_prim_inexact(NVN_DRAW_QUAD_STRIP, true, &d));
    d = (nvn_prim_draw){ .fill = true, .vertex_atomics = true };
    CHECK(nvn_prim_inexact(NVN_DRAW_QUADS, false, &d));
}

TEST(nvn_prim_restart_command_accepts_custom_markers)
{
    nvn_gfx st = { 0 };
    replay r = { .c = t_boot(NULL), .mem = t_mem(), .st = &st };
    const uint32_t markers[] = { 0x80u, 0x1234u, 0x7f012345u };
    for (unsigned i = 0; i < sizeof markers / sizeof markers[0]; i++) {
        nvn_cmd cmd = { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, markers[i] } };
        CHECK_EQ(nvn_draw_cmd(&r, &cmd), RL_OK);
        CHECK(st.primitive_restart);
        CHECK_EQ(st.restart_index, markers[i]);
        cmd.x[1] = 0;
        CHECK_EQ(nvn_draw_cmd(&r, &cmd), RL_OK);
        CHECK(!st.primitive_restart);
    }
}

static uint32_t expand_at(uint32_t mode, const void *idx, uint32_t itype, uint32_t count, uint32_t marker, uint32_t *out)
{
    memset(out, 0xee, 4u * 3u * (count + 1));
    return nvn_prim_expand_marker(mode, idx, itype, count, true, marker, false, false, out);
}

TEST(nvn_prim_restart_compares_in_the_width_of_the_indices)
{
    uint32_t out[64];
    /* a half-word marker that is not all ones: 0xffff is then an ordinary vertex */
    static const uint16_t h[] = { 1, 2, 3, 0x1234, 0xffff, 5, 6 };
    /* polygon 1,2,3 (one triangle), restart, polygon 0xffff,5,6 (one triangle) */
    static const uint32_t tris[] = { 1, 2, 3, 0xffff, 5, 6 };
    CHECK_EQ(expand_at(NVN_DRAW_POLYGON, h, 1, 7, 0x1234, out), 6u);
    CHECK(same(out, tris, 6));
    /* a byte marker is compared in 8 bits: bits above them in the marker do not matter */
    static const uint8_t b[] = { 1, 2, 3, 0x80, 4, 5, 6 };
    static const uint32_t btris[] = { 1, 2, 3, 4, 5, 6 };
    CHECK_EQ(expand_at(NVN_DRAW_POLYGON, b, 0, 7, 0x80, out), 6u);
    CHECK(same(out, btris, 6));
    CHECK_EQ(expand_at(NVN_DRAW_POLYGON, b, 0, 7, 0xabcd80, out), 6u);
    CHECK(same(out, btris, 6));
    /* the all-ones byte is a vertex when the marker is 0x80 */
    static const uint8_t ones[] = { 0xff, 0xff, 0xff };
    CHECK_EQ(expand_at(NVN_DRAW_POLYGON, ones, 0, 3, 0x80, out), 3u);
    /* 32-bit: an arbitrary marker; two markers in a row and a marker at each end make empty strips */
    static const uint32_t w[] = { 7, 7, 10, 11, 12, 7, 7, 7 };
    static const uint32_t wtris[] = { 10, 11, 12 };
    CHECK_EQ(expand_at(NVN_DRAW_POLYGON, w, 2, 8, 7, out), 3u);
    CHECK(same(out, wtris, 3));
}

TEST(nvn_prim_restart_closes_the_final_loop_once_with_or_without_a_trailing_cut)
{
    const uint32_t idx[] = { 42, 42, 3, 4, 42 };
    const uint32_t expected[] = { 3, 4, 4, 3 };
    for (uint32_t count = 4; count < 6; count++) {
        uint32_t out[15] = { 0 };
        CHECK_EQ(nvn_prim_expand_marker(NVN_DRAW_LINE_LOOP, idx, 2, count, true, 42, false, false, out), 4);
        CHECK(same(out, expected, 4));
        CHECK_EQ(out[4], 0);
    }
}

TEST(nvn_restart_rewrite_makes_the_marker_the_host_sentinel)
{
    uint32_t out[8];
    static const uint16_t h[] = { 1, 0x1234, 0xffff, 2 };
    CHECK(nvn_restart_rewrite(h, 1, 4, 0x1234, out));
    CHECK_EQ(out[0], 1u);
    CHECK_EQ(out[1], 0xffffffffu);
    CHECK_EQ(out[2], 0xffffu);
    CHECK_EQ(out[3], 2u);
    static const uint8_t b[] = { 0xff, 3, 0x80 };
    CHECK(nvn_restart_rewrite(b, 0, 3, 0x80, out));
    CHECK_EQ(out[0], 0xffu);
    CHECK_EQ(out[2], 0xffffffffu);
    static const uint32_t w[] = { 5, 9, 0x10000 };
    CHECK(nvn_restart_rewrite(w, 2, 3, 9, out));
    CHECK_EQ(out[0], 5u);
    CHECK_EQ(out[1], 0xffffffffu);
    CHECK_EQ(out[2], 0x10000u);
    /* a real 32-bit index of all ones cannot be told from the sentinel: the caller must split the draw */
    static const uint32_t clash[] = { 5, 0xffffffffu, 9 };
    CHECK(!nvn_restart_rewrite(clash, 2, 3, 9, out));
    /* but when it is the marker itself it is just a restart */
    CHECK(nvn_restart_rewrite(clash, 2, 3, 0xffffffffu, out));
}
