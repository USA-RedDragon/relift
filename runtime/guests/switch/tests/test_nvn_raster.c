/**
 * @file test_nvn_raster.c
 * @brief Replay raster commands and check the draw's state before pipeline creation, including limited hosts.
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_pipe.h"
#include "tc.h"

#include <string.h>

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
