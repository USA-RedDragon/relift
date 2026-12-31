TEST(pm4_unorm16_material_export)
{
    const rl_orbis_indirect record = { .version = 8, .load_count = 1 };
    rl_orbis_graphics ps = { .stage = 1, .wave_size = 64, .user_sgprs = 2, .requirements = RL_ORBIS_PS_ARITHMETIC,
        .color_format = 5, .ps_input_addr = 2, .shader_mask = 15 };
    rl_orbis_graphics_pair pair = { .pixel = &ps, .pixel_snapshot_images = &record };
    CHECK(rl_orbis_center_export(&pair));
    ps.shader_mask = 3;
    CHECK(!rl_orbis_center_export(&pair));
    ps.shader_mask = 15;
    ps.depth_format = 1;
    CHECK(!rl_orbis_center_export(&pair));
    ps.depth_format = 0;
    ps.color_format = 0x45;
    ps.shader_mask = 255;
    CHECK(!rl_orbis_center_export(&pair));
    ps.color_format = 5;
    ps.shader_mask = 15;
    pair.pixel_snapshot_images = NULL;
    const rl_orbis_pixel_load load = { .words = 4 };
    ps.pixel_load_count = 1;
    ps.pixel_loads = &load;
    CHECK(rl_orbis_scalar_material(&ps));
    CHECK(!rl_orbis_center_export(&pair));
}

TEST(pm4_linked_array_bounds)
{
    enum { DESC = BASE + 0x4000, TEXELS = BASE + 0x10000 };
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(rl_orbis_map_fixed(TEXELS, 256 * 1024, RL_ORBIS_PROT_READ), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = read_mem;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    uint32_t user[] = { DESC, 0 }, flat[128], count = 0;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, user, 2));
    const rl_orbis_pixel_load load = { .root = 1, .words = 8 };
    rl_orbis_graphics ps = { .stage = 1, .wave_size = 64, .user_sgprs = 2, .requirements = RL_ORBIS_PS_ARITHMETIC,
        .color_format = 4, .ps_input_addr = 0x302, .pixel_loads = &load, .pixel_load_count = 1 };
    const rl_orbis_indirect record = { .version = 7, .load_count = 1,
        .samples = { { .dimension = 5, .inline_sampler = { UINT32_MAX } } } };
    const rl_orbis_graphics_pair pair = { .pixel = &ps, .pixel_snapshot_images = &record };
    rl_orbis_texture slot = { 0 };
    const uint32_t small[] = { TEXELS >> 8, (3u << 30) | (56u << 20), 0x80000001u | (7u << 14),
                               0xD0000FACu, 1, 0, 0, 0 };
    CHECK(rectangle_write(DESC, small, sizeof small));
    CHECK(rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, user, &slot, flat, &count));
    CHECK_EQ(slot.depth, 2);
    CHECK_EQ(slot.sampled_format, VK_FORMAT_R8G8B8A8_UNORM);
    ps.requirements |= RL_ORBIS_PS_PERSP_PARAM0 | (2u << 19);
    slot = (rl_orbis_texture){ 0 };
    bool linked_small_view = rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, user, &slot, flat, &count);
    CHECK(!linked_small_view);
    CHECK(strstr(p->error, "layered array needs one 64x64x32"));
    CHECK_EQ(slot.depth, 0);
    p->error[0] = p->detail[0] = 0;
    const uint32_t bounded[] = { TEXELS >> 8, (3u << 30) | (7u << 20), (63u << 14) | 15,
                                 (13u << 28) | (RL_ORBIS_4KB_S << 20) | 0x204, 31, 0x700000, 0, 0 };
    CHECK(rectangle_write(DESC, bounded, sizeof bounded));
    CHECK(rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, user, &slot, flat, &count));
    CHECK_EQ(slot.depth, 32);
    CHECK_EQ(slot.sampled_format, VK_FORMAT_R16_UNORM);
    rl_orbis_pm4_free(p);
}

static unsigned draw_path_reads;
static unsigned skipped_evaluations;

static bool skipped_sampler(uint32_t id, const void *data,
                            bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t *out)
{
    skipped_evaluations++;
    return read_word(data, id, out);
}

static bool draw_path_poison(uint64_t address, void *dst, size_t bytes)
{
    if (address == BASE && bytes == 32) {
        draw_path_reads++;
        return false;
    }
    return read_mem(address, dst, bytes);
}

TEST(pm4_pixel_draw_path)
{
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = draw_path_poison;
    uint32_t user[] = { BASE, 0, 1 }, flat[128], count = 0;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, user, 3));
    rl_orbis_draw_test tests[] = { { 3, 0, 1 }, { 33, 0, 1 }, { 3, 2, 0 } };
    const rl_orbis_draw_path path = { tests, 3 };
    const rl_orbis_pixel_load load = { .root = 1, .words = 8, .guard = UINT32_MAX, .value = 1, .equal = 1 };
    const rl_orbis_graphics ps = { .stage = 1, .wave_size = 64, .user_sgprs = 3, .requirements = RL_ORBIS_PS_ARITHMETIC,
        .pixel_paths = &path, .pixel_path_count = 1, .pixel_loads = &load, .pixel_load_count = 1 };
    rl_orbis_indirect record = { .version = 7, .load_count = 1,
        .samples = { { .dimension = 1, .inline_sampler = { 8 }, .path_id = 1 } } };
    const rl_orbis_graphics_pair pair = { .pixel = &ps, .pixel_snapshot_images = &record };
    rl_orbis_texture slot = { 0 };
    draw_path_reads = 0;
    CHECK(rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, user, &slot, flat, &count));
    CHECK_EQ(count, 1);
    CHECK(slot.internal_zero);
    CHECK_EQ(draw_path_reads, 0);
    rl_orbis_graphics computed = ps;
    computed.pixel_eval = skipped_sampler;
    const rl_orbis_graphics_pair inactive = { .pixel = &computed, .pixel_snapshot_images = &record };
    const uint32_t image[8] = { 0x80000002u, 34, 35, 36, 37, 38, 39, 40 };
    record.samples[0].image_sgpr = UINT32_MAX;
    record.samples[0].image_ids = &image;
    record.samples[0].computed_sampler = true;
    record.samples[0].inline_sampler[0] = 0x80000001u;
    skipped_evaluations = 0;
    CHECK(rl_orbis_pixel_snapshot(p, &packet, &draw, &inactive, user, &slot, flat, &count));
    CHECK(slot.internal_zero);
    CHECK_EQ(skipped_evaluations, 0);
    CHECK_EQ(draw_path_reads, 0);
    record.samples[0].image_sgpr = 0;
    record.samples[0].image_ids = NULL;
    record.samples[0].computed_sampler = false;
    record.samples[0].inline_sampler[0] = 8;
    record.samples[0].path_id = 2;
    CHECK(!rl_orbis_pixel_snapshot(p, &packet, &draw, &pair, user, &slot, flat, &count));
    CHECK(strstr(p->error, "PS snapshot image draw path"));
    p->error[0] = p->detail[0] = 0;
    user[2] = 0;
    CHECK(!rl_orbis_pixel_loads(p, &packet, &draw, &ps, user, flat));
    CHECK(strstr(p->error, "PS scalar draw path"));
    CHECK_EQ(draw_path_reads, 0);
    p->error[0] = p->detail[0] = 0;
    tests[1].source = 2;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(BASE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_pixel_loads(p, &packet, &draw, &ps, user, flat));
    CHECK(strstr(p->error, "PS scalar values unreadable"));
    CHECK_EQ(draw_path_reads, 1);
    rl_orbis_pm4_free(p);
}

static unsigned split_writes;

static bool split_write(uint64_t address, const void *src, size_t bytes)
{
    split_writes++;
    return rectangle_write(address, src, bytes);
}

static bool split_sampler_eval(uint32_t id, const void *data,
                               bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t *out)
{
    (void)data;
    (void)read_word;
    switch (id) {
    case 0x80000003u: *out = 18; break;
    case 0x80000007u: *out = 0x00FFF000; break;
    case 0x80000001u: *out = 0x04500000; break;
    case 0x80000002u: *out = 0; break;
    default: return false;
    }
    return true;
}

TEST(pm4_gfx10_split_descriptor_overlap)
{
#include "filtered_spv.inc"
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { PS = BASE, VS = BASE + 0x100, DESC = BASE + 0x4000, OUTPUT = BASE + 0xC000, TEXELS = BASE + 0x10000 };
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(rl_orbis_map_fixed(TEXELS, 65536, RL_ORBIS_PROT_READ), 0);
    static const uint32_t ps_key[] = { 0xbf810000 }, vs_key[] = { 0xbf800000, 0xbf810000 };
    CHECK(rectangle_write(PS, ps_key, sizeof ps_key));
    CHECK(rectangle_write(VS, vs_key, sizeof vs_key));
    rl_orbis_pixel_load loads[] = {
        { .root = 1, .words = 8 }, { .root = 1, .words = 4, .byte_offset = 32 },
        { .root = 1, .words = 1, .byte_offset = 32 }
    };
    const uint32_t format[8] = { 33, 45, 35, 36, 37, 38, 39, 40 };
    const uint32_t metadata[8] = { 37, 38, 39, 40, 0x80000003u, 0x80000007u, 0x80000001u, 0x80000002u };
    const uint32_t shared_zero[8] = { 33, 34, 35, 36, 37, 38, 39, 45 };
    rl_orbis_indirect recipe = { .row = 0, .version = 7, .load_count = 1,
        .samples = { { .image_sgpr = UINT32_MAX, .dimension = 1, .image_ids = &format, .inline_sampler = { 8 } } } };
    rl_orbis_graphics rows[] = {
        { .code = ps_key, .code_bytes = sizeof ps_key, .spv = Filtered, .spv_bytes = sizeof Filtered,
          .stage = 1, .user_sgprs = 2, .rsrc1_mode = 0xC0000, .ps_input_addr = 0x320, .color_format = 4, .wave_size = 64,
          .dx10_clamp_key = 1, .pixel_loads = loads, .pixel_load_count = 3,
          .requirements = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP |
                          RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_TEXTURE },
        { .code = vs_key, .code_bytes = sizeof vs_key, .spv = mip_diagonal_vert, .spv_bytes = sizeof mip_diagonal_vert,
          .stage = 2, .user_sgprs = 1, .wave_size = 32,
          .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_POS0_ONLY },
    };
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &recipe, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = read_mem;
    p->write = split_write;
    static const struct { unsigned reg, value; } registers[] = {
        { 0x2C08, PS >> 8 }, { 0x2C0A, 0xC0000 }, { 0x2C0B, 4 }, { 0x2C0C, DESC }, { 0x2C0D, 0 },
        { 0x2CC8, VS >> 8 }, { 0x2C8A, 3u << 29 }, { 0x2C8B, (3u << 16) | 2 }, { 0x2C8C, 0x3F800000 },
        { 0xA000, 0 }, { 0xA019, 0 }, { 0xA08F, 15 }, { 0xA191, 0 }, { 0xA192, 0 }, { 0xA1B1, 0x80 },
        { 0xA1B3, 0x320 }, { 0xA1B4, 0x320 }, { 0xA1B6, 0 }, { 0xA1B8, 0 }, { 0xA1C2, 1 },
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
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { OUTPUT, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    const uint32_t table[] = { TEXELS >> 8, (3u << 30) | (56u << 20), 0x8003C003u, 0x91B00FACu,
                               0, 0x700000, 0, 0, 1u << 27, 0, 0, 0 };
    CHECK(rectangle_write(DESC, table, sizeof table));
    CHECK(rectangle_write(DESC + 64 + 32 + 16, table, 16));
    const uint32_t texel = 0xFF317AC5u;
    for (unsigned i = 0; i < 65536 / 4; i++)
        g_mem[(TEXELS - BASE) / 4 + i] = texel;
    const rl_orbis_sample original = recipe.samples[0];
    const rl_orbis_pixel_load inline_load = { .root = 3, .words = 8, .byte_offset = 32 };
    for (unsigned pass = 0; pass < 3; pass++) {
        if (pass == 1) {
            rows[0].user_sgprs = 4;
            rows[0].pixel_loads = &inline_load;
            rows[0].pixel_load_count = 1;
            rows[0].pixel_eval = split_sampler_eval;
            CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0B, (uint32_t[]){ 8, 0, 0, DESC + 64, 0 }, 5));
            recipe.samples[0].image_ids = &metadata;
            recipe.samples[0].computed_sampler = true;
            memcpy(recipe.samples[0].inline_sampler, metadata + 4, 4 * sizeof(uint32_t));
        } else if (pass == 2) {
            rows[0].user_sgprs = 2;
            rows[0].pixel_loads = loads;
            rows[0].pixel_load_count = 3;
            rows[0].pixel_eval = NULL;
            CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0B, (uint32_t[]){ 4, DESC, 0 }, 3));
            recipe.samples[0] = original;
            recipe.samples[0].image_ids = &shared_zero;
            loads[2].byte_offset = 44;
            g_mem[(DESC - BASE) / 4 + 7] = 1;
        }
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        split_writes = 0;
        p->error[0] = p->detail[0] = 0;
        bool ok = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        if (!ok || pass != 2)
            fprintf(stderr, "split descriptor pass %u: writes=%u %s\n", pass, split_writes, p->error);
        CHECK(ok == (pass == 2));
        if (pass == 0) {
            CHECK_EQ(split_writes, 0);
            CHECK(!strcmp(p->error, "unsupported texture FORMAT 128"));
        } else if (pass == 1) {
            CHECK_EQ(split_writes, 0);
            const char prefix[] = "unsupported texture COMPRESSION_EN=0 WRITE_COMPRESS_ENABLE=1 layout=27 format=56 samples=1 "
                                  "layers=0..0 mips=0..0 max_mip=0 type=9; unsupported texture metadata or control";
            CHECK(!strncmp(p->error, prefix, sizeof prefix - 1));
        } else {
            CHECK(split_writes != 0);
        }
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], ok && inside ? texel : 0x55555555u);
            }
    }
    fprintf(stderr, "split descriptors: two zero-write refusals, shared zero exact 256 pixels and padding on %s\n", rl_vkdev()->name);
    rl_orbis_pm4_free(p);
}
