#include "multi-image-snapshot-spv.inc"

static unsigned multi_descriptor_reads, multi_volume_reads;

static bool multi_image_read(uint64_t address, void *dst, size_t bytes)
{
    multi_descriptor_reads += address == BASE + 0x4078;
    multi_volume_reads += address == BASE + 0x14000;
    return read_mem(address, dst, bytes);
}

TEST(pm4_gfx10_ordered_multi_image_snapshot)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { PS = BASE, VS = BASE + 0x100, DESC = BASE + 0x4000, CONSTANTS = BASE + 0x8000,
           OUTPUT = BASE + 0xC000, T0 = BASE + 0x10000, T1 = T0 + 0x1000, T2 = T1 + 0x1000,
           T3 = BASE + 0x14000 };
    const uint32_t ro = RL_ORBIS_PROT_READ;
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(CONSTANTS, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(T0, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(T3, RL_ORBIS_PAGE, ro), 0);
    static const uint32_t ps_key[] = { 0xbf810000 }, vs_key[] = { 0xbf800000, 0xbf810000 };
    CHECK(rectangle_write(PS, ps_key, sizeof ps_key));
    CHECK(rectangle_write(VS, vs_key, sizeof vs_key));
    static const rl_orbis_graphics rows[] = {
        { .code = ps_key, .code_bytes = sizeof ps_key, .spv = multi_image_snapshot_spv, .spv_bytes = sizeof multi_image_snapshot_spv,
          .stage = 1, .user_sgprs = 2, .rsrc1_mode = 0xC0000, .ps_input_addr = 2, .color_format = 4, .wave_size = 64,
          .dx10_clamp_key = 1, .param_channels = { 0xFF },
          .requirements = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_COMBINED_SAMPLER |
                          RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1 },
        { .code = vs_key, .code_bytes = sizeof vs_key, .spv = mip_diagonal_vert, .spv_bytes = sizeof mip_diagonal_vert,
          .stage = 2, .user_sgprs = 1, .wave_size = 32, .param_channels = { 0xFF },
          .param_spv = mip_diagonal_vert, .param_spv_bytes = sizeof mip_diagonal_vert,
          .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | (1u << 8) },
    };
    rl_orbis_indirect recipe = {
        .version = 3, .load_count = 6,
        .loads = {
            { .byte_offset = 0x18, .words = 16, .dst_sgpr = 8 },
            { .byte_offset = 0x58, .words = 8, .dst_sgpr = 24 },
            { .byte_offset = 0x98, .words = 2, .dst_sgpr = 106 },
            { .root_sgpr = 106, .byte_offset = 0x70, .words = 8, .dst_sgpr = 48 },
            { .root_sgpr = 106, .words = 16, .dst_sgpr = 56 },
            { .byte_offset = 0x78, .words = 8, .dst_sgpr = 72, .guard_sgpr_plus1 = 49 },
        },
        .samples = {
            { .image_sgpr = 0, .dimension = 1, .inline_sampler = { 0x92, 0xFFF000, 0x6500000, 0 } },
            { .image_sgpr = 8, .dimension = 1, .inline_sampler = { 0x92, 0xFFF000, 0x6500000, 0 } },
            { .image_sgpr = 16, .dimension = 1, .inline_sampler = { 0x92, 0xFFF000, 0x6500000, 0 } },
            { .image_sgpr = 50, .dimension = 2, .inline_sampler = { 0x92, 0xFFF000, 0x6500000, 0 }, .allow_skipped = 1 },
        },
    };
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &recipe, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = multi_image_read;
    p->write = rectangle_write;
    static const struct { unsigned reg, value; } registers[] = {
        { 0x2C08, PS >> 8 }, { 0x2C0A, 0xC0000 }, { 0x2C0B, 4 }, { 0x2C0C, DESC }, { 0x2C0D, 0 },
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
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { OUTPUT, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    const uint32_t pointer[] = { CONSTANTS, 0 };
    CHECK(rectangle_write(DESC + 0x98, pointer, sizeof pointer));
    uint8_t *bytes = (uint8_t *)g_mem;
    memset(bytes + CONSTANTS - BASE, 0, 0x90);
    const uint32_t plane_addrs[] = { T0, T1, T2 };
    const uint32_t plane_offsets[] = { 0x18, 0x38, 0x58 };
    for (unsigned slot = 0; slot < 3; slot++) {
        const uint32_t t[] = { plane_addrs[slot] >> 8, 0x40100000, 1u << 14, 0x90000204, 0, 0x700000, 0, 0 };
        CHECK(rectangle_write(DESC + plane_offsets[slot], t, sizeof t));
        memset(bytes + plane_addrs[slot] - BASE, 0xBE, 512);
        bytes[plane_addrs[slot] - BASE + 257] = (uint8_t)(0x11u * (slot + 1));
    }
    uint32_t volume[] = { T3 >> 8, 56u << 20, 0, 0xA0500FAC, 0, 0x700000, 0, 0 };
    uint32_t volume_pixel = 0xFF804020u;
    CHECK(rectangle_write(T3, &volume_pixel, sizeof volume_pixel));
    const rlvk_dev *device = rl_vkdev();
    bool barycentric = false;
    for (uint32_t i = 0; i < device->ndevice_exts; i++)
        barycentric |= !strcmp(device->device_exts[i], "VK_KHR_fragment_shader_barycentric");
    static const uint32_t wanted[] = { 0xFF332211u, 0xFF332255u, 0xFF336655u, 0xFF776655u, 0xFF804020u };
    for (unsigned i = 0; i < sizeof wanted / sizeof *wanted; i++) {
        if (i >= 1 && i <= 3)
            bytes[plane_addrs[i - 1] - BASE + 257] = (uint8_t)(0x44 + 0x11 * i);
        if (i == 4) {
            const uint32_t guard = 1;
            CHECK(rectangle_write(CONSTANTS + 0x70, &guard, sizeof guard));
            CHECK(rectangle_write(DESC + 0x78, volume, sizeof volume));
        }
        multi_descriptor_reads = multi_volume_reads = 0;
        memset(bytes + OUTPUT - BASE, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        bool ok = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        if (ok != barycentric)
            fprintf(stderr, "ordered multi-image snapshot %u: %s\n", i, p->error);
        CHECK(ok == barycentric);
        if (!barycentric)
            CHECK(strstr(p->error, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric"));
        CHECK_EQ(multi_descriptor_reads, i == 4);
        CHECK_EQ(multi_volume_reads, barycentric && i == 4);
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + 32 * y + x], barycentric && inside ? wanted[i] : 0x55555555u);
            }
    }
    volume[1] |= 1u << 30;
    CHECK(rectangle_write(DESC + 0x78, volume, sizeof volume));
    memset(bytes + OUTPUT - BASE, 0x55, 4096);
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
    CHECK(strstr(p->error, "multi-image 3D texture; requires one RGBA8 tile-5 texel"));
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + i], 0x55555555u);
    const uint32_t skip = 0;
    CHECK(rectangle_write(CONSTANTS + 0x70, &skip, sizeof skip));
    recipe.samples[3].allow_skipped = 0;
    p->error[0] = p->detail[0] = 0;
    multi_descriptor_reads = multi_volume_reads = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
    CHECK(strstr(p->error, "multi-image sample descriptor was not fetched"));
    CHECK_EQ(multi_descriptor_reads, 0);
    CHECK_EQ(multi_volume_reads, 0);
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + i], 0x55555555u);
    fprintf(stderr, "ordered multi-image snapshot: %s on %s\n",
            barycentric ? "five exact 256-pixel cases" : "named barycentric refusal and unchanged target", device->name);
    rl_orbis_pm4_free(p);
}
