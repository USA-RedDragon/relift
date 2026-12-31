enum { VSHARP_BC3_BIG = 0x400000, VSHARP_R8_BIG = 0x800000 };

static bool vsharp_texture_read(uint64_t addr, void *dst, size_t n)
{
    if (addr >= VSHARP_BC3_BIG && addr < VSHARP_BC3_BIG + 256 * 1024) {
        if ((addr & 4095) || n != 4096)
            return false;
        uint32_t block[] = { 0x00008080u, 0, (addr & 4096) ? 0x07E0u : 0xF800u, 0 };
        for (size_t i = 0; i < n; i += sizeof block)
            memcpy((uint8_t *)dst + i, block, sizeof block);
        return true;
    }
    if (addr >= VSHARP_R8_BIG && addr < VSHARP_R8_BIG + 2048 * 2048) {
        if ((addr & 2047) || n != 2048)
            return false;
        memset(dst, 0x8B, n);
        return true;
    }
    return read_mem(addr, dst, n);
}

TEST(pm4_gfx10_sampled_tile_vectors)
{
    static const struct { uint32_t mode, bytes, w, h; uint64_t hash; } cases[] = {
        { 27, 2, 256, 128, UINT64_C(0x036ed8e075f3c325) },
        { 5, 1, 64, 64, UINT64_C(0xda35be9a2ab76b25) },
        { 5, 4, 32, 32, UINT64_C(0x870c616ceb3f7b25) },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        uint64_t hash = UINT64_C(14695981039346656037);
        uint32_t bytes = cases[i].bytes, width = cases[i].w;
        for (uint32_t y = 0; y < cases[i].h; y++) {
            for (uint32_t x = 0; x < width; x++) {
                uint64_t offset;
                if (cases[i].mode == 27)
                    CHECK(rl_orbis_gfx10_offset(27, bytes, width, x, y, 0, &offset));
                else
                    CHECK(rl_orbis_gfx10_4kb_s_2d_offset(bytes, width, x, y, &offset));
                hash = (hash ^ offset) * UINT64_C(1099511628211);
            }
        }
        CHECK_EQ(hash, cases[i].hash);
    }
}

TEST(pm4_gfx10_4kb_s_2d_offsets)
{
    static const struct { uint32_t bytes, pitch, x, y; uint64_t offset; } cases[] = {
        { 2, 128, 1, 0, 2 }, { 2, 128, 0, 1, 16 }, { 2, 128, 63, 31, 4094 },
        { 2, 128, 64, 0, 4096 }, { 2, 128, 0, 32, 8192 }, { 2, 128, 64, 32, 12288 },
        { 16, 32, 1, 0, 64 }, { 16, 32, 0, 1, 16 }, { 16, 32, 15, 15, 4080 },
        { 16, 32, 16, 0, 4096 }, { 16, 32, 0, 16, 8192 }, { 16, 32, 16, 16, 12288 },
        { 8, 64, 3, 5, 344 }, { 8, 64, 11, 7, 888 }, { 8, 64, 31, 15, 4088 },
        { 8, 64, 32, 0, 4096 }, { 8, 64, 0, 16, 8192 }, { 8, 64, 32, 16, 12288 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        uint64_t offset;
        CHECK(rl_orbis_gfx10_4kb_s_2d_offset(cases[i].bytes, cases[i].pitch, cases[i].x, cases[i].y, &offset));
        CHECK_EQ(offset, cases[i].offset);
    }
    uint64_t offset;
    CHECK(!rl_orbis_gfx10_4kb_s_2d_offset(2, 63, 0, 0, &offset));
    CHECK(!rl_orbis_gfx10_4kb_s_2d_offset(16, 16, 16, 0, &offset));
    CHECK(!rl_orbis_gfx10_4kb_s_2d_offset(3, 64, 0, 0, &offset));
}

TEST(pm4_gfx10_vsharp_sampler_pixels)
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
          .stage = 1, .user_sgprs = 5, .rsrc1_mode = 0xC0000, .ps_input_addr = 2, .color_format = 4, .wave_size = 64,
          .dx10_clamp_key = 1, .param_channels = { 0x3F },
          .requirements = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_COMBINED_SAMPLER |
                          RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1 },
        { .code = vs_key, .code_bytes = sizeof vs_key, .spv = mip_diagonal_vert, .spv_bytes = sizeof mip_diagonal_vert,
          .stage = 2, .user_sgprs = 1, .wave_size = 32, .param_channels = { 0x3F },
          .param_spv = mip_diagonal_vert, .param_spv_bytes = sizeof mip_diagonal_vert,
          .rect_param_error = "no lowering yet: NGG indexed matrix launch",
          .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | (1u << 8) },
    };
    const rl_orbis_indirect recipe = { .version = 4, .sampler_vsharp = { .index_sgpr = 4, .image_root_sgpr = 2, .image_byte_offset = 8 } };
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &recipe, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = vsharp_texture_read;
    p->write = rectangle_write;
    static const struct { unsigned reg, value; } registers[] = {
        { 0x2C08, PS >> 8 }, { 0x2C0A, 0xC0000 }, { 0x2C0B, 10 }, { 0x2C0C, DESC + 0x100 }, { 0x2C0D, 0 },
        { 0x2C0E, DESC + 4 }, { 0x2C0F, 0 }, { 0x2C10, 1 },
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
    uint32_t vsharp[] = { META, 1u << 16, 48, 0x31014FACu };
    const uint32_t samplers[] = { 7, 0, 0, 0, 1u << 27, 0, 0, 0, (1u << 27) | 18, 0, 0, 0 };
    CHECK(rectangle_write(DESC + 0x100, vsharp, sizeof vsharp));
    CHECK(rectangle_write(META, samplers, sizeof samplers));
    CHECK(rectangle_write(DESC + 12, tex, sizeof tex));
    memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
    rows[1].param_channels[0] = 0x38;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
    CHECK(strstr(p->error, "PARAM0 shader reads unexported components 0x7"));
    for (unsigned pixel = 0; pixel < 1024; pixel++)
        CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + pixel], 0x55555555u);
    rows[1].param_channels[0] = 0x3F;
    p->error[0] = p->detail[0] = 0;
    const uint16_t indices[] = { 0, 1, 2, 3, 4, 5 };
    CHECK(rectangle_write(DESC + 0x200, indices, sizeof indices));
    const rl_orbis_pm4_packet indexed = { .opcode = RL_PM4_DRAW_INDEX_OFFSET_2 };
    rl_orbis_pm4_draw triangles = draw;
    triangles.opcode = indexed.opcode;
    triangles.index_stride = 2;
    triangles.index_addr = DESC + 0x200;
    triangles.index_max = triangles.count;
    bool ok = rl_orbis_draw_catalog(&program, p, &indexed, &triangles);
    if (!ok)
        fprintf(stderr, "V# indexed sampler: %s\n", p->error);
    CHECK(ok == barycentric);
    if (!barycentric)
        CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++) {
            bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
            CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], barycentric && inside ? expected : 0x55555555u);
        }
    rl_orbis_pm4_draw rect = draw;
    rect.primitive = RL_ORBIS_PRIM_RECTANGLES;
    rows[1].param_channels[0] = 0x1F;
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &indexed, &triangles));
    CHECK(strstr(p->error, "PARAM1 shader reads unexported components 0x2"));
    rows[1].param_channels[0] = 0x3F;
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &rect));
    CHECK(strstr(p->error, "missing NGG rectangle parameter module; no lowering yet: NGG indexed matrix launch"));
    rows[1].rect_param_spv = rows[1].param_spv;
    rows[1].rect_param_spv_bytes = rows[1].param_spv_bytes;
    rows[1].param_spv = NULL;
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &indexed, &triangles));
    CHECK(strstr(p->error, "missing NGG parameter module"));
    rows[1].param_spv = mip_diagonal_vert;
    const uint32_t other = 0xFF000070u;
    for (unsigned y = 0; y < 16; y++) {
        for (unsigned x = 0; x < 16; x++) {
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, x, y, 0, &offset));
            uint32_t value = x >= 8 ? other : expected;
            CHECK(rectangle_write(TEXELS + offset, &value, sizeof value));
        }
    }
    const uint32_t scale = 0x40000000u;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C8C, &scale, 1));
    for (uint32_t slot = 1; slot <= 2; slot++) {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C10, &slot, 1));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        CHECK(rl_orbis_draw_catalog(&program, p, &packet, &draw) == barycentric);
        if (!barycentric)
            CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
        for (unsigned y = 0; y < 32; y++) {
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                bool high = slot == 1 ? (x & 4) != 0 : x >= 12;
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x],
                         barycentric && inside ? (high ? other : expected) : 0x55555555u);
            }
        }
    }
    const struct { uint32_t root, index, stride, count, format; const char *stop; } invalid[] = {
        { 3, 1, 1, 32, 0x31014FACu, "sampler V# address or alignment" },
        { DESC + 0x100, 1, 1, 31, 0x31014FACu, "sampler V# index outside buffer" },
        { DESC + 0x100, 1, 1, 32, 0x31014FADu, "OOB_SELECT=3 SWIZZLE=0 WORD3=0x31014fad" },
        { DESC + 0x100, 1, 0x4001, 32, 0x31014FACu, "OOB_SELECT=3 SWIZZLE=1 WORD3=0x31014fac" },
        { DESC + 0x100, 0, 1, 32, 0x31014FACu, "unsupported sampler CLAMP_X" },
        { DESC + 0x100, UINT32_MAX, 1, 32, 0x31014FACu, "sampler V# index outside buffer" },
    };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, &invalid[i].root, 1));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C10, &invalid[i].index, 1));
        vsharp[1] = invalid[i].stride << 16;
        vsharp[2] = invalid[i].count;
        vsharp[3] = invalid[i].format;
        CHECK(rectangle_write(DESC + 0x100, vsharp, sizeof vsharp));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
        if (!strstr(p->error, invalid[i].stop))
            fprintf(stderr, "V# indexed sampler refusal %u: %s\n", i, p->error);
        CHECK(strstr(p->error, invalid[i].stop));
        for (unsigned pixel = 0; pixel < 1024; pixel++)
            CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + pixel], 0x55555555u);
    }
    const uint32_t live_sampler[] = { 0x92, 0xFFF000, 0xA500000, 0 };
    const uint32_t live_root = DESC + 0x100;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, &live_root, 1));
    CHECK(rectangle_write(META + 5 * 16, live_sampler, sizeof live_sampler));
    CHECK(rectangle_write(META + 7 * 16, live_sampler, sizeof live_sampler));
    vsharp[1] = 16u << 16;
    vsharp[2] = 128;
    vsharp[3] = 0x00005204u;
    CHECK(rectangle_write(live_root, vsharp, sizeof vsharp));
    for (unsigned i = 0; i < 65536 / 4; i++)
        g_mem[(TEXELS - BASE) / 4 + i] = expected;
    const struct { uint32_t slot, swizzle; const char *stop; } structured[] = {
        { 5, 0, NULL }, { 7, 0, NULL }, { 8, 0, "ambiguous STRIDE 16 sampler V# bound" },
        { 127, 0, "ambiguous STRIDE 16 sampler V# bound" }, { 128, 0, "sampler V# index outside buffer" },
        { 5, 1, "OOB_SELECT=0 SWIZZLE=1 WORD3=0x00005204" },
    };
    for (unsigned i = 0; i < sizeof structured / sizeof *structured; i++) {
        vsharp[1] = (16u << 16) | (structured[i].swizzle << 30);
        CHECK(rectangle_write(live_root, vsharp, sizeof vsharp));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C10, &structured[i].slot, 1));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        bool render = barycentric && !structured[i].stop;
        const char *stop = structured[i].stop ? structured[i].stop : "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric";
        bool drawn = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        if (drawn != render || (!render && !strstr(p->error, stop)))
            fprintf(stderr, "STRIDE 16 sampler slot %u: %s\n", structured[i].slot, p->error);
        CHECK(drawn == render);
        if (!render)
            CHECK(strstr(p->error, stop));
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], render && inside ? expected : 0x55555555u);
            }
    }
    uint32_t mip_image[] = { TEXELS >> 8, (3u << 30) | (56u << 20), 0x80000003u | (15u << 14),
                             0x90020FACu, 0, 0x700020u, 0, 0 };
    const uint32_t slot = 5;
    vsharp[1] = 16u << 16;
    CHECK(rectangle_write(live_root, vsharp, sizeof vsharp));
    CHECK(rectangle_write(DESC + 12, mip_image, sizeof mip_image));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C10, &slot, 1));
    memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
    p->error[0] = p->detail[0] = 0;
    CHECK(rl_orbis_draw_catalog(&program, p, &packet, &draw) == barycentric);
    if (!barycentric)
        CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++) {
            bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
            CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], barycentric && inside ? expected : 0x55555555u);
        }
    mip_image[5] = 0x700010u;
    CHECK(rectangle_write(DESC + 12, mip_image, sizeof mip_image));
    memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
    CHECK(strstr(p->error, "LAST_LEVEL or MAX_MIP"));
    CHECK(strstr(p->error, "indexed sampler unsupported multilevel texture: 3 levels"));
    for (unsigned pixel = 0; pixel < 1024; pixel++)
        CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + pixel], 0x55555555u);
    const uint32_t one = 0x3F800000u;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C8C, &one, 1));
    const uint32_t block_view[] = { TEXELS >> 8, (3u << 30) | (173u << 20), 15u | (63u << 14),
                              0x90500FACu, 0, 0x700000u, 0, 0 };
    for (unsigned x = 0; x < 256; x++) {
        const uint32_t bc3[] = { 0x00008080u, 0, (x & 32u ? 0x07E0u : 0xF800u), 0 };
        CHECK(rectangle_write(TEXELS + 16 * x, bc3, sizeof bc3));
    }
    CHECK_EQ(rl_orbis_map_fixed(VSHARP_BC3_BIG, 256 * 1024, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(VSHARP_R8_BIG, 2048 * 2048, ro), 0);
    static const uint32_t block_big[] = { VSHARP_BC3_BIG >> 8, (3u << 30) | (173u << 20), 127u | (511u << 14),
                                         0x90500FACu, 0, 0x700000u, 0, 0 };
    static const uint32_t red_big[] = { VSHARP_R8_BIG >> 8, (3u << 30) | (1u << 20), 511u | (2047u << 14),
                                       0x90000800u, 0, 0x700000u, 0, 0 };
    const uint32_t *views[] = { block_view, block_big, red_big };
    for (unsigned fmt = 0; fmt < sizeof views / sizeof *views; fmt++) {
        CHECK(rectangle_write(DESC + 12, views[fmt], sizeof block_view));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        bool drawn = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        if (drawn != barycentric || (!drawn && !strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric")))
            fprintf(stderr, "live indexed texture %s: %s\n", fmt == 2 ? "R8 DST_SEL" : "4KB_S BC3", p->error);
        CHECK(drawn == barycentric);
        if (!drawn)
            CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
        for (unsigned y = 0; y < 32; y++) {
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                bool green = x & (fmt == 0 ? 4u : 2u);
                uint32_t pixel = fmt == 2 ? 0x8B000000u : green ? 0x8000FF00u : 0x800000FFu;
                if (drawn && inside && g_mem[(OUTPUT - BASE) / 4 + 32 * y + x] != pixel)
                    fprintf(stderr, "indexed sample fixture %u pixel %u,%u\n", fmt, x, y);
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], drawn && inside ? pixel : 0x55555555u);
            }
        }
    }
    /** @brief S3TC and RGTC endpoint zero; BPTC mode 6 with identical endpoints and zero indices. */
    static const struct {
        uint32_t format, selectors, bytes;
        uint32_t block[2][4], pixel[2];
    } extra_bc[] = {
        { 169, 0xFAC, 8, {{0xF800}, {0x07E0}}, {0xFF0000FF, 0xFF00FF00} },
        { 175, 0x204, 8, {{0x00FF}, {0x0040}}, {0xFF0000FF, 0xFF000040} },
        { 177, 0x22C, 16, {{0x00FF, 0, 0x0040}, {0x0040, 0, 0x00FF}}, {0xFF0040FF, 0xFF00FF40} },
        { 181, 0xFAC, 16, {{0x001FFFC0, 0x7FFE0000}, {0xFFE00040, 0x7FFE0007}}, {0xFE0000FE, 0xFE00FE00} },
    };
    unsigned extra_errors = 0;
    for (unsigned i = 0; i < sizeof extra_bc / sizeof *extra_bc; i++) {
        uint32_t view[] = { TEXELS >> 8, (3u << 30) | (extra_bc[i].format << 20), 0x800FC00Fu,
                            0x90500000u | extra_bc[i].selectors, 0, 0x700000u, 0, 0 };
        for (unsigned offset = 0; offset < 4096; offset += extra_bc[i].bytes) {
            unsigned variant = !!(offset & (extra_bc[i].bytes == 8 ? 128u : 512u));
            CHECK(rectangle_write(TEXELS + offset, extra_bc[i].block[variant], extra_bc[i].bytes));
        }
        CHECK(rectangle_write(DESC + 12, view, sizeof view));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        bool drawn = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        if (drawn != barycentric || (!drawn && !strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"))) {
            fprintf(stderr, "indexed 4KB_S BC format %u: %s\n", extra_bc[i].format, p->error);
            extra_errors++;
            continue;
        }
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                uint32_t pixel = extra_bc[i].pixel[!!(x & 4u)];
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], drawn && inside ? pixel : 0x55555555u);
            }
    }
    CHECK_EQ(extra_errors, 0);
    fprintf(stderr, "indexed 4KB_S BC1/4/5/7: %s on %s\n",
            barycentric ? "256 exact pixels per format" : "named barycentric refusal and unchanged target", device->name);
    static const struct { unsigned word, change; const char *stop; } bad_bc[] = {
        { 3, 1u << 20, "unsupported texture SW_MODE" },
        { 3, 1u << 16, "unsupported texture" },
        { 4, 15, "PITCH" },
        { 6, 1u << 21, "COMPRESSION_EN" },
        { 0, 1, "4KB_S texture base alignment" },
    };
    for (unsigned i = 0; i < sizeof bad_bc / sizeof *bad_bc; i++) {
        uint32_t invalid_image[8];
        memcpy(invalid_image, block_view, sizeof invalid_image);
        invalid_image[bad_bc[i].word] ^= bad_bc[i].change;
        CHECK(rectangle_write(DESC + 12, invalid_image, sizeof invalid_image));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
        CHECK(strstr(p->error, bad_bc[i].stop));
        for (unsigned pixel = 0; pixel < 1024; pixel++)
            CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + pixel], 0x55555555u);
    }
    fprintf(stderr, "indexed 4KB_S BC3 and R8 selectors: %s on %s\n",
            barycentric ? "64²/512² BC3 and 2048² R8, 256 exact pixels each" : "named barycentric refusal and unchanged target", device->name);
    fprintf(stderr, "V# STRIDE 16: slots 5/7 admitted, 8/127 ambiguous, 128 out of bounds\n");
    fprintf(stderr, "V# indexed sampler: %s on %s\n",
            barycentric ? "256 exact pixels" : "named barycentric refusal and unchanged target", device->name);
    rl_orbis_pm4_free(p);
}
