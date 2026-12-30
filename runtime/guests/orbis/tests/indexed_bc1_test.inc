static void indexed_bc_level(const char *name, unsigned format, uint32_t vk_format,
                             const uint32_t blocks[5][4], const uint32_t pixels[5])
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { DESC = BASE + 0x4000, TEXELS = BASE + 0x8000, OTHER = BASE + 0xC000, OUTPUT = BASE + 0x10000 };
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(rl_orbis_map_fixed(TEXELS, 2 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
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
    unsigned selectors = format == 175 ? 0x204 : format == 177 ? 0x22C : 0xFAC;
    uint32_t other[] = { OTHER >> 8, (3u << 30) | (169u << 20), 3u << 14,
                         (9u << 28) | (RL_ORBIS_4KB_S << 20) | 0xFACu, 0, 7u << 20, 0, 0 };
    CHECK(rectangle_write(OTHER, (uint32_t[]){ 0x07E0, 0 }, 8));
    uint32_t image[] = { TEXELS >> 8, 0, 0,
                         (9u << 28) | (RL_ORBIS_4KB_S << 20) | selectors, 0, 7u << 20, 0, 0 };
    uint32_t sampler[] = { 0x92, 4095u << 12, (5u << 20) | (2u << 24) | (2u << 26), 0 };
    CHECK(rectangle_write(DESC, buffer, sizeof buffer));
    CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
    uint32_t shadow[128] = { 0 }, count = 0;
    rl_orbis_texture views[2] = { 0 };
    unsigned bytes = format == 169 || format == 170 || format == 175 ? 8 : 16;
    unsigned tile_width = 256 / bytes;
    if (format == 181) {
        uint32_t large[8];
        memcpy(large, image, sizeof large);
        large[0] = 0x400000u >> 8;
        large[1] = (3u << 30) | (format << 20);
        large[2] = (1023u << 14) | 511u;
        CHECK(rectangle_write(DESC + 72, large, sizeof large));
        views[0] = (rl_orbis_texture){ .combined = true };
        if (!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count)) {
            fprintf(stderr, "indexed BC7: %s\n", p->error);
            CHECK(false);
        }
        CHECK_EQ(views[0].image.width, 2048);
        CHECK_EQ(views[0].image.height, 1024);
        CHECK_EQ(views[0].image.pitch, 8192);
        CHECK_EQ(views[0].image.storage_rows, 256);
        uint64_t last;
        CHECK(rl_orbis_gfx10_4kb_s_2d_offset(16, 512, 511, 255, &last));
        CHECK_EQ(last + 16, 2048 * 1024);
    }
    const struct { unsigned width, height, columns, rows; } sizes[] = {
        { 12, 44, 1, 1 }, { 4 * tile_width, 64, 1, 1 }, { 4 * tile_width + 6, 70, 2, 2 },
    };
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        unsigned w = sizes[i].width, h = sizes[i].height, tiles = sizes[i].columns;
        draw.raster.width = draw.raster.right = 2 * w;
        draw.raster.height = draw.raster.bottom = 2 * h;
        draw.color[0].image = (rl_orbis_attachment){ OUTPUT, 2 * w, 2 * h, 8 * w, 4, 0, 0, 2 * h };
        image[1] = ((w - 1) << 30) | (format << 20);
        /** @brief AddrLib GFX10 4K_S, 8-byte elements: X0 Y0 Y1 X1 X2 Y2 X3 Y3 X4 above bit 2;
         * 16-byte elements: Y0 Y1 X0 X1 Y2 X2 Y3 X3 above bit 3. */
        static const unsigned col8[] = {
            0, 8, 64, 72, 128, 136, 192, 200, 512, 520, 576, 584, 640, 648, 704, 712,
            2048, 2056, 2112, 2120, 2176, 2184, 2240, 2248, 2560, 2568, 2624, 2632, 2688, 2696, 2752, 2760,
        };
        static const unsigned row[] = { 0, 16, 32, 48, 256, 272, 288, 304, 1024, 1040, 1056, 1072, 1280, 1296, 1312, 1328 };
        static const unsigned col16[] = { 0, 64, 128, 192, 512, 576, 640, 704, 2048, 2112, 2176, 2240, 2560, 2624, 2688, 2752 };
        const unsigned *col = bytes == 8 ? col8 : col16;
        memset(g_mem + (TEXELS - BASE) / 4, 0xCC, 4096 * tiles * sizes[i].rows);
        for (unsigned y = 0; y < (h + 3) / 4; y++) {
            for (unsigned x = 0; x < (w + 3) / 4; x++) {
                unsigned pos = 4096 * (y / 16 * tiles + x / tile_width) + row[y % 16] + col[x % tile_width];
                uint64_t offset;
                CHECK(rl_orbis_gfx10_4kb_s_2d_offset(bytes, tile_width * tiles, x, y, &offset));
                CHECK_EQ(offset, pos);
                CHECK(rectangle_write(TEXELS + pos, blocks[(3 * y + x) % 5], bytes));
            }
        }
        static const struct { bool set, other_set, pair; unsigned target; } paths[] = {
            { true, true, false, 0 }, { true, true, true, 0 }, { true, true, true, 1 },
            { false, false, false, 0 }, { false, false, true, 0 }, { false, false, true, 1 },
            { false, true, true, 0 }, { false, true, true, 1 },
        };
        for (unsigned path = 0; path < sizeof paths / sizeof *paths; path++) {
            bool set = paths[path].set, pair = paths[path].pair;
            unsigned target = paths[path].target;
            recipe.version = pair ? 6 : 4;
            recipe.sampler_vsharp.image_halves[0] = target;
            recipe.sampler_vsharp.image_halves[1] = pair && !target;
            image[2] = ((h - 1) << 14) | ((w - 1) >> 2) | ((uint32_t)set << 31);
            other[2] = (3u << 14) | ((uint32_t)paths[path].other_set << 31);
            CHECK(rectangle_write(DESC + 72, image, sizeof image));
            CHECK(rectangle_write(DESC + 104, other, sizeof other));
            views[0] = (rl_orbis_texture){ .combined = true };
            views[1] = (rl_orbis_texture){ 0 };
            count = 0;
            if (!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count)) {
                fprintf(stderr, "indexed %s path %u: %s\n", name, path, p->error);
                CHECK(false);
            }
            CHECK_EQ(count, pair ? 2 : 0);
            CHECK(!memcmp(g_mem + (DESC + 72 - BASE) / 4, image, sizeof image));
            CHECK(!memcmp(g_mem + (DESC + 104 - BASE) / 4, other, sizeof other));
            CHECK(!memcmp(g_mem + (DESC + 144 - BASE) / 4, sampler, sizeof sampler));
            CHECK_EQ(views[target].image.address, TEXELS);
            CHECK_EQ(views[target].image.pipe_bank_xor, 0);
            CHECK_EQ(views[target].block_format, vk_format);
            CHECK_EQ(views[target].selectors, selectors);
            CHECK(views[target].min_linear && views[target].mag_linear && views[target].mip_linear && !views[target].remap);
            CHECK(views[target].clamp_x == 2 && views[target].clamp_y == 2 && views[target].anisotropy == 1);
            CHECK(views[target].min_lod == 0 && views[target].max_lod == 4095 / 256.0f);
            CHECK_EQ(views[target].image.width, w);
            CHECK_EQ(views[target].image.height, h);
            CHECK_EQ(views[target].image.bytes_per_pixel, bytes);
            CHECK_EQ(views[target].image.pitch, 256 * tiles);
            CHECK_EQ(views[target].image.storage_rows, 16 * sizes[i].rows);
            CHECK_EQ(views[target].image.mode, RL_ORBIS_4KB_S);
            for (unsigned slot = 0; slot < (pair ? 2u : 1u); slot++) {
                uint32_t frag[sizeof mip_smooth_frag / sizeof(uint32_t)];
                memcpy(frag, mip_smooth_frag, sizeof frag);
                CHECK(frag[60] == 0x40047 && frag[62] == 33 && frag[63] == 3);
                frag[63] += slot;
                rl_orbis_draw_programs modules = { mip_diagonal_vert, frag, sizeof mip_diagonal_vert, sizeof frag,
                    rl_vkdev(), .abi = abi, .texture = views, .texture_count = count, .fragment_shadow = pair ? shadow : NULL };
                uint32_t *output = g_mem + (OUTPUT - BASE) / 4;
                memset(output, 0x55, 2 * w * 2 * h * 4);
                if (!rl_orbis_draw_execute(&modules, p, &packet, &draw)) {
                    fprintf(stderr, "indexed %s draw: %s\n", name, p->error);
                    CHECK(false);
                }
                for (unsigned y = 0; y < 2 * h; y++) {
                    for (unsigned x = 0; x < 2 * w; x++) {
                        bool inside = x >= w / 2 && x < 3 * w / 2 && y >= h / 2 && y < 3 * h / 2;
                        uint32_t expected = 0x55555555u;
                        if (inside)
                            expected = slot == target ? pixels[(3 * ((y - h / 2) / 4) + (x - w / 2) / 4) % 5] : 0xFF00FF00u;
                        CHECK_EQ(output[2 * w * y + x], expected);
                    }
                }
            }
            fprintf(stderr, "indexed %s %ux%u v%u bit %u other %u slot %u: %u exact pixels and padding per binding on %s\n",
                    name, w, h, (unsigned)recipe.version, (unsigned)set, (unsigned)paths[path].other_set, target, w * h, rl_vkdev()->name);
        }
    }
    const struct { unsigned word, flip; const char *stop; } misses[] = {
        { 0, 1, "4KB_S texture base alignment" }, { 1, (format ^ (format == 175 ? 169u : 175u)) << 20, "RESOURCE_LEVEL" },
        { 1, (format ^ 176u) << 20, "unsupported texture FORMAT 176" }, { 1, (format ^ (format == 177 ? 171u : 177u)) << 20, "RESOURCE_LEVEL" },
        { 1, (format ^ 178u) << 20, "unsupported texture FORMAT 178" }, { 1, (format ^ 179u) << 20, "unsupported texture FORMAT 179" },
        { 1, (format ^ 180u) << 20, "unsupported texture FORMAT 180" },
        { 1, 1u << 8, "MIN_LOD or control" }, { 1, 1u << 29, "MIN_LOD or control" },
        { 2, 1u << 12, "WORD2 reserved" }, { 2, 1u << 30, "WORD2 reserved" },
        { 3, selectors == 0xFAC ? 1u : 4u, "RESOURCE_LEVEL" }, { 3, 1u << 12, "BASE_LEVEL" }, { 3, 1u << 16, "LAST_LEVEL" },
        { 3, 5u << 20, "RESOURCE_LEVEL" }, { 3, (5u ^ 27u) << 20, "RESOURCE_LEVEL" }, { 3, 1u << 25, "BC_SWIZZLE" }, { 3, 4u << 28, "requires a 2D texture" },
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
    for (unsigned path = 0; path < 3; path++) {
        other[2] = 3u << 14;
        CHECK(rectangle_write(DESC + 104, other, sizeof other));
        recipe.version = path ? 6 : 4;
        recipe.sampler_vsharp.image_halves[0] = path == 2;
        recipe.sampler_vsharp.image_halves[1] = path == 1;
        for (unsigned i = 0; i < sizeof misses / sizeof *misses; i++) {
            unsigned word = misses[i].word;
            uint32_t *value = word < 8 ? image + word : sampler + (word - 8);
            *value ^= misses[i].flip;
            uint32_t bad[8];
            memcpy(bad, image, sizeof bad);
            if (((bad[3] >> 20) & 31) == RL_ORBIS_64KB_R_X)
                bad[0] |= 1;
            CHECK(rectangle_write(DESC + 72, bad, sizeof bad));
            CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
            *value ^= misses[i].flip;
            views[0] = (rl_orbis_texture){ .combined = true };
            p->error[0] = p->detail[0] = 0;
            CHECK(!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count));
            if (!strstr(p->error, misses[i].stop))
                fprintf(stderr, "indexed %s miss %u: %s\n", name, i, p->error);
            CHECK(strstr(p->error, misses[i].stop));
        }
    }
    fprintf(stderr, "indexed %s: %zu named field refusals in single and both pair orders\n", name, sizeof misses / sizeof *misses);
    rl_orbis_pm4_free(p);
}

static const uint32_t indexed_bc1_blocks[5][4] = { { 0xF800 }, { 0x02A0 }, { 0x001F }, { 0xFFFF0000, UINT32_MAX }, { 0xFFFF } };

TEST(pm4_gfx10_indexed_bc1_level)
{
    static const uint32_t pixels[] = { 0xFF0000FF, 0xFF005500, 0xFFFF0000, 0, 0xFFFFFFFF };
    indexed_bc_level("BC1", 169, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, indexed_bc1_blocks, pixels);
}

/** @brief RGB 85/255 decodes to 23/255 after sRGB conversion and RGBA8 rounding. Alpha stays linear. */
TEST(pm4_gfx10_indexed_bc1_srgb_level)
{
    static const uint32_t pixels[] = { 0xFF0000FF, 0xFF001700, 0xFFFF0000, 0, 0xFFFFFFFF };
    indexed_bc_level("BC1_SRGB", 170, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, indexed_bc1_blocks, pixels);
}

static const uint32_t indexed_bc2_blocks[5][4] = {
    { UINT32_MAX, UINT32_MAX, 0xF800 }, { 0x88888888, 0x88888888, 0x02A0 }, { 0x44444444, 0x44444444, 0x001F },
    { 0 }, { UINT32_MAX, UINT32_MAX, 0xFFFF },
};

TEST(pm4_gfx10_indexed_bc2_level)
{
    static const uint32_t pixels[] = { 0xFF0000FF, 0x88005500, 0x44FF0000, 0, 0xFFFFFFFF };
    indexed_bc_level("BC2", 171, VK_FORMAT_BC2_UNORM_BLOCK, indexed_bc2_blocks, pixels);
}

TEST(pm4_gfx10_indexed_bc2_srgb_level)
{
    static const uint32_t pixels[] = { 0xFF0000FF, 0x88001700, 0x44FF0000, 0, 0xFFFFFFFF };
    indexed_bc_level("BC2_SRGB", 172, VK_FORMAT_BC2_SRGB_BLOCK, indexed_bc2_blocks, pixels);
}

TEST(pm4_gfx10_indexed_bc3_srgb_level)
{
    static const uint32_t blocks[5][4] = { { 255, 0, 0xF800 }, { 129, 0, 0x02A0 }, { 65, 0, 0x001F }, { 0 }, { 255, 0, 0xFFFF } };
    static const uint32_t pixels[] = { 0xFF0000FF, 0x81001700, 0x41FF0000, 0, 0xFFFFFFFF };
    indexed_bc_level("BC3_SRGB", 174, VK_FORMAT_BC3_SRGB_BLOCK, blocks, pixels);
}

/** @brief BC7 mode 6, equal endpoints with shared low bit per endpoint, all indices zero. */
static const uint32_t indexed_bc7_blocks[5][4] = {
    { 0x001FFFC0, 0xFFFE0000, 1 }, { 0xA5400040, 0xC0800002, 1 }, { 0x40, 0xA041FFF8, 1 },
    { 0x40 }, { 0xFFFFFFC0, 0xFFFFFFFF, 1 },
};

TEST(pm4_gfx10_indexed_bc7_level)
{
    static const uint32_t pixels[] = { 0xFF0101FF, 0x81015501, 0x41FF0101, 0, 0xFFFFFFFF };
    indexed_bc_level("BC7", 181, VK_FORMAT_BC7_UNORM_BLOCK, indexed_bc7_blocks, pixels);
}

TEST(pm4_gfx10_indexed_bc7_srgb_level)
{
    static const uint32_t pixels[] = { 0xFF0000FF, 0x81001700, 0x41FF0000, 0, 0xFFFFFFFF };
    indexed_bc_level("BC7_SRGB", 182, VK_FORMAT_BC7_SRGB_BLOCK, indexed_bc7_blocks, pixels);
}
TEST(pm4_gfx10_indexed_bc4_level)
{
    static const uint32_t blocks[5][4] = { { 255 }, { 64 }, { 193 }, { 0 }, { 85 } };
    static const uint32_t pixels[] = { 0xFF0000FF, 0xFF000040, 0xFF0000C1, 0xFF000000, 0xFF000055 };
    indexed_bc_level("BC4", 175, VK_FORMAT_BC4_UNORM_BLOCK, blocks, pixels);
}

TEST(pm4_gfx10_indexed_bc5_level)
{
    static const uint32_t blocks[5][4] = { { 255, 0, 64 }, { 64, 0, 255 }, { 193, 0, 64 }, { 0, 0, 85 }, { 85, 0, 0 } };
    static const uint32_t pixels[] = { 0xFF0040FF, 0xFF00FF40, 0xFF0040C1, 0xFF005500, 0xFF000055 };
    indexed_bc_level("BC5", 177, VK_FORMAT_BC5_UNORM_BLOCK, blocks, pixels);
}
