/** @brief Replace the authored smooth lookup by an explicit, constant LOD.
 * Optionally sample the center between a pair of texels to distinguish XY filters. */
static size_t mipdraw_fragment(uint32_t *out, float lod, bool center, unsigned slot)
{
    size_t n = 5;
    memcpy(out, mip_smooth_frag, n * sizeof *out);
    out[3] = 27;
    for (size_t i = 5; i < sizeof mip_smooth_frag / sizeof *mip_smooth_frag;) {
        unsigned op = mip_smooth_frag[i] & 65535, words = mip_smooth_frag[i] >> 16;
        if (op == 54) {
            uint32_t constants[] = { 0x4002B, 6, 24, 0, 0x4002B, 6, 25, 0x3F000000, 0x5002C, 18, 26, 25, 25 };
            memcpy(constants + 3, &lod, sizeof lod);
            memcpy(out + n, constants, sizeof constants);
            n += sizeof constants / sizeof *constants;
        }
        memcpy(out + n, mip_smooth_frag + i, words * sizeof *out);
        if (op == 71 && words == 4 && out[n + 2] == 33)
            out[n + 3] += slot;
        if (op == 87) {
            out[n] = 0x70058;
            if (center)
                out[n + 4] = 26;
            out[n + 5] = 2;
            out[n + 6] = 24;
            n += 2;
        }
        n += words;
        i += words;
    }
    return n * sizeof *out;
}

TEST(pm4_gfx10_indexed_mipdraw)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { DESC = BASE + 0x4000, TEXELS = BASE + 0x10000, OUTPUT = BASE + 0x30000 };
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(rl_orbis_map_fixed(TEXELS, 65536, RL_ORBIS_PROT_READ), 0);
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
    CHECK(rectangle_write(DESC, buffer, sizeof buffer));
    draw.raster.width = draw.raster.right = 32;
    draw.raster.height = draw.raster.bottom = 32;
    draw.color[0].image = (rl_orbis_attachment){ OUTPUT, 32, 32, 128, 4, 0, 0, 32 };
    uint32_t shadow[128] = { 0 }, count = 0;
    uint32_t sampler[] = { 0x92, 4095u << 12, (5u << 20) | (2u << 24) | (2u << 26), 0 };
    uint32_t image[] = { TEXELS >> 8, 0, 0, 0, 0, 0x700030, 0, 0 };
    /** @brief GFX10 AddrLib thin 2D: element origins in the shared tail tile;
     * BC1 level zero is one separate 32x16 block tile after the tail. */
    static const struct {
        unsigned format, mode, w, h, pitch, x[4], y[4], start[4];
    } layouts[] = {
        { 169, 5, 67, 35, 32, { 0, 16, 8, 0 }, { 0, 0, 8, 12 }, { 4096, 0, 0, 0 } },
        { 169, 0, 67, 35, 32, { 0 }, { 0 }, { 2560, 1280, 512, 0 } },
        { 173, 27, 67, 35, 64, { 32, 0, 16, 0 }, { 0, 32, 0, 16 }, { 0 } },
        { 1, 5, 17, 129, 64, { 0, 0, 32, 16 }, { 0, 0, 0, 32 }, { 12288, 4096, 0, 0 } },
        { 1, 27, 17, 9, 256, { 128, 0, 64, 0 }, { 0, 128, 0, 64 }, { 0 } },
        { 1, 5, 17, 9, 64, { 32, 16, 0, 0 }, { 0, 32, 48, 32 }, { 0 } },
        { 1, 0, 17, 9, 256, { 0 }, { 0 }, { 2560, 1280, 512, 0 } },
        { 1, 0, 16, 8, 256, { 0 }, { 0 }, { 1792, 768, 256, 0 } },
    };
    for (unsigned n = 0; n < sizeof layouts / sizeof *layouts; n++) {
        unsigned w = layouts[n].w, h = layouts[n].h, mode = layouts[n].mode;
        bool bc = layouts[n].format >= 169, center = w == 16;
        unsigned bytes = layouts[n].format == 173 ? 16 : bc ? 8 : 1;
        unsigned pipe = mode == 27 ? 0x41 : 0;
        image[0] = (TEXELS >> 8) | pipe;
        image[1] = ((w - 1) << 30) | (layouts[n].format << 20);
        image[2] = ((h - 1) << 14) | ((w - 1) >> 2);
        image[3] = (9u << 28) | (mode << 20) | (3u << 16) | (bc ? 0xFACu : 0x204u);
        memset(g_mem + (TEXELS - BASE) / 4, 0xCC, 65536);
        for (unsigned i = 0; i < 4; i++) {
            unsigned cols = bc ? ((w >> i) + 3) / 4 : w >> i;
            unsigned rows = bc ? ((h >> i) + 3) / 4 : h >> i;
            const uint32_t colors[] = { 0xF800, 0x07E0, 0x001F, 0xFFFF };
            for (unsigned y = 0; y < rows; y++) {
                for (unsigned x = 0; x < cols; x++) {
                    unsigned u = x + layouts[n].x[i], v = y + layouts[n].y[i];
                    uint64_t off = (v * layouts[n].pitch + u) * bytes;
                    if (mode == 5)
                        CHECK(rl_orbis_gfx10_4kb_s_2d_offset(bytes, layouts[n].pitch, u, v, &off));
                    if (mode == 27)
                        CHECK(rl_orbis_gfx10_offset(mode, bytes, layouts[n].pitch, u, v, pipe, &off));
                    uint32_t red = center ? (x >= cols / 2 ? 128u : 0) : 32 * (i + 1);
                    uint32_t block[] = { bytes == 16 ? 0xFFFF : bc ? colors[i] : red, 0, colors[i], 0 };
                    CHECK(rectangle_write(TEXELS + layouts[n].start[i] + off, block, bytes));
                }
            }
        }
        static const struct { float lod; unsigned low, high, xy, mip, expected; } cases[] = {
            { 0, 0, 4095, 5, 2, 0 }, { 1, 0, 4095, 5, 2, 1 }, { 2, 0, 4095, 5, 2, 2 }, { 3, 0, 4095, 5, 2, 3 },
            { 0, 512, 4095, 5, 1, 2 }, { 3, 0, 256, 5, 2, 1 }, { 1.5f, 0, 4095, 5, 2, 4 },
            { 0, 0, 4095, 1, 2, 64 }, { 1, 0, 4095, 1, 2, 128 },
            { 0, 0, 4095, 4, 2, 128 }, { 1, 0, 4095, 4, 2, 64 },
        };
        for (unsigned c = 0; c < sizeof cases / sizeof *cases; c++) {
            if (center != (c >= 7) || (bc && c == 6))
                continue;
            unsigned slot = c & 1;
            recipe.version = slot ? 6 : 4;
            recipe.sampler_vsharp.image_halves[1] = slot;
            sampler[1] = cases[c].low | (cases[c].high << 12);
            sampler[2] = (cases[c].xy << 20) | (2u << 24) | (cases[c].mip << 26);
            CHECK(rectangle_write(DESC + 72, image, sizeof image));
            CHECK(rectangle_write(DESC + 104, image, sizeof image));
            CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
            rl_orbis_texture views[2] = { { .combined = true } };
            count = 0;
            bool decoded = rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count);
            if (!decoded)
                fprintf(stderr, "mipdraw decode: %s\n", p->error);
            CHECK(decoded);
            CHECK_EQ(views[slot].mip_levels, 4);
            CHECK_EQ(count, slot ? 2 : 0);
            for (unsigned i = 0; i < 4; i++) {
                const rl_orbis_texture *t = &views[slot];
                const rl_orbis_attachment *a = i ? &t->extra_mips[i - 1] : &t->image;
                CHECK_EQ(a->address, TEXELS + layouts[n].start[i]);
                CHECK_EQ(a->pipe_bank_xor, pipe);
                CHECK_EQ(i ? t->extra_x[i - 1] : t->tail_x, layouts[n].x[i]);
                CHECK_EQ(i ? t->extra_y[i - 1] : t->tail_y, layouts[n].y[i]);
            }
            uint32_t frag[sizeof mip_smooth_frag / 4 + 15];
            size_t size = mipdraw_fragment(frag, cases[c].lod, center, slot);
            rl_orbis_draw_programs modules = { mip_diagonal_vert, frag, sizeof mip_diagonal_vert, size,
                rl_vkdev(), .abi = abi, .texture = views, .texture_count = count, .fragment_shadow = slot ? shadow : NULL };
            uint32_t *output = g_mem + (OUTPUT - BASE) / 4;
            memset(output, 0x55, 4096);
            bool ok = rl_orbis_draw_execute(&modules, p, &packet, &draw);
            if (!ok)
                fprintf(stderr, "mipdraw render: %s\n", p->error);
            CHECK(ok);
            const uint32_t colors[] = { 0xFF0000FF, 0xFF00FF00, 0xFFFF0000, 0xFFFFFFFF };
            unsigned index = cases[c].expected;
            uint32_t pixel = bc ? colors[index] : 0xFF000000u | (center ? index : index == 4 ? 80 : 32 * (index + 1));
            for (unsigned y = 0; y < 32; y++)
                for (unsigned x = 0; x < 32; x++) {
                    bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                    CHECK_EQ(output[32 * y + x], inside ? pixel : 0x55555555u);
                }
        }
    }
    recipe.version = 4;
    recipe.sampler_vsharp.image_halves[1] = 0;
    sampler[2] = (5u << 20) | (2u << 24) | (2u << 26);
    CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
    for (unsigned base = 0; base < 14; base++) {
        uint32_t strip[] = { TEXELS >> 8, (3u << 30) | (1u << 20), 4095,
                             0x900E0204u | (base << 12), 0, 0x7000E0, 0, 0 };
        CHECK(rectangle_write(DESC + 72, strip, sizeof strip));
        rl_orbis_texture views[2] = { { .combined = true } };
        CHECK(rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count));
        CHECK_EQ(views[0].mip_levels, 15 - base);
        CHECK_EQ(views[0].image.width, 16384u >> base);
        const rl_orbis_attachment *last = &views[0].extra_mips[13 - base];
        CHECK_EQ(last->width, 1);
        CHECK_EQ(last->height, 1);
        CHECK_EQ(last->address, TEXELS);
        CHECK_EQ(last->pitch, 256);
    }
    CHECK(rectangle_write(DESC + 72, image, sizeof image));
    draw.color[0].image.address = TEXELS;
    draw.color[0].image.storage_rows = 1;
    rl_orbis_texture overlap[2] = { { .combined = true } };
    CHECK(!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], overlap, shadow, &count));
    CHECK(strstr(p->error, "texture overlaps active attachment"));
    draw.color[0].image.address = OUTPUT;
    draw.color[0].image.storage_rows = 32;
    const struct { unsigned word, flip; const char *message; } misses[] = {
        { 3, 4u << 12, "BASE_LEVEL" }, { 5, 2u << 4, "MAX_MIP" },
        { 4, 1, "mip PITCH" }, { 6, 1, "metadata or control" },
        { 8, 1u << 15, "normalized sampler coordinates" }, { 8, 4u << 6, "CLAMP_Z" },
        { 8, 1u << 27, "TRUNC_COORD" }, { 8, 1u << 9, "MAX_ANISO_RATIO" },
        { 9, (4095u << 12) | 1, "MIN_LOD exceeds MAX_LOD" },
        { 10, 1, "LOD_BIAS" }, { 10, 1u << 26, "MIP_FILTER" },
        { 10, 1u << 24, "Z_FILTER" }, { 10, 2u << 22, "XY_MIN_FILTER" },
    };
    for (unsigned i = 0; i < sizeof misses / sizeof *misses; i++) {
        unsigned word = misses[i].word;
        uint32_t *field = word < 8 ? image + word : sampler + (word - 8);
        *field ^= misses[i].flip;
        CHECK(rectangle_write(DESC + 72, image, sizeof image));
        CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
        *field ^= misses[i].flip;
        rl_orbis_texture views[2] = { { .combined = true } };
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count));
        if (!strstr(p->error, misses[i].message))
            fprintf(stderr, "mipdraw refusal %u: %s\n", i, p->error);
        CHECK(strstr(p->error, misses[i].message));
    }
    rl_orbis_pm4_free(p);
}
