#include "arm64.h"
#include "nvn_module.h"
#include "nvn_pipe.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "nvn_test_vm.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static const uint32_t plane[] = {
#include "subpixel_plane.vert.h"
};
static const uint32_t varying[] = {
#include "subpixel_plane.frag.h"
};

TEST(nvn_conservative_dilated_triangle_preserves_interpolants_without_depth_attachment)
{
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("geometry shaders and depth clamp", g.geometry_shader && g.depth_clamp))
        return;
    static const rl_guest_desc guest = { .name = "span-test", .page_size = 4096, .address_bits = 36, .tick_hz = 19200000 };
    CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
    static rl_ctx c;
    static uint8_t mem[0x20000];
    static nvn_gfx st;
    replay r = { .c = &c, .mem = mem, .st = &st };
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx_init(&st);
    CHECK(nvn_pool_make(0x100, 0, sizeof mem, 0x2a1));
    char dir[512], path[2][640], key[65], why[256];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_depth_span_XXXXXX"));
    CHECK_EQ(setenv("RELIFT_NVN_SPV_OVERRIDE", dir, 1), 0);
    nvn_shader_id mods[2];
    for (unsigned i = 0; i < 2; ++i) {
        nvn_tex_desc d = { .target = 1, .format = i ? 52 : 37, .width = 32, .height = 32, .depth = 1, .levels = 1,
                           .pool = 0x100, .offset = 0x4000 + 0x8000 * i, .swizzle = { 2, 3, 4, 5 } };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(0x200 + i * 0x100, &d, NULL));
        vimg *v = nvn_vk_image(&r, 0x200 + i * 0x100);
        CHECK(v);
        rt *target = i ? &st.depth : &st.color[0];
        *target = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
        snprintf(key, sizeof key, "%064x", 0xa450 + i);
        snprintf(path[i], sizeof path[i], "%s/%s.spv", dir, key);
        FILE *file = fopen(path[i], "wb");
        CHECK(file);
        CHECK_EQ(fwrite(i ? varying : plane, i ? sizeof varying : sizeof plane, 1, file), 1u);
        CHECK_EQ(fclose(file), 0);
        nvn_module *m = nvn_module_get(key, i, why, sizeof why);
        CHECK(m);
        mods[i] = m->id;
    }
    static const uint32_t no_depth[] = {
#include "subpixel_no_depth.frag.h"
    };
    char no_depth_path[640];
    snprintf(key, sizeof key, "%064x", 0xa452);
    snprintf(no_depth_path, sizeof no_depth_path, "%s/%s.spv", dir, key);
    FILE *file = fopen(no_depth_path, "wb");
    CHECK(file);
    CHECK_EQ(fwrite(no_depth, sizeof no_depth, 1, file), 1u);
    CHECK_EQ(fclose(file), 0);
    nvn_module *no_z = nvn_module_get(key, 1, why, sizeof why);
    CHECK(no_z);
    st.ncolor = 1;
    rt depth = st.depth;
    st.depth = (rt){ 0 };
    st.last_viewport = g.multi_viewport ? 7 : 0;
    st.depth_clamp = true;
    st.conservative_control = 3u << 16;
    st.conservative_raster = true;
    for (unsigned trial = 0; trial < 8; ++trial) {
        unsigned q = 3 - trial % 4;
        st.conservative_dilate = q;
        bool bias = trial < 4;
        nvn_pipe_key k = { .mods = { mods[0], bias ? no_z->id : mods[1] }, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                           .depth_test = 1, .depth_write = 1, .bias_enable = bias };
        CHECK_EQ(nvn_draw_fixed_state(&r, &k), RL_OK);
        CHECK(k.depth_test && !k.depth && k.depth_clamp);
        k.depth_func = VK_COMPARE_OP_GREATER;
        k.negative_one_to_one = 0;
        CHECK_EQ(nvn_subpixel_plan(&r, &k), RL_OK);
        VkPipeline pipe = nvn_pipe_graphics(&k);
        CHECK(pipe);
        VkRect2D area;
        CHECK(nvn_vk_begin(&r));
        CHECK(nvn_vk_begin_rendering(&r, &area));
        VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
        VkClearRect cr = { .rect = area, .layerCount = 1 };
        VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &cr);
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        nvn_pipe_set_dynamic(g.cb, &k);
        VkViewport vp = { 0, 0, 32, 32, 0, 1 };
        if (nvn_pipe_dynamic_count(&k)) {
            VK(vkCmdSetViewportWithCount)(g.cb, 1, &vp);
            VK(vkCmdSetScissorWithCount)(g.cb, 1, &area);
        } else {
            VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
            VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
        }
        VK(vkCmdSetLineWidth)(g.cb, 1);
        VK(vkCmdSetDepthBias)(g.cb, bias ? 4096 : 0, 0, bias ? 2 : 0);
        VK(vkCmdSetBlendConstants)(g.cb, st.blend_color);
        float pc[12] = { 8.75f / 16 - 1, 6.75f / 16 - 1, 24.75f / 16 - 1, 18.75f / 16 - 1, 0, 0, 0, 0, 0, 0, 32, 32 };
        nvn_draw_push_fixed(pc, sizeof pc);
        VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
        CHECK(nvn_vk_flush(&r));
        CHECK(nvn_vk_settle());
        uint8_t *px = nvn_vk_read_rgba8(&r, st.color[0].v);
        CHECK(px);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x) {
                int left = x * 4 - (int)q, bottom = y * 4 + 4 + (int)q;
                bool hit = 4 * (x + 1) + (int)q >= 35 && left <= 99 && 4 * y - (int)q <= 75 &&
                           bottom >= 27 && 4 * (bottom - 27) >= 3 * (left - 35);
                uint8_t *p = px + 4 * (32 * y + x);
                CHECK_EQ(p[0], hit ? 255 : 0);
                CHECK_EQ(p[1], hit ? ((2 * x + 1) * 255 + 32) / 64 : 0);
                CHECK_EQ(p[2], hit ? ((2 * y + 1) * 255 + 32) / 64 : 0);
                CHECK_EQ(p[3], hit ? 255 : 0);
            }
        free(px);
    }
    bool native = g.conservative_raster;
    g.conservative_raster = false;
    st.conservative_dilate = 3;
    nvn_pipe_key rejected = { .mods = { mods[0], mods[1] }, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                              .depth_test = 1, .depth_write = 1, .bias_enable = 1 };
    CHECK_EQ(nvn_draw_fixed_state(&r, &rejected), RL_PENDING);
    rejected.mods[1] = no_z->id;
    st.depth = depth;
    CHECK_EQ(nvn_draw_fixed_state(&r, &rejected), RL_PENDING);
    g.conservative_raster = native;
    unsetenv("RELIFT_NVN_SPV_OVERRIDE");
    CHECK_EQ(remove(no_depth_path), 0);
    CHECK_EQ(remove(path[0]), 0);
    CHECK_EQ(remove(path[1]), 0);
    CHECK_EQ(rmdir(dir), 0);
}