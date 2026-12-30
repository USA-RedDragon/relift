#include "pixel_discard_quadsampler_spv.inc"

TEST(pm4_gfx10_discard_quadsampler)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *device = rl_vkdev();
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    uint32_t abi[2][36] = { { 0x3f800000 } };
    const uint32_t shadow[128] = { 0 };
    rl_orbis_texture texture = {
        .image = { BASE + 0x4000, 16, 16, 256, 4, 0, 0, 16 },
        .extra_mips = { { BASE + 0x5000, 8, 8, 256, 4, 0, 0, 8 }, { BASE + 0x5800, 4, 4, 256, 4, 0, 0, 4 } },
        .mip_levels = 3, .combined = true, .clamp_x = 2, .clamp_y = 2, .depth = 1,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM, .max_lod = 2,
    };
    const uint32_t *shaders[] = { QuadSampler0, QuadSampler1, QuadSampler2 };
    const size_t sizes[] = { sizeof QuadSampler0, sizeof QuadSampler1, sizeof QuadSampler2 };
    rl_orbis_draw_programs programs = { mip_diagonal_vert, NULL, sizeof mip_diagonal_vert, 0,
        device, .abi = abi, .texture = &texture, .texture_count = 1, .fragment_shadow = shadow, .texture_version = 7 };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    const unsigned target = 0x8000;
    draw.color[0].image = (rl_orbis_attachment){ BASE + target, 32, 32, 32 * 4, 4, 0, 0, 32 };
    draw.color[0].format = RL_ORBIS_RGBA8;
    draw.color[0].write_mask = 15;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    static const uint32_t colors[] = { 0xFF000010u, 0xFF000030u, 0xFF000050u };
    const uint32_t sentinel = 0x75310246u;
    memset(g_mem, 0, sizeof g_mem);
    for (unsigned m = 0; m < 3; m++) {
        const rl_orbis_attachment *a = m == 0 ? &texture.image : &texture.extra_mips[m - 1];
        for (unsigned y = 0; y < a->height; y++)
            for (unsigned x = 0; x < a->width; x++)
                g_mem[(a->address - BASE) / 4 + 64 * y + x] = colors[m];
    }
    for (unsigned j = 0; j < sizeof shaders / sizeof *shaders; j++) {
        programs.pixel = shaders[j];
        programs.pixel_bytes = sizes[j];
        for (unsigned i = 0; i < 1024; i++)
            g_mem[target / 4 + i] = sentinel;
        if (!rl_orbis_draw_execute(&programs, p, &k, &draw)) {
            fprintf(stderr, "quad sampler %u: %s\n", j, p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 17 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[target / 4 + 32 * y + x], inside ? colors[j] : sentinel);
            }
    }
    fprintf(stderr, "quad sampler: exact three mip levels, partial 2x2 coverage on %s\n", device->name);
    rl_orbis_pm4_free(p);
}
