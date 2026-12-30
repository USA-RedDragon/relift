enum { R8_TILED = 0x100000, R8_LINEAR = 0x1000000 };
static uint8_t *r8_tiles;
static size_t r8_bytes;

static bool indexed_r8_read(uint64_t addr, void *dst, size_t n)
{
    if (addr < R8_TILED)
        return read_mem(addr, dst, n);
    if (addr >= R8_LINEAR) {
        if (addr - R8_LINEAR > 2048 * 2048 || n > 2048 * 2048 - (addr - R8_LINEAR))
            return false;
        memset(dst, 211, n);
    } else {
        if (addr - R8_TILED > r8_bytes || n > r8_bytes - (addr - R8_TILED))
            return false;
        memcpy(dst, r8_tiles + (addr - R8_TILED), n);
    }
    return true;
}

/** @brief AddrLib 64KB_R_X 8bpp, zero pipe/bank XOR. Each mask gives
 * the offset bits toggled by one coordinate bit within a 256x256 tile. */
static unsigned indexed_r8_offset(unsigned x, unsigned y, unsigned tiles)
{
    static const unsigned xm[] = { 1, 2, 4, 0x140, 0x200, 0x800, 0x2400, 0x8000 };
    static const unsigned ym[] = { 16, 8, 32, 0x100, 0x280, 0x400, 0x1800, 0x4000 };
    unsigned offset = (y / 256 * tiles + x / 256) * 65536;
    for (unsigned bit = 0; bit < 8; bit++) {
        if (x & (1u << bit))
            offset ^= xm[bit];
        if (y & (1u << bit))
            offset ^= ym[bit];
    }
    return offset;
}

TEST(pm4_gfx10_indexed_r8_level)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { DESC = BASE + 0x4000, OUTPUT = BASE + 0x8000 };
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = indexed_r8_read;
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
    uint32_t sampler[] = { 0x92, 4095u << 12, (5u << 20) | (2u << 24) | (2u << 26), 0 };
    CHECK(rectangle_write(DESC, buffer, sizeof buffer));
    CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
    uint32_t images[] = {
        R8_LINEAR >> 8, (3u << 30) | (1u << 20), (2047u << 14) | 511, 0x90000800, 0, 7u << 20, 0, 0,
        R8_TILED >> 8, 0, 0, (9u << 28) | (RL_ORBIS_64KB_R_X << 20) | 0x800, 0, 7u << 20, 0, 0,
    };
    uint32_t shadow[128] = { 0 };
    static const struct { unsigned width, height, pitch, rows; } sizes[] = {
        { 12, 44, 256, 256 }, { 256, 256, 256, 256 }, { 262, 266, 512, 512 }, { 3840, 2160, 3840, 2304 },
    };
    for (unsigned size = 0; size < sizeof sizes / sizeof *sizes; size++) {
        unsigned w = sizes[size].width, h = sizes[size].height, pitch = sizes[size].pitch;
        images[9] = ((w - 1) << 30) | (1u << 20);
        images[10] = ((h - 1) << 14) | ((w - 1) >> 2);
        CHECK(rectangle_write(DESC + 72, images, sizeof images));
        bool large = w == 3840;
        unsigned ow = large ? 16 : w, oh = large ? 16 : h;
        draw.raster.x = -(float)ow / 2;
        draw.raster.y = -(float)oh / 2;
        draw.raster.width = 2 * ow;
        draw.raster.height = 2 * oh;
        draw.raster.right = ow;
        draw.raster.bottom = oh;
        draw.color[0].image = (rl_orbis_attachment){ OUTPUT, ow, oh, 4 * ow, 4, 0, 0, oh };
        r8_bytes = pitch * sizes[size].rows;
        r8_tiles = malloc(r8_bytes);
        CHECK(r8_tiles != NULL);
        memset(r8_tiles, large ? 73 : 0xCC, r8_bytes);
        if (large) {
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 1, pitch, w - 1, h - 1, 0, &offset));
            CHECK_EQ(offset, 0x86B27F);
            CHECK_EQ(offset, indexed_r8_offset(w - 1, h - 1, 15));
        } else {
            for (unsigned y = 0; y < h; y++)
                for (unsigned x = 0; x < w; x++)
                    r8_tiles[indexed_r8_offset(x, y, pitch / 256)] = (uint8_t)(x * 13 + y * 37);
        }
        for (unsigned path = 0; path < 3; path++) {
            bool pair = path != 2;
            recipe.version = pair ? 6 : 4;
            recipe.sampler_vsharp.image_halves[0] = path == 0;
            recipe.sampler_vsharp.image_halves[1] = path == 1;
            abi[1][2] = DESC + (pair ? 64 : 96);
            CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, abi[1], 5));
            rl_orbis_texture views[2] = { { .combined = true } };
            uint32_t count = 0;
            if (!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count)) {
                fprintf(stderr, "indexed R8 path %u: %s\n", path, p->error);
                CHECK(false);
            }
            CHECK_EQ(count, pair ? 2 : 0);
            CHECK(!memcmp(g_mem + (DESC + 72 - BASE) / 4, images, sizeof images));
            CHECK(!memcmp(g_mem + (DESC + 144 - BASE) / 4, sampler, sizeof sampler));
            for (unsigned slot = 0; slot < (pair ? 2u : 1u); slot++) {
                bool tiled = slot == (path == 1);
                const rl_orbis_texture *v = &views[slot];
                CHECK_EQ(v->sampled_format, VK_FORMAT_R8_UNORM);
                CHECK_EQ(v->selectors, 0x800);
                CHECK(v->combined && v->remap && v->min_linear && v->mag_linear && v->mip_linear);
                CHECK(v->clamp_x == 2 && v->clamp_y == 2 && v->anisotropy == 1);
                CHECK(v->min_lod == 0 && v->max_lod == 4095 / 256.0f);
                CHECK_EQ(v->image.address, tiled ? R8_TILED : R8_LINEAR);
                CHECK_EQ(v->image.mode, tiled ? RL_ORBIS_64KB_R_X : 0);
                CHECK_EQ(v->image.pipe_bank_xor, 0);
                CHECK_EQ(v->image.bytes_per_pixel, 1);
                CHECK_EQ(v->image.width, tiled ? w : 2048);
                CHECK_EQ(v->image.height, tiled ? h : 2048);
                CHECK_EQ(v->image.pitch, tiled ? pitch : 2048);
                CHECK_EQ(v->image.storage_rows, tiled ? sizes[size].rows : 2048);
                /** @brief Select the real binding in the portable implicit sampler, leaving both views bound. */
                uint32_t frag[sizeof mip_smooth_frag / sizeof(uint32_t)];
                memcpy(frag, mip_smooth_frag, sizeof frag);
                CHECK(frag[60] == 0x40047 && frag[62] == 33 && frag[63] == 3);
                frag[63] += slot;
                rl_orbis_draw_programs modules = { mip_diagonal_vert, frag, sizeof mip_diagonal_vert, sizeof frag,
                    rl_vkdev(), .abi = abi, .texture = views, .texture_count = count, .fragment_shadow = pair ? shadow : NULL };
                uint32_t *out = g_mem + (OUTPUT - BASE) / 4;
                CHECK(OUTPUT - BASE + 4 * ow * oh <= sizeof g_mem);
                memset(out, 0x55, 4 * ow * oh);
                if (!rl_orbis_draw_execute(&modules, p, &packet, &draw)) {
                    fprintf(stderr, "indexed R8 draw: %s\n", p->error);
                    CHECK(false);
                }
                for (unsigned y = 0; y < oh; y++) {
                    for (unsigned x = 0; x < ow; x++) {
                        uint32_t alpha = !tiled ? 211 : large ? 73 : (x * 13 + y * 37) & 255;
                        CHECK_EQ(out[ow * y + x], alpha << 24);
                    }
                }
                fprintf(stderr, "indexed R8 %ux%u path %u slot %u: %u exact pixels on %s\n",
                        w, h, path, slot, ow * oh, rl_vkdev()->name);
            }
        }
        free(r8_tiles);
        r8_tiles = NULL;
    }
    static const struct { unsigned word, flip; const char *stop; } misses[] = {
        { 0, 1, "RESOURCE_LEVEL" }, { 0, 1u << 6, "RESOURCE_LEVEL" }, { 1, 6u << 20, "RESOURCE_LEVEL" },
        { 1, 1u << 8, "MIN_LOD or control" }, { 2, 1u << 12, "WORD2 reserved" },
        { 3, 0xA04, "RESOURCE_LEVEL" }, { 3, 1u << 12, "BASE_LEVEL" }, { 3, 1u << 16, "LAST_LEVEL" },
        { 3, (27u ^ 5u) << 20, "RESOURCE_LEVEL" }, { 3, 4u << 28, "requires a 2D texture" },
        { 4, 3839, "PITCH" }, { 5, 16, "RESOURCE_LEVEL" }, { 5, 1u << 20, "RESOURCE_LEVEL" },
        { 6, 1, "metadata or control" }, { 7, 1, "metadata or control" },
        { 8, 2, "RESOURCE_LEVEL" }, { 8, 2u << 3, "RESOURCE_LEVEL" }, { 8, 2u << 6, "RESOURCE_LEVEL" },
        { 8, 1u << 9, "MAX_ANISO_RATIO" }, { 8, 1u << 15, "RESOURCE_LEVEL" }, { 8, 1u << 27, "TRUNC_COORD" },
        { 9, 1, "RESOURCE_LEVEL" }, { 9, 1u << 12, "RESOURCE_LEVEL" }, { 10, 1, "LOD_BIAS" },
        { 10, 1u << 20, "RESOURCE_LEVEL" }, { 10, 1u << 22, "RESOURCE_LEVEL" },
        { 10, 2u << 24, "RESOURCE_LEVEL" }, { 10, 2u << 26, "RESOURCE_LEVEL" }, { 11, 1u << 30, "RESOURCE_LEVEL" },
    };
    recipe.version = 6;
    abi[1][2] = DESC + 64;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, abi[1], 5));
    for (unsigned slot = 0; slot < 2; slot++) {
        recipe.sampler_vsharp.image_halves[0] = 1 - slot;
        recipe.sampler_vsharp.image_halves[1] = slot;
        for (unsigned i = 0; i < sizeof misses / sizeof *misses; i++) {
            unsigned word = misses[i].word;
            /** @brief Both slots share one sampler. A malformed S# can stop
             * at the linear view before the tiled image in the other order. */
            if (slot && word >= 8)
                continue;
            uint32_t *value = word < 8 ? images + 8 + word : sampler + (word - 8);
            *value ^= misses[i].flip;
            CHECK(rectangle_write(DESC + 72, images, sizeof images));
            CHECK(rectangle_write(DESC + 144, sampler, sizeof sampler));
            *value ^= misses[i].flip;
            rl_orbis_texture views[2] = { 0 };
            uint32_t count = 0;
            p->error[0] = p->detail[0] = 0;
            CHECK(!rl_orbis_indirect_sample(&program, p, &packet, &draw, &ps, abi[1], views, shadow, &count));
            if (!strstr(p->error, misses[i].stop))
                fprintf(stderr, "indexed R8 slot %u miss %u: %s\n", slot, i, p->error);
            CHECK(strstr(p->error, misses[i].stop));
        }
    }
    fprintf(stderr, "indexed R8: %zu named refusals; image misses in both pair orders\n", sizeof misses / sizeof *misses);
    rl_orbis_pm4_free(p);
}
