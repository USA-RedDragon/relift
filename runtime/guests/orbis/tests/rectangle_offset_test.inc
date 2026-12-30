TEST(pm4_gfx10_rectangle_offset_bc3)
{
#include "indexed_pair_vert.inc"
#include "filtered_spv.inc"
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { PS = BASE, VS = BASE + 0x1000, DESC = BASE + 0x4000, OUTPUT = BASE + 0xC000 };
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(rl_orbis_map_fixed(VSHARP_BC3_BIG, 256 * 1024, RL_ORBIS_PROT_READ), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = vsharp_texture_read;
    p->write = rectangle_write;
    static const struct { unsigned reg, value; } registers[] = {
        { 0x2C08, PS >> 8 }, { 0x2C0A, 0xC0000 }, { 0x2C0B, 4 }, { 0x2C0C, DESC }, { 0x2C0D, 0 },
        { 0x2CC8, VS >> 8 }, { 0x2C8A, 3u << 29 }, { 0x2C8B, (3u << 16) | 2 }, { 0x2C8C, 0x3F800000 },
        { 0xA000, 0 }, { 0xA019, 0 }, { 0xA08F, 15 }, { 0xA191, 1 }, { 0xA29B, 3 }, { 0xA1B1, 2 },
        { 0xA1B3, 2 }, { 0xA1B4, 2 }, { 0xA1B6, 1 }, { 0xA1B8, 1u << 24 }, { 0xA1C2, 1 },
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
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1,
        .primitive = RL_ORBIS_PRIM_RECTANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { OUTPUT, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    static const uint32_t ps_key[] = { 0xbf810000 }, vs_key[] = { 0xbf800000, 0xbf810000 };
    const rl_orbis_pixel_load load = { .root = 1, .words = 16 };
    rl_orbis_graphics rows[] = {
        { .code = ps_key, .code_bytes = sizeof ps_key, .spv = Filtered, .spv_bytes = sizeof Filtered,
          .stage = 1, .user_sgprs = 2, .rsrc1_mode = 0xC0000, .ps_input_addr = 2, .color_format = 4, .wave_size = 64,
          .dx10_clamp_key = 1, .param_channels = { 3 }, .pixel_loads = &load, .pixel_load_count = 1,
          .requirements = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_COMBINED_SAMPLER |
                          RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_ARITHMETIC | (1u << 19) },
        { .code = vs_key, .code_bytes = sizeof vs_key, .spv = indexed_pair_vert, .spv_bytes = sizeof indexed_pair_vert,
          .stage = 2, .user_sgprs = 1, .wave_size = 32, .param_channels = { 0x3F },
          .param_spv = indexed_pair_vert, .param_spv_bytes = sizeof indexed_pair_vert,
          .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | (1u << 8) },
    };
    rl_orbis_indirect recipe = { .version = 7, .load_count = 2 };
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &recipe, .indirect_count = 1 };
    uint32_t tex[] = { VSHARP_BC3_BIG >> 8, (3u << 30) | (173u << 20), (467u << 14) | 127u, 0x90500FAC, 0, 0x700000, 0, 0 };
    for (unsigned i = 0; i < 2; i++) {
        recipe.samples[i] = (rl_orbis_sample){ .image_sgpr = i * 8, .dimension = 1, .constant_sampler = true,
            .inline_sampler = { 2u << 9, 4095u << 12, (15u << 20) | (2u << 24) | (2u << 26), 0 } };
        CHECK(rectangle_write(DESC + i * 32, tex, sizeof tex));
    }
    CHECK(rectangle_write(PS, rows[0].code, rows[0].code_bytes));
    CHECK(rectangle_write(VS, vs_key, sizeof vs_key));
    memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
    bool ok = rl_orbis_draw_catalog(&program, p, &packet, &draw);
    if (!ok)
        fprintf(stderr, "rectangle BC3: %s\n", p->error);
    CHECK(ok || strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
    if (!ok)
        for (unsigned i = 0; i < 1024; i++)
            CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + i], 0x55555555u);
    p->error[0] = p->detail[0] = 0;
    rl_orbis_graphics_pair pair;
    CHECK(!rl_orbis_graphics_select_draw(&program, p, draw.primitive, &pair));
    CHECK(pair.use_param_spv && pair.rectangle_offset_one);
    uint32_t abi[2][36] = { { 0 }, { DESC, 0 } }, shadow[128], count = 0;
    rl_orbis_texture views[2] = { 0 };
    CHECK(rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, abi[1], views, shadow, &count));
    CHECK_EQ(count, 2);
    for (unsigned i = 0; i < 2; i++) {
        CHECK(views[i].anisotropy == 4 && views[i].min_linear && views[i].mag_linear && views[i].mip_linear);
        CHECK(views[i].max_lod == 4095 / 256.0f && views[i].min_lod == 0);
        CHECK_EQ(views[i].block_format, VK_FORMAT_BC3_UNORM_BLOCK);
        CHECK_EQ(views[i].image.width, 512);
        CHECK_EQ(views[i].image.height, 468);
    }
    rl_orbis_draw_programs modules = { indexed_pair_vert, Filtered, sizeof indexed_pair_vert, sizeof Filtered, rl_vkdev(), abi,
        .texture = views, .texture_version = 7, .texture_count = 2, .fragment_shadow = shadow, .rectangle_offset_one = true };
    memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
    if (!rl_orbis_draw_execute(&modules, p, &packet, &draw)) {
        fprintf(stderr, "portable rectangle BC3: %s\n", p->error);
        CHECK(false);
    }
    for (unsigned i = 0; i < 1024; i++) {
        unsigned x = i % 32, y = i / 32;
        bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
        uint32_t expected = x & 2 ? 0x8000FF00u : 0x800000FFu;
        CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + i], inside ? expected : 0x55555555u);
    }
    fprintf(stderr, "rectangle BC3 LZ 4x exact 256 pixels and padding on %s\n", rl_vkdev()->name);
    const struct { unsigned index, flip; const char *name; } misses[] = {
        { 5, 1u << 20, "RESOURCE_LEVEL" }, { 3, 5u << 20, "RESOURCE_LEVEL" }, { 3, 1, "RESOURCE_LEVEL" },
        { 3, 1u << 16, "single image level" }, { 2, 1u << 30, "WORD2 reserved" },
        { 8, 1u << 9, "MAX_ANISO_RATIO" }, { 8, 1u << 27, "MAX_ANISO_RATIO" }, { 10, 1u, "MAX_ANISO_RATIO" },
        { 10, 1u << 20, "MAX_ANISO_RATIO" }, { 11, 1u, "MAX_ANISO_RATIO" },
    };
    for (unsigned i = 0; i < sizeof misses / sizeof *misses; i++) {
        unsigned index = misses[i].index;
        uint32_t *word = index < 8 ? tex + index : recipe.samples[1].inline_sampler + (index - 8);
        *word ^= misses[i].flip;
        if (index >= 8)
            tex[2] |= 1u << 31;
        CHECK(rectangle_write(DESC + 32, tex, sizeof tex));
        memset(views, 0, sizeof views);
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, abi[1], views, shadow, &count));
        if (!strstr(p->error, misses[i].name))
            fprintf(stderr, "BC3 expected %s: %s\n", misses[i].name, p->error);
        CHECK(strstr(p->error, misses[i].name));
        *word ^= misses[i].flip;
    }
    CHECK(rectangle_write(DESC + 32, tex, sizeof tex));
    uint32_t changed[sizeof Filtered / 4];
    memcpy(changed, Filtered, sizeof changed);
    rows[0].spv = changed;
    for (size_t i = 5; i < sizeof changed / 4; i += changed[i] >> 16) {
        CHECK(changed[i] >> 16);
        if (changed[i] == 0x4002B && changed[i + 3] == 0) {
            changed[i + 3] = 0x3F800000u;
            break;
        }
    }
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, abi[1], views, shadow, &count));
    CHECK(strstr(p->error, "requires explicit LOD zero"));
    rl_orbis_pm4_free(p);
}
