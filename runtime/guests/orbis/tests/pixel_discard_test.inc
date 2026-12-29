#include "pixel_discard_spv.inc"

TEST(pm4_gfx10_exact_discard)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *device = rl_vkdev();
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    uint32_t abi[2][36] = {{ 0x3f800000 }};
    rl_orbis_texture texture = {
        .image = { BASE + 0x4000, 16, 16, 256, 4, 0, 0, 16 },
        .mip_levels = 1, .combined = true, .clamp_x = 2, .clamp_y = 2, .depth = 1,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM,
    };
    rl_orbis_draw_programs programs = { mip_diagonal_vert, NULL, sizeof mip_diagonal_vert, 0, device, .abi = abi };
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
    };
    enum { target = 0x8000, zbuffer = 0x9000 };
    draw.color[0].image = (rl_orbis_attachment){ BASE + target, 32, 32, 32 * 4, 4, 0, 0, 32 };
    draw.color[0].format = RL_ORBIS_RGBA8;
    draw.color[0].write_mask = 15;
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x)
            g_mem[0x4000 / 4 + 64 * y + x] = x < 8 ? 0x000000ff : 0xff0000ff;
    const struct { const uint32_t *spv; size_t bytes; bool texture, depth, blending, none; } cases[] = {
        { DiscardBefore, sizeof DiscardBefore, true, false, false, false },
        { DiscardAfter, sizeof DiscardAfter, true, false, false, false },
        { DiscardBranch, sizeof DiscardBranch, false, false, false, false },
        { DiscardAll, sizeof DiscardAll, false, false, false, true },
        { DiscardDepth, sizeof DiscardDepth, false, true, false, false },
        { DiscardBranch, sizeof DiscardBranch, false, false, true, false },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        programs.pixel = cases[i].spv;
        programs.pixel_bytes = cases[i].bytes;
        programs.texture = cases[i].texture ? &texture : NULL;
        draw.color[0].blend = cases[i].blending;
        draw.depth = (rl_orbis_depth){0};
        if (cases[i].depth)
            draw.depth = (rl_orbis_depth){ .test = true, .write = true, .zrange_precision = true,
                .compare = VK_COMPARE_OP_LESS, .image = { BASE + zbuffer, 32, 32, 32 * 4, 4, 0, 0, 32 },
            };
        for (unsigned n = 0; n < 32 * 32; ++n) {
            g_mem[target / 4 + n] = 0xffff0000;
            g_mem[zbuffer / 4 + n] = 0x3f400000;
        }
        if (!rl_orbis_draw_execute(&programs, p, &k, &draw)) {
            fprintf(stderr, "discard case %u: %s\n", i, p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 32; ++y)
            for (unsigned x = 0; x < 32; ++x) {
                const bool keep = !cases[i].none && x >= 16 && x < 24 && y >= 8 && y < 24;
                const uint32_t color = keep ? (cases[i].blending ? 0xffff00ff : 0xff0000ff) : 0xffff0000;
                const uint32_t z = keep && cases[i].depth ? 0x3e800000 : 0x3f400000;
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], color);
                CHECK_EQ(g_mem[zbuffer / 4 + y * 32 + x], z);
            }
    }
    fprintf(stderr, "pixel discard: exact 32x32 color/depth pixels, six cases on %s\n", device->name);
    rl_orbis_pm4_free(p);
}
