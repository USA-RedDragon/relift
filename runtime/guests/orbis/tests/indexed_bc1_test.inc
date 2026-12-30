TEST(pm4_gfx10_indexed_bc1_level)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { DESC = BASE + 0x4000, TEXELS = BASE + 0x8000, OUTPUT = BASE + 0x10000 };
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(rl_orbis_map_fixed(TEXELS, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = read_mem;
    p->write = rectangle_write;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .max_depth = 1 },
        .color[0] = { .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    const rl_orbis_graphics ps = { .stage = 1, .user_sgprs = 5, .requirements = RL_ORBIS_PS_INLINE_SAMPLER |
        RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER };
    rl_orbis_indirect recipe = { .version = 4, .sampler_vsharp = { .index_sgpr = 4, .image_root_sgpr = 2, .image_byte_offset = 8 } };
    const rl_orbis_program program = { .gfx10 = true, .graphics = &ps, .graphics_count = 1, .indirect = &recipe, .indirect_count = 1 };
    uint32_t abi[2][36] = { { 0x3F800000u }, { DESC, 0, DESC + 64, 0, 1 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, abi[1], 5));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    const uint32_t buffer[] = { DESC + 128, 16u << 16, 32, 0x5204 };
    uint32_t image[] = { TEXELS >> 8, 0, 0,
                         (9u << 28) | (RL_ORBIS_4KB_S << 20) | 0xFACu, 0, 7u << 20, 0, 0 };
    uint32_t sampler[] = { 0x92, 4095u << 12, (5u << 20) | (2u << 24) | (2u << 26), 0 };
    CHECK(rectangle_write(DESC, buffer, sizeof buffer));
    CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
    uint32_t shadow[128], count = 0;
    rl_orbis_texture views[2] = { 0 };
    static const struct { unsigned width, height, columns, rows; } sizes[] = {
        { 12, 44, 1, 1 }, { 128, 64, 1, 1 }, { 134, 70, 2, 2 },
    };
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        unsigned w = sizes[i].width, h = sizes[i].height, tiles = sizes[i].columns;
        draw.raster.width = draw.raster.right = 2 * w;
        draw.raster.height = draw.raster.bottom = 2 * h;
        draw.color[0].image = (rl_orbis_attachment){ OUTPUT, 2 * w, 2 * h, 8 * w, 4, 0, 0, 2 * h };
        image[1] = ((w - 1) << 30) | (169u << 20);
        image[2] = ((h - 1) << 14) | ((w - 1) >> 2);
        CHECK(rectangle_write(DESC + 72, image, sizeof image));
        views[0] = (rl_orbis_texture){ .combined = true };
        if (!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count)) {
            fprintf(stderr, "indexed BC1: %s\n", p->error);
            CHECK(false);
        }
        CHECK(!memcmp(g_mem + (DESC + 72 - BASE) / 4, image, sizeof image));
        CHECK(!memcmp(g_mem + (DESC + 144 - BASE) / 4, sampler, sizeof sampler));
        CHECK_EQ(views[0].block_format, VK_FORMAT_BC1_RGBA_UNORM_BLOCK);
        CHECK_EQ(views[0].selectors, 0xFAC);
        CHECK(views[0].min_linear && views[0].mag_linear && views[0].mip_linear && !views[0].remap);
        CHECK(views[0].clamp_x == 2 && views[0].clamp_y == 2 && views[0].anisotropy == 1);
        CHECK(views[0].min_lod == 0 && views[0].max_lod == 4095 / 256.0f);
        CHECK_EQ(views[0].image.width, w);
        CHECK_EQ(views[0].image.height, h);
        CHECK_EQ(views[0].image.bytes_per_pixel, 8);
        CHECK_EQ(views[0].image.pitch, 256 * tiles);
        CHECK_EQ(views[0].image.storage_rows, 16 * sizes[i].rows);
        CHECK_EQ(views[0].image.mode, RL_ORBIS_4KB_S);
        /** @brief AddrLib GFX10 4K_S, 8-byte elements: X0 Y0 Y1 X1 X2 Y2 X3 Y3 X4 above bit 2. */
        static const unsigned col[] = {
            0, 8, 64, 72, 128, 136, 192, 200, 512, 520, 576, 584, 640, 648, 704, 712,
            2048, 2056, 2112, 2120, 2176, 2184, 2240, 2248, 2560, 2568, 2624, 2632, 2688, 2696, 2752, 2760,
        };
        static const unsigned row[] = { 0, 16, 32, 48, 256, 272, 288, 304, 1024, 1040, 1056, 1072, 1280, 1296, 1312, 1328 };
        static const uint32_t blocks[][2] = { { 0xF800, 0 }, { 0x02A0, 0 }, { 0x001F, 0 }, { 0xFFFF0000, UINT32_MAX }, { 0xFFFF, 0 } };
        static const uint32_t pixels[] = { 0xFF0000FF, 0xFF005500, 0xFFFF0000, 0, 0xFFFFFFFF };
        memset(g_mem + (TEXELS - BASE) / 4, 0xCC, 4096 * tiles * sizes[i].rows);
        for (unsigned y = 0; y < (h + 3) / 4; y++) {
            for (unsigned x = 0; x < (w + 3) / 4; x++) {
                unsigned pos = 4096 * (y / 16 * tiles + x / 32) + row[y % 16] + col[x % 32];
                uint64_t offset;
                CHECK(rl_orbis_gfx10_4kb_s_2d_offset(8, 32 * tiles, x, y, &offset));
                CHECK_EQ(offset, pos);
                CHECK(rectangle_write(TEXELS + pos, blocks[(3 * y + x) % 5], 8));
            }
        }
        rl_orbis_draw_programs modules = { mip_diagonal_vert, mip_smooth_frag, sizeof mip_diagonal_vert,
                                           sizeof mip_smooth_frag, rl_vkdev(), .abi = abi, .texture = views };
        uint32_t *output = g_mem + (OUTPUT - BASE) / 4;
        memset(output, 0x55, 2 * w * 2 * h * 4);
        if (!rl_orbis_draw_execute(&modules, p, &packet, &draw)) {
            fprintf(stderr, "indexed BC1 draw: %s\n", p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 2 * h; y++) {
            for (unsigned x = 0; x < 2 * w; x++) {
                bool inside = x >= w / 2 && x < 3 * w / 2 && y >= h / 2 && y < 3 * h / 2;
                uint32_t expected = inside ? pixels[(3 * ((y - h / 2) / 4) + (x - w / 2) / 4) % 5] : 0x55555555u;
                CHECK_EQ(output[2 * w * y + x], expected);
            }
        }
        fprintf(stderr, "indexed BC1: %ux%u exact %u pixels and padding on %s\n", w, h, w * h, rl_vkdev()->name);
    }
    static const struct { unsigned word, flip; const char *stop; } misses[] = {
        { 0, 1, "4KB_S texture base alignment" }, { 1, 3u << 20, "RESOURCE_LEVEL" },
        { 1, 1u << 8, "MIN_LOD or control" }, { 1, 1u << 29, "MIN_LOD or control" },
        { 2, 1u << 12, "WORD2 reserved" }, { 2, 1u << 30, "WORD2 reserved" },
        { 3, 1, "RESOURCE_LEVEL" }, { 3, 1u << 12, "BASE_LEVEL" }, { 3, 1u << 16, "LAST_LEVEL" },
        { 3, 5u << 20, "RESOURCE_LEVEL" }, { 3, 1u << 25, "BC_SWIZZLE" }, { 3, 4u << 28, "requires a 2D texture" },
        { 4, 1, "PITCH" }, { 5, 1, "ARRAY_PITCH" }, { 5, 16, "RESOURCE_LEVEL" }, { 5, 1u << 20, "RESOURCE_LEVEL" },
        { 5, 1u << 8, "MIN_LOD_WARN" }, { 5, 1u << 23, "CORNER_SAMPLES" }, { 5, 1u << 24, "WORD5 reserved" },
        { 5, 1u << 25, "LOD_HDW_CNT_EN" }, { 5, 1u << 26, "PRT_DEFAULT" }, { 5, 1u << 31, "BIG_PAGE" },
        { 6, 1, "metadata or control" }, { 6, 1u << 20, "WRITE_COMPRESS_ENABLE" },
        { 6, 1u << 21, "COMPRESSION_EN" }, { 7, 1, "metadata or control" },
        { 8, 2, "RESOURCE_LEVEL" }, { 8, 2u << 3, "RESOURCE_LEVEL" }, { 8, 2u << 6, "RESOURCE_LEVEL" },
        { 8, 1u << 9, "MAX_ANISO_RATIO" }, { 8, 1u << 12, "DEPTH_COMPARE_FUNC" }, { 8, 1u << 15, "RESOURCE_LEVEL" },
        { 8, 1u << 16, "ANISO_THRESHOLD" }, { 8, 1u << 19, "MC_COORD_TRUNC" }, { 8, 1u << 20, "FORCE_DEGAMMA" },
        { 8, 1u << 21, "ANISO_BIAS" }, { 8, 1u << 27, "TRUNC_COORD" }, { 8, 1u << 28, "DISABLE_CUBE_WRAP" },
        { 8, 1u << 29, "FILTER_MODE" }, { 8, 1u << 31, "SKIP_DEGAMMA" },
        { 9, 1, "RESOURCE_LEVEL" }, { 9, 1u << 12, "RESOURCE_LEVEL" }, { 9, 1u << 24, "PERF_MIP" }, { 9, 1u << 28, "PERF_Z" },
        { 10, 1, "LOD_BIAS" }, { 10, 1u << 14, "LOD_BIAS_SEC" }, { 10, 1u << 20, "RESOURCE_LEVEL" },
        { 10, 1u << 22, "RESOURCE_LEVEL" }, { 10, 2u << 24, "RESOURCE_LEVEL" }, { 10, 2u << 26, "RESOURCE_LEVEL" },
        { 10, 1u << 28, "MIP_POINT_PRECLAMP" }, { 10, 1u << 29, "ANISO_OVERRIDE" },
        { 10, 1u << 30, "BLEND_ZERO_PRT" }, { 10, 1u << 31, "WORD2 reserved" },
        { 11, 1, "BORDER_COLOR_PTR" }, { 11, 1u << 12, "WORD3 reserved" }, { 11, 1u << 30, "RESOURCE_LEVEL" },
    };
    for (unsigned i = 0; i < sizeof misses / sizeof *misses; i++) {
        unsigned word = misses[i].word;
        uint32_t *value = word < 8 ? image + word : sampler + (word - 8);
        *value ^= misses[i].flip;
        CHECK(rectangle_write(DESC + 72, image, sizeof image));
        CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
        *value ^= misses[i].flip;
        views[0] = (rl_orbis_texture){ .combined = true };
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count));
        if (!strstr(p->error, misses[i].stop))
            fprintf(stderr, "indexed BC1 miss %u: %s\n", i, p->error);
        CHECK(strstr(p->error, misses[i].stop));
    }
    CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
    views[0] = (rl_orbis_texture){ .combined = true };
    recipe.version = 6;
    recipe.sampler_vsharp.image_halves[1] = 1;
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count));
    CHECK(strstr(p->error, "RESOURCE_LEVEL"));
    fprintf(stderr, "indexed BC1: %zu named field refusals and version 6 pair refused\n", sizeof misses / sizeof *misses);
    rl_orbis_pm4_free(p);
}
