#include "pixel_discard_center_spv.inc"

static void discard_center_inputs(rl_orbis_graphics ps, const uint32_t *dead, size_t bytes,
                                  uint32_t value, uint32_t expected)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(BASE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const rlvk_dev *device = rl_vkdev();
    CHECK(device->instance_api >= RLVK_API_VERSION_1_2);
    bool barycentric = false;
    for (uint32_t i = 0; i < device->ndevice_exts; ++i)
        barycentric |= !strcmp(device->device_exts[i], "VK_KHR_fragment_shader_barycentric");
    enum { target = 0x8000, scalar = 0x3000 };
    const uint32_t vs[] = { 0xbf810000u };
    const rl_orbis_pixel_load load = { .root = 1, .words = 1 };
    ps.requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_DX10_CLAMP | (1u << 19);
    ps.pixel_loads = &load;
    ps.pixel_load_count = 1;
    ps.dx10_clamp_key = 1;
    ps.param_channels[0] = 1;
    const rl_orbis_graphics rows[] = {
        ps,
        { vs, mip_diagonal_vert, sizeof vs, sizeof mip_diagonal_vert, 3, 1, 0, 0, 0, 32, .source = BASE + 256,
          .requirements = RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | RL_ORBIS_VS_PARAM1, .param_channels = { 0x3f } },
    };
    const rl_orbis_program catalog = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    p->ordered_memory = true;
    memcpy(g_mem, ps.code, ps.code_bytes);
    memcpy(g_mem + 64, vs, sizeof vs);
    g_mem[scalar / 4] = value;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 4, BASE + scalar, 0 }, 6));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (BASE + 256) >> 8, 0, 0, 2, 0x3f800000 }, 5));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B3, 0xA1B4, 0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; ++i) {
        rl_orbis_pm4_space space = state[i] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
        CHECK(rl_orbis_pm4_set(p, space, state[i], (uint32_t[]){ 0 }, 1));
    }
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x40 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, &ps.color_format, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 1u << 23 }, 1));
    uint32_t mask = ps.shader_mask ? ps.shader_mask : 15u;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 0x2b02, 0x2b02 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B6, (uint32_t[]){ 1 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B1, (uint32_t[]){ 2 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C3, (uint32_t[]){ 4 }, 1));
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE + target, 32, 32, 128, 4, 0, 0, 32 },
                      .format = mask == 1 ? RL_ORBIS_R32F : mask == 3 ? RL_ORBIS_RG16F : RL_ORBIS_RGBA8,
                      .write_mask = mask } };
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    const uint32_t sentinel = 0x75310246u;
    uint32_t abi[2][36] = { { 0x3f800000 } };
    const uint32_t shadow[128] = { value };
    rl_orbis_draw_programs programs = {
        mip_diagonal_vert, dead, sizeof mip_diagonal_vert, bytes,
        device, .abi = abi, .fragment_shadow = shadow,
    };
    for (unsigned pass = 0; pass < 4; ++pass) {
        for (unsigned n = 0; n < 1024; ++n)
            g_mem[target / 4 + n] = sentinel;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA292, (uint32_t[]){ pass == 1 }, 1));
        uint32_t channels = pass == 3 ? (mask == 15 ? 3u : 15u) : mask;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA08F, &channels, 1));
        bool ok = pass ? rl_orbis_draw_catalog(&catalog, p, &packet, &draw) : rl_orbis_draw_execute(&programs, p, &packet, &draw);
        if (pass == 1) {
            CHECK(!ok && strstr(p->error, "MSAA_ENABLE"));
        } else if (pass == 3) {
            CHECK(!ok && strstr(p->error, "CB_SHADER_MASK"));
        } else if (pass == 2 && !barycentric) {
            CHECK(!ok);
            fprintf(stderr, "discard center live I/J: %s\n", p->error);
            CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
        } else {
            CHECK(ok);
            fprintf(stderr, "discard center %s I/J: exact draw on %s\n", pass ? "live" : "dead", device->name);
        }
        for (unsigned y = 0; y < 32; ++y)
            for (unsigned x = 0; x < 32; ++x) {
                bool keep = ok && x >= 17 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], keep ? expected : sentinel);
            }
        p->error[0] = 0;
    }
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_discard_center_inputs)
{
    const rl_orbis_graphics ps = { DiscardCenterCode, DiscardCenter, sizeof DiscardCenterCode, sizeof DiscardCenter,
                                   1, 2, 0xc0000, 0x2b02, 9, .wave_size = 64 };
    discard_center_inputs(ps, DiscardCenterDeadIJ, sizeof DiscardCenterDeadIJ, 0x3f800000, 0xff00ffffu);
}
