#include "pixel_discard_snapshot_compare_spv.inc"

static bool compare_sampler_eval(uint32_t id, const void *data,
                                 bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t *out)
{
    if (id != 0x80000001u || !read_word(data, 49, out))
        return false;
    *out ^= 5u << 12;
    return true;
}

TEST(pm4_gfx10_discard_snapshot_compare)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { descriptor = 0x3000, source = 0x4000, depth = 0x6000, target = 0x8000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(BASE, 3 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t vs[] = { 0xbf810000u };
    const rl_orbis_pixel_load loads[] = {
        { .root = 1, .words = 8 }, { .root = 1, .words = 8, .byte_offset = 32 }, { .root = 1, .words = 4, .byte_offset = 64 }
    };
    rl_orbis_indirect indirect = { .row = 0, .version = 7, .load_count = 2,
        .samples = { { .image_sgpr = 0, .dimension = 1, .inline_sampler = { UINT32_MAX } },
                     { .image_sgpr = 8, .dimension = 1, .inline_sampler = { 16 }, .depth_compare = true } } };
    rl_orbis_graphics rows[] = {
        { DiscardSnapshotCompareCode, DiscardSnapshotCompare, sizeof DiscardSnapshotCompareCode, sizeof DiscardSnapshotCompare,
          1, 2, 0xc0000, 0, 9, 64, .requirements = RL_ORBIS_PS_DISCARD_LOAD | RL_ORBIS_PS_INLINE_SAMPLER |
              RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_DX10_CLAMP, .dx10_clamp_key = 1, .pixel_loads = loads, .pixel_load_count = 3 },
        { vs, mip_diagonal_vert, sizeof vs, sizeof mip_diagonal_vert, 3, 1, 0, 0, 0, 32, .source = BASE + 256 },
    };
    const rl_orbis_program catalog = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &indirect, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    p->ordered_memory = true;
    memcpy(g_mem, DiscardSnapshotCompareCode, sizeof DiscardSnapshotCompareCode);
    memcpy(g_mem + 64, vs, sizeof vs);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 4, BASE + descriptor, 0 }, 6));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (BASE + 256) >> 8, 0, 0, 2, 0x3f800000 }, 5));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; ++i) {
        rl_orbis_pm4_space space = state[i] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
        CHECK(rl_orbis_pm4_set(p, space, state[i], (uint32_t[]){ 0 }, 1));
    }
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 0, 0 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x40 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 1u << 23 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA08F, (uint32_t[]){ 15 }, 1));
    const uint32_t table[] = {
        (BASE + source) >> 8, (3u << 30) | (56u << 20), 0x8003c003u, 0x90000facu, 63, 0, 0, 0,
        (BASE + depth) >> 8, (3u << 30) | (22u << 20), 0x8003c003u, 0x90000804u, 63, 0, 0, 0,
        0, 0, 0, 0,
    };
    memcpy(g_mem + descriptor / 4, table, sizeof table);
    for (unsigned i = 0; i < 1024; ++i)
        g_mem[depth / 4 + i] = 0x3f200000u;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE + target, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    const struct { uint32_t op, texel, expected; } cases[] = {
        { 1, 0xff102035u, 0xffffff35u },
        { 4, 0xff102035u, 0xff000035u },
        { 1, 0x00102035u, 0xffff0000u },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        g_mem[descriptor / 4 + 16] = (1u << 27) | (cases[i].op << 12) | 18;
        g_mem[source / 4 + 64] = cases[i].texel;
        for (unsigned n = 0; n < 1024; n++)
            g_mem[target / 4 + n] = 0xffff0000u;
        if (!rl_orbis_draw_catalog(&catalog, p, &packet, &draw)) {
            fprintf(stderr, "snapshot depth compare case %u: %s\n", i, p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool covered = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], covered ? cases[i].expected : 0xffff0000u);
            }
        if (!i) {
            rl_ps_inputs *inputs = rl_ps_inputs_new();
            uint32_t first[1024], again[1024];
            CHECK(inputs != NULL);
            CHECK(rl_orbis_draw_isolated(&catalog, p, &packet, &draw, inputs, first, sizeof first));
            CHECK(!memcmp(first, g_mem + target / 4, sizeof first));
            g_mem[source / 4 + 64] = cases[2].texel;
            g_mem[descriptor / 4 + 16] = (1u << 27) | (cases[1].op << 12) | 18;
            g_mem[target / 4] = 0;
            CHECK(rl_orbis_draw_isolated(&catalog, p, &packet, &draw, inputs, again, sizeof again));
            CHECK(!memcmp(first, again, sizeof first));
            CHECK_EQ(g_mem[target / 4], 0);
            rl_ps_inputs_free(inputs);
        }
    }
    rl_orbis_sample color = indirect.samples[0];
    const uint32_t split[8] = { 33, 34, 35, 36, 45, 46, 47, 48 };
    const uint32_t missing[8] = { 33, 34, 35, 36, 45, 46, 47, 53 };
    indirect.samples[0].image_sgpr = UINT32_MAX;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot computed image metadata"));
    p->error[0] = p->detail[0] = 0;
    indirect.samples[0].image_sgpr = 0;
    indirect.samples[0].image_ids = &split;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot computed image metadata"));
    p->error[0] = p->detail[0] = 0;
    indirect.samples[0].image_sgpr = UINT32_MAX;
    indirect.samples[0].image_ids = &missing;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot computed image source"));
    p->error[0] = p->detail[0] = 0;
    indirect.samples[0].image_ids = &split;
    g_mem[descriptor / 4 + 13] = 1u << 24;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "unsupported texture WORD5 reserved bits"));
    p->error[0] = p->detail[0] = 0;
    g_mem[descriptor / 4 + 13] = 0;
    g_mem[descriptor / 4 + 5] = 1u << 24;
    g_mem[source / 4 + 64] = cases[0].texel;
    CHECK(rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++) {
            bool covered = x >= 8 && x < 24 && y >= 8 && y < 24;
            CHECK_EQ(g_mem[target / 4 + y * 32 + x], covered ? cases[0].expected : 0xffff0000u);
            g_mem[target / 4 + y * 32 + x] = 0xffff0000u;
        }
    g_mem[descriptor / 4 + 5] = 0;
    indirect.samples[0] = color;
    rl_orbis_sample original = indirect.samples[1];
    rows[0].pixel_eval = compare_sampler_eval;
    indirect.samples[1] = (rl_orbis_sample){ .image_sgpr = 8, .dimension = 1, .depth_compare = true,
        .computed_sampler = true, .inline_sampler = { 0x80000001u, 50, 51, 52 } };
    g_mem[source / 4 + 64] = cases[0].texel;
    CHECK(rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++) {
            bool covered = x >= 8 && x < 24 && y >= 8 && y < 24;
            CHECK_EQ(g_mem[target / 4 + y * 32 + x], covered ? cases[1].expected : 0xffff0000u);
            g_mem[target / 4 + y * 32 + x] = 0xffff0000u;
        }
    indirect.samples[1].inline_sampler[3] = 53;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot computed sampler source"));
    p->error[0] = p->detail[0] = 0;
    indirect.samples[1].inline_sampler[3] = 52;
    g_mem[descriptor / 4 + 19] = 1u << 12;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "WORD3 reserved bits"));
    p->error[0] = p->detail[0] = 0;
    rows[0].pixel_eval = NULL;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot computed sampler metadata"));
    p->error[0] = p->detail[0] = 0;
    for (unsigned n = 0; n < 1024; n++)
        CHECK_EQ(g_mem[target / 4 + n], 0xffff0000u);
    indirect.samples[1] = original;
    indirect.samples[1].literal_word3 = true;
    indirect.samples[1].inline_sampler[0] = 49;
    g_mem[descriptor / 4 + 19] = 1u << 12;
    g_mem[source / 4 + 64] = cases[0].texel;
    CHECK(rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++) {
            bool covered = x >= 8 && x < 24 && y >= 8 && y < 24;
            CHECK_EQ(g_mem[target / 4 + y * 32 + x], covered ? cases[0].expected : 0xffff0000u);
            g_mem[target / 4 + y * 32 + x] = 0xffff0000u;
        }
    indirect.samples[1].constant_sampler = true;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot constant_sampler and literal_word3"));
    p->error[0] = 0;
    indirect.samples[1].constant_sampler = false;
    indirect.samples[1].inline_sampler[3] = 1u << 12;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot image slot metadata"));
    p->error[0] = 0;
    indirect.samples[1].inline_sampler[3] = 0;
    indirect.samples[1].inline_sampler[0] = 1;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot sampler prefix"));
    p->error[0] = 0;
    indirect.samples[1].literal_word3 = false;
    indirect.samples[1].inline_sampler[0] = 16;
    g_mem[descriptor / 4 + 19] = 0;
    indirect.samples[1].allow_skipped = 1;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot image and sampler guard mismatch"));
    p->error[0] = 0;
    indirect.samples[1].allow_skipped = 0;
    indirect.samples[1].query_lod = true;
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "PS snapshot IMAGE_SAMPLE_C_LZ metadata"));
    indirect.samples[1].query_lod = false;
    p->error[0] = 0;
    g_mem[descriptor / 4 + 9] = table[1];
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "IMAGE_SAMPLE_C_LZ requires a linear single-level D32 view"));
    for (unsigned n = 0; n < 1024; n++)
        CHECK_EQ(g_mem[target / 4 + n], 0xffff0000u);
    fprintf(stderr, "discard snapshot compare: exact pixels on %s\n", rl_vkdev()->name);
    rl_orbis_pm4_free(p);
}
