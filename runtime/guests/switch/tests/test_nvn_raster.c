/**
 * @file test_nvn_raster.c
 * @brief Replay raster commands and check the draw's state before pipeline creation, including limited hosts.
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_pipe.h"
#include "nvn/nvn_sched.h"
#include "tc.h"

#include <string.h>

TEST(nvn_state_packet_preserves_bind_order_and_stops_before_work)
{
    static nvn_gfx a, b;
    nvn_gfx_init(&a);
    b = a;
    replay serial = { .st = &a }, packet = { .st = &b };
    nvn_cmd ops[] = {
        { .op = NVN_CMD_BIND_TEXTURE, .x = { 0, 1, 3, 0x123456 } },
        { .op = NVN_CMD_BIND_UNIFORM_BUFFER, .x = { 0, 0, 2, 0x2000, 128 } },
        { .op = NVN_CMD_BIND_TEXTURE, .x = { 0, 1, 3, 0x654321 } },
        { .op = NVN_CMD_DRAW_ELEMENTS },
        { .op = NVN_CMD_BIND_VERTEX_BUFFER, .x = { 0, 0, 0x4000, 256 } },
    };
    nvn_sched_item items[5];
    for (unsigned i = 0; i < 5; i++) {
        ops[i].edit = nvn_record_edit(&ops[i]);
        CHECK_EQ(ops[i].edit != 0, i != 3);
        items[i] = (nvn_sched_item){ &ops[i], NULL };
    }
    for (unsigned i = 0; i < 3; i++)
        CHECK_EQ(nvn_draw_cmd(&serial, &ops[i]), RL_OK);
    int rc;
    CHECK_EQ(nvn_state_packet(&packet, items, 5, &rc), 3);
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(memcmp(&a, &b, sizeof a), 0);
    CHECK_EQ(nvn_state_packet(&packet, items + 3, 2, &rc), 0);
    CHECK_EQ(nvn_state_packet(&packet, items + 4, 1, &rc), 1);
    CHECK_EQ(b.vb[0].addr, 0x4000);
}

TEST(nvn_wide_lines_stop_only_when_the_draw_needs_them)
{
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = t_boot(NULL), .st = &st };
    r.mem = t_mem();
    nvn_cmd set = { .op = NVN_CMD_SET_LINE_WIDTH };
    float width = 4.0f;
    memcpy(&set.d[0], &width, sizeof width);
    g.wide_lines = false;
    CHECK_EQ(nvn_draw_cmd(&r, &set), RL_OK);
    CHECK_EQ(st.line_width, width);
    nvn_pipe_key k = { .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    k.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    k.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    st.rasterizer_discard = true;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    st.rasterizer_discard = false;
    g.wide_lines = true;
    g.line_min = 1;
    g.line_max = 3;
    g.line_step = 1;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.line_max = 4;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    st.line_width = 2.5f;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.line_step = 0.5f;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    g.wide_lines = false;
    width = 1.0f;
    memcpy(&set.d[0], &width, sizeof width);
    CHECK_EQ(nvn_draw_cmd(&r, &set), RL_OK);
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
}
TEST(nvn_conservative_coverage_stops_on_an_inexact_host_footprint)
{
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = t_boot(NULL), .st = &st };
    r.mem = t_mem();
    nvn_cmd enable = { .op = NVN_CMD_SET_CONSERVATIVE_RASTER_ENABLE, .x = { 0, 1 } };
    nvn_cmd mode = { .op = NVN_CMD_SET_CONSERVATIVE_RASTER_MODE, .x = { 0, 0, 3 } };
    nvn_cmd dilate = { .op = NVN_CMD_SET_CONSERVATIVE_RASTER_DILATE };
    nvn_pipe_key k = { .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    g.conservative_extra_max = 0.75f;
    g.subpixel_bits = 8;
    CHECK_EQ(nvn_draw_cmd(&r, &enable), RL_OK);
    for (unsigned q = 0; q <= 3; q++) {
        float amount = q * 0.25f;
        memcpy(&dilate.d[0], &amount, sizeof amount);
        CHECK_EQ(nvn_draw_cmd(&r, &dilate), RL_OK);
        g.conservative_raster = true;
        CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
        CHECK_EQ(k.conservative_raster, 1u);
        CHECK_EQ(k.conservative_dilate, q);
        g.conservative_raster = false;
        CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    }
    g.conservative_raster = true;
    g.conservative_extra_max = 0.5f;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.conservative_extra_max = 0.75f;
    g.conservative_step = 0.5f;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.conservative_step = 0.25f;
    g.conservative_base = 1.0f / 512;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.conservative_base = 0;
    g.conservative_degenerate_triangles = true;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.conservative_degenerate_triangles = false;
    g.conservative_extra_max = 0;
    g.conservative_step = 0;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    CHECK_EQ(st.conservative_dilate, 3u);
    g.conservative_extra_max = 0.75f;
    st.subpixel_x = 1;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    st.subpixel_y = 1;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.subpixel_bits = 9;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    CHECK_EQ(k.conservative_raster, 1u);
    st.subpixel_x = st.subpixel_y = 0;
    g.subpixel_bits = 8;
    k.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    g.conservative_points_lines = true;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    g.conservative_degenerate_lines = true;
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    k.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    for (unsigned m = 1; m <= 2; m++) {
        mode.x[1] = m;
        CHECK_EQ(nvn_draw_cmd(&r, &mode), RL_OK);
        CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_PENDING);
    }
    enable.x[1] = 0;
    CHECK_EQ(nvn_draw_cmd(&r, &enable), RL_OK);
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    CHECK_EQ(k.conservative_raster, 0u);
    CHECK_EQ(k.conservative_dilate, 0u);
    mode.x[1] = 0;
    CHECK_EQ(nvn_draw_cmd(&r, &mode), RL_OK);
    enable.x[1] = 1;
    CHECK_EQ(nvn_draw_cmd(&r, &enable), RL_OK);
    CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
    CHECK_EQ(k.conservative_dilate, 3u);
}