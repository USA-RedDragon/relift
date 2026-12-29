static const uint32_t inline_strip_vert[] = {
    0x7230203u, 0x10500u, 0x0u, 0x1du, 0x0u, 0x20011u, 0x1u, 0x3000eu,
    0x0u, 0x1u, 0x9000fu, 0x0u, 0x1u, 0x6e69616du, 0x0u, 0x2u,
    0x3u, 0x4u, 0x5u, 0x40047u, 0x2u, 0xbu, 0x0u, 0x40047u,
    0x3u, 0x1eu, 0x0u, 0x40047u, 0x4u, 0x1eu, 0x1u, 0x40047u,
    0x5u, 0xbu, 0x2au, 0x20013u, 0x6u, 0x30021u, 0x7u, 0x6u,
    0x40015u, 0x8u, 0x20u, 0x1u, 0x30016u, 0x9u, 0x20u, 0x40017u,
    0xau, 0x9u, 0x2u, 0x40017u, 0xbu, 0x9u, 0x4u, 0x40020u,
    0xcu, 0x1u, 0x8u, 0x40020u, 0xdu, 0x3u, 0xbu, 0x40020u,
    0xeu, 0x3u, 0xau, 0x4003bu, 0xcu, 0x5u, 0x1u, 0x4003bu,
    0xdu, 0x2u, 0x3u, 0x4003bu, 0xdu, 0x3u, 0x3u, 0x4003bu,
    0xeu, 0x4u, 0x3u, 0x4002bu, 0x8u, 0xfu, 0x1u, 0x4002bu,
    0x9u, 0x10u, 0x3f000000u, 0x4002bu, 0x9u, 0x11u, 0x3f800000u, 0x7002cu,
    0xbu, 0x12u, 0x11u, 0x11u, 0x11u, 0x11u, 0x50036u, 0x6u,
    0x1u, 0x0u, 0x7u, 0x200f8u, 0x13u, 0x4003du, 0x8u, 0x14u,
    0x5u, 0x500c7u, 0x8u, 0x15u, 0x14u, 0xfu, 0x500c2u, 0x8u,
    0x16u, 0x14u, 0xfu, 0x4006fu, 0x9u, 0x17u, 0x15u, 0x4006fu,
    0x9u, 0x18u, 0x16u, 0x50083u, 0x9u, 0x19u, 0x17u, 0x10u,
    0x50083u, 0x9u, 0x1au, 0x18u, 0x10u, 0x70050u, 0xbu, 0x1bu,
    0x19u, 0x1au, 0x10u, 0x11u, 0x50050u, 0xau, 0x1cu, 0x17u,
    0x18u, 0x3003eu, 0x2u, 0x1bu, 0x3003eu, 0x4u, 0x1cu, 0x3003eu,
    0x3u, 0x12u, 0x100fdu, 0x10038u,
};

TEST(pm4_gfx10_inline_surface_pixels)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { PS = BASE, VS = BASE + 0x100, DESC = BASE + 0x4000, META = BASE + 0x8000,
           OUTPUT = BASE + 0xC000, TEXELS = BASE + 0x10000 };
    const uint32_t ro = RL_ORBIS_PROT_READ;
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(META, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(TEXELS, 65536, ro), 0);
    static const uint32_t ps_key[] = { 0xbf810000 }, vs_key[] = { 0xbf800000, 0xbf810000 };
    memcpy(g_mem + (PS - BASE) / 4, ps_key, sizeof ps_key);
    memcpy(g_mem + (VS - BASE) / 4, vs_key, sizeof vs_key);
    rl_orbis_graphics rows[] = {
        { .code = ps_key, .code_bytes = sizeof ps_key, .spv = mip_lifted_frag, .spv_bytes = sizeof mip_lifted_frag,
          .stage = 1, .user_sgprs = 2, .rsrc1_mode = 0xC0000, .ps_input_addr = 2, .color_format = 4, .wave_size = 64,
          .dx10_clamp_key = 1, .param_channels = { 0x3F },
          .requirements = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_COMBINED_SAMPLER |
                          RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1 },
        { .code = vs_key, .code_bytes = sizeof vs_key, .spv = mip_diagonal_vert, .spv_bytes = sizeof mip_diagonal_vert,
          .stage = 2, .user_sgprs = 1, .wave_size = 32, .param_channels = { 0x3F },
          .rect_param_spv = mip_diagonal_vert, .rect_param_spv_bytes = sizeof mip_diagonal_vert,
          .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | (1u << 8) },
    };
    rl_orbis_indirect recipe = { .version = 2, .image = { .scalar_byte_offset = 16, .words = 8 },
                                 .inline_sampler = { 1u << 27, 0, 0, 0 } };
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &recipe, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = read_mem;
    p->write = rectangle_write;
    static const struct { unsigned reg, value; } registers[] = {
        { 0x2C08, PS >> 8 }, { 0x2C0A, 0xC0000 }, { 0x2C0B, 4 }, { 0x2C0C, DESC + 8 }, { 0x2C0D, 0 },
        { 0x2CC8, VS >> 8 }, { 0x2C8A, 3u << 29 }, { 0x2C8B, (3u << 16) | 2 }, { 0x2C8C, 0x3F800000 },
        { 0xA000, 0 }, { 0xA019, 0 }, { 0xA08F, 15 }, { 0xA191, 0 }, { 0xA192, 1 }, { 0xA1B1, 2 },
        { 0xA1B3, 2 }, { 0xA1B4, 2 }, { 0xA1B6, 2 }, { 0xA1B8, 1u << 24 }, { 0xA1C2, 1 },
        { 0xA1C3, 4 }, { 0xA1C4, 0 }, { 0xA1C5, 4 }, { 0xA1FF, 32 }, { 0xA200, 0 }, { 0xA201, 0 },
        { 0xA203, 0x10 }, { 0xA207, 0 }, { 0xA212, 0 }, { 0xA291, 32 | (2 << 11) | (2 << 22) },
        { 0xA292, 0 }, { 0xA293, 0 }, { 0xA2D3, 1 }, { 0xA2D5, 0x02402010 }, { 0xA2DC, 0 },
        { 0xA2F8, 0 }, { 0xA31D, 0 }, { 0xC25B, 2 | (32 << 9) }, { 0xC263, 0 },
    };
    for (unsigned i = 0; i < sizeof registers / sizeof *registers; i++) {
        unsigned reg = registers[i].reg;
        rl_orbis_pm4_space space = reg >= 0xC000 ? RL_PM4_UCONFIG : reg >= 0xA000 ? RL_PM4_CONTEXT : RL_PM4_SH;
        CHECK(rl_orbis_pm4_set(p, space, reg, &registers[i].value, 1));
    }
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { OUTPUT, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    uint32_t tex[] = { TEXELS >> 8, (3u << 30) | (56u << 20), (15u << 14) | 3u, 0x91B00FAC, 0, 0x700000, 0, 0 };
    const uint32_t expected = 0xFF000030u;
    for (unsigned i = 0; i < 65536 / 4; i++)
        g_mem[(TEXELS - BASE) / 4 + i] = expected;
    const rlvk_dev *device = rl_vkdev();
    bool barycentric = false;
    for (uint32_t i = 0; i < device->ndevice_exts; i++)
        barycentric |= !strcmp(device->device_exts[i], "VK_KHR_fragment_shader_barycentric");
    memset(g_mem + (META - BASE) / 4, 0xFF, 4096);
    static const uint32_t offsets[] = { 16, 4, 8, 8, 8, 8 };
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; i++) {
        const uint32_t delta = offsets[i];
        if (i == 5) {
            ((uint8_t *)g_mem)[META - BASE + 4095] = 0xFF;
            rows[1].rect_param_spv = inline_strip_vert;
            rows[1].rect_param_spv_bytes = sizeof inline_strip_vert;
            draw.count = 4;
            draw.primitive = RL_ORBIS_PRIM_TRIANGLE_STRIP;
        }
        if (i == 3) {
            tex[6] = 0x6B0000 | ((META >> 8) & 255u) << 24;
            tex[7] = META >> 16;
        }
        if (i == 4)
            ((uint8_t *)g_mem)[META - BASE + 4095] = 0x80;
        const uint32_t root = DESC + delta;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, &root, 1));
        memcpy(g_mem + (DESC - BASE + delta + 16) / 4, tex, sizeof tex);
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        bool ok = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        bool render = barycentric && i != 4;
        if (render != ok)
            fprintf(stderr, "inline surface %u on %s: %s\n", i, device->name, p->error);
        CHECK(ok == render);
        if (i == 4)
            CHECK(strstr(p->error, "DCC metadata not expanded"));
        else if (!barycentric)
            CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], render && inside ? expected : 0x55555555u);
            }
    }
    fprintf(stderr, "inline texture alignment: %s on %s\n",
            barycentric ? "five exact 256-pixel cases including DCC and strip" : "named barycentric refusal and unchanged target", device->name);
    rows[1].rect_param_spv = mip_diagonal_vert;
    rows[1].rect_param_spv_bytes = sizeof mip_diagonal_vert;
    draw.count = 6;
    draw.primitive = RL_ORBIS_PRIM_TRIANGLES;
    const uint32_t linear_desc[] = {
        TEXELS >> 8, (3u << 30) | (56u << 20), 0x80000003u | (15u << 14),
        0x90020FACu, 0, 0x700020u, 0, 0,
    };
    const uint32_t inline_root = DESC + 4;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, &inline_root, 1));
    memcpy(g_mem + (DESC - BASE + 20) / 4, linear_desc, sizeof linear_desc);
    recipe.inline_sampler[0] = 18;
    recipe.inline_sampler[1] = 512u << 12;
    recipe.inline_sampler[2] = (5u << 20) | (2u << 26);
    rl_orbis_texture sibling = {
        .image = { TEXELS + 0xC00, 16, 16, 256, 4, 0, 0, 16 },
        .extra_mips = { { TEXELS + 0x400, 8, 8, 256, 4, 0, 0, 8 }, { TEXELS, 4, 4, 256, 4, 0, 0, 4 } },
        .mip_levels = 3, .combined = true, .clamp_x = 2, .clamp_y = 2, .depth = 1,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM, .max_lod = 2,
        .min_linear = true, .mag_linear = true, .mip_linear = true,
    };
    const uint32_t mip_colors[] = { 0xFF000010u, 0xFF000030u, 0xFF000050u };
    for (unsigned m = 0; m < 3; m++) {
        const rl_orbis_attachment *surface = m == 0 ? &sibling.image : &sibling.extra_mips[m - 1];
        for (unsigned y = 0; y < surface->height; y++)
            for (unsigned x = 0; x < surface->width; x++)
                g_mem[(surface->address - BASE) / 4 + 64 * y + x] = mip_colors[m];
    }
    uint32_t abi[2][36] = { { 0 } };
    rl_orbis_draw_programs direct = { mip_diagonal_vert, mip_smooth_frag, sizeof mip_diagonal_vert,
        sizeof mip_smooth_frag, device, .abi = abi, .texture = &sibling };
    static const struct { float scale; uint32_t color; } blends[] = {
        { 0x1.6a09e6p+0f, 0xFF000020u }, { 0x1.6a09e6p+1f, 0xFF000040u },
    };
    for (unsigned i = 0; i < sizeof blends / sizeof *blends; i++) {
        uint32_t sibling_pixels[1024];
        memcpy(abi[0], &blends[i].scale, sizeof blends[i].scale);
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C8C, abi[0], 1));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, sizeof sibling_pixels);
        p->error[0] = p->detail[0] = 0;
        CHECK(rl_orbis_draw_execute(&direct, p, &packet, &draw));
        memcpy(sibling_pixels, g_mem + (OUTPUT - BASE) / 4, sizeof sibling_pixels);
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, sizeof sibling_pixels);
        p->error[0] = p->detail[0] = 0;
        bool ok = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        if (ok != barycentric)
            fprintf(stderr, "inline trilinear %u on %s: %s\n", i, device->name, p->error);
        CHECK(ok == barycentric);
        if (!barycentric)
            CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
        for (unsigned y = 0; y < 32; y++) {
            for (unsigned x = 0; x < 32; x++) {
                unsigned pixel = 32 * y + x;
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(sibling_pixels[pixel], inside ? blends[i].color : 0x55555555u);
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + pixel], barycentric ? sibling_pixels[pixel] : 0x55555555u);
            }
        }
    }
    fprintf(stderr, "inline trilinear: exact sibling mip 0/1 and 1/2 blends; %s on %s\n",
            barycentric ? "inline matched all pixels" : "inline named barycentric refusal", device->name);
    rl_orbis_pm4_free(p);
}