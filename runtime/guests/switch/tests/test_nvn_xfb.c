/**
 * @file test_nvn_xfb.c
 * @brief Transform feedback: what the replay keeps of the buffer binds, and the memory path's packing of the records a
 * capturing program wrote (nvn_xfb_pack) as the hardware streams the vertices out.
 */
#include "nvn/nvn_gs_table.h"
#include "nvn/nvn_module.h"
#include "tc.h"

#include <string.h>

TEST(nvn_xfb_records_pack_in_slot_order_with_only_the_selected_words)
{
    static nvn_module m;
    memset(&m, 0, sizeof m);
    memset(m.xfb_select, 0xff, sizeof m.xfb_select);
    m.xfb_mask = 1;
    m.xfb_stride[0] = 12;
    m.xfb_record = 16;
    m.xfb_select[0][0] = 0x20;
    m.xfb_select[0][2] = 0x22;
    uint8_t scratch[4 * 16];
    memset(scratch, 0, sizeof scratch);
    for (uint32_t s = 0; s < 4; s++) {
        for (uint32_t w = 0; w < 3; w++)
            rl_st32(scratch, 16 * s + 4 * w, 100 * s + w);
        rl_st32(scratch, 16 * s + 12, s != 1);
    }
    uint8_t buf[64];
    memset(buf, 0xee, sizeof buf);
    uint8_t *dst[4] = { buf, NULL, NULL, NULL };
    uint64_t size[4] = { 32, 0, 0, 0 };
    uint32_t count[4] = { 4, 0, 0, 0 };
    nvn_xfb_pack(&m, scratch, 4, dst, size, count);
    CHECK_EQ(count[0], 28u);
    CHECK_EQ(rl_ld32(buf, 0), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(buf, 4), 0u);
    CHECK_EQ(rl_ld32(buf, 8), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(buf, 12), 2u);
    CHECK_EQ(rl_ld32(buf, 16), 200u);
    CHECK_EQ(rl_ld32(buf, 20), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(buf, 24), 202u);
    CHECK_EQ(rl_ld32(buf, 28), 0xeeeeeeeeu);
}

/** Packs five slots of one strip, whose words hold the vertex number and the last word its position plus one. */
static uint32_t pack_strip(uint32_t topology, const uint32_t pos[5], uint32_t out[16])
{
    static nvn_module m;
    memset(&m, 0, sizeof m);
    memset(m.xfb_select, 0xff, sizeof m.xfb_select);
    m.xfb_mask = 1;
    m.xfb_stride[0] = 4;
    m.xfb_record = 8;
    m.xfb_topology = topology;
    m.xfb_select[0][0] = 0x20;
    uint8_t scratch[5 * 8];
    for (uint32_t s = 0; s < 5; s++) {
        rl_st32(scratch, 8 * s, s);
        rl_st32(scratch, 8 * s + 4, pos[s]);
    }
    uint8_t buf[64];
    uint8_t *dst[4] = { buf, NULL, NULL, NULL };
    uint64_t size[4] = { sizeof buf, 0, 0, 0 };
    uint32_t count[4] = { 0, 0, 0, 0 };
    nvn_xfb_pack(&m, scratch, 5, dst, size, count);
    for (uint32_t i = 0; i < count[0] / 4; i++)
        out[i] = rl_ld32(buf, 4 * i);
    return count[0] / 4;
}

TEST(nvn_xfb_line_strips_capture_a_line_from_each_vertex_past_the_first)
{
    const uint32_t pos[5] = { 1, 2, 3, 1, 2 };
    uint32_t v[16];
    CHECK_EQ(pack_strip(6, pos, v), 6u);
    const uint32_t want[6] = { 0, 1, 1, 2, 3, 4 };
    for (uint32_t i = 0; i < 6; i++)
        CHECK_EQ(v[i], want[i]);
}

TEST(nvn_xfb_triangle_strips_capture_odd_triangles_with_their_last_two_vertices_swapped)
{
    const uint32_t pos[5] = { 1, 2, 3, 4, 5 };
    uint32_t v[16];
    CHECK_EQ(pack_strip(7, pos, v), 9u);
    const uint32_t want[9] = { 0, 1, 2, 1, 3, 2, 2, 3, 4 };
    for (uint32_t i = 0; i < 9; i++)
        CHECK_EQ(v[i], want[i]);
}

TEST(nvn_gs_table_orders_the_vertices_of_each_input_primitive)
{
    CHECK_EQ(nvn_gs_vertex_at(5, 1, 1, 8), 3u);
    CHECK_EQ(nvn_gs_vertex_at(5, 1, 2, 8), 2u);
    CHECK_EQ(nvn_gs_vertex_at(6, 2, 2, 8), 0u);
    /* measured on the RTX 3090 for a strip of 12 vertices: primitive 0 (0,1,2,6,4,3), 1 (2,5,6,8,4,0), 3 (6,9,10,11,8,4) */
    const uint32_t p0[6] = { 0, 1, 2, 6, 4, 3 }, p1[6] = { 2, 5, 6, 8, 4, 0 }, p3[6] = { 6, 9, 10, 11, 8, 4 };
    for (uint32_t k = 0; k < 6; k++) {
        CHECK_EQ(nvn_gs_vertex_at(13, 0, k, 12), p0[k]);
        CHECK_EQ(nvn_gs_vertex_at(13, 1, k, 12), p1[k]);
        CHECK_EQ(nvn_gs_vertex_at(13, 3, k, 12), p3[k]);
    }
}

TEST(nvn_xfb_binds_are_kept_until_a_draw_reads_them)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r = { .st = &st };
    nvn_cmd e = { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 2, 0x10000, 0x400 } };
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    CHECK_EQ(st.xfb.addr[2], 0x10000u);
    CHECK_EQ(st.xfb.size[2], 0x400u);
    nvn_cmd z = { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 2, 0, 0x400 } };
    CHECK_EQ(nvn_draw_cmd(&r, &z), RL_OK);
    CHECK_EQ(st.xfb.size[2], 0u);
}
