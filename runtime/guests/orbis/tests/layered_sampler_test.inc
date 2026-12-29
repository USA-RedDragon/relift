enum { LAYERED_BASE = BASE + 0x40000 };
static uint16_t layered_texels[32 * 64 * 64];

static bool layered_read(uint64_t addr, void *dst, size_t bytes)
{
    if (addr < LAYERED_BASE)
        return read_mem(addr, dst, bytes);
    if (addr - LAYERED_BASE > sizeof layered_texels || bytes > sizeof layered_texels - (addr - LAYERED_BASE))
        return false;
    memcpy(dst, (const uint8_t *)layered_texels + (addr - LAYERED_BASE), bytes);
    return true;
}

TEST(pm4_gfx10_layered_sampler_pixels)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { PS = BASE, VS = BASE + 0x1000, DESC = BASE + 0x4000, META = BASE + 0x8000,
           OUTPUT = BASE + 0xC000, TEXELS = BASE + 0x10000 };
    const uint32_t ro = RL_ORBIS_PROT_READ;
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(META, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(TEXELS, 65536, ro), 0);
#include "layered_sampler_spv.inc"
    static const uint32_t vs_key[] = { 0xbf800000, 0xbf810000 };
    CHECK(graphics[0].code_bytes <= VS - PS);
    memcpy(g_mem + (PS - BASE) / 4, graphics[0].code, graphics[0].code_bytes);
    memcpy(g_mem + (VS - BASE) / 4, vs_key, sizeof vs_key);
    rl_orbis_graphics rows[] = { graphics[0],
        { .code = vs_key, .code_bytes = sizeof vs_key, .spv = inline_strip_vert, .spv_bytes = sizeof inline_strip_vert,
          .stage = 2, .user_sgprs = 1, .wave_size = 32, .param_channels = { 0x3F },
          .param_spv = inline_strip_vert, .param_spv_bytes = sizeof inline_strip_vert,
          .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | (1u << 8) },
    };
    const rl_orbis_indirect recipe = indirect[0];
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &recipe, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = layered_read;
    p->write = rectangle_write;
    static const struct { unsigned reg, value; } registers[] = {
        { 0x2C08, PS >> 8 }, { 0x2C0A, 0x2C0000 }, { 0x2C0B, 10 }, { 0x2C0C, DESC + 0x100 }, { 0x2C0D, 0 },
        { 0x2C0E, DESC }, { 0x2C0F, 0 }, { 0x2C10, 1 },
        { 0x2CC8, VS >> 8 }, { 0x2C8A, 3u << 29 }, { 0x2C8B, (3u << 16) | 2 }, { 0x2C8C, 0x3F800000 },
        { 0xA000, 0 }, { 0xA019, 0 }, { 0xA08F, 15 }, { 0xA191, 0 }, { 0xA192, 1 }, { 0xA1B1, 2 },
        { 0xA1B3, 0x302 }, { 0xA1B4, 0x302 }, { 0xA1B6, 2 }, { 0xA1B8, 1u << 24 }, { 0xA1C2, 1 },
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
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 4, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLE_STRIP,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { OUTPUT, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    CHECK_EQ(rl_orbis_map_fixed(LAYERED_BASE, sizeof layered_texels, ro), 0);
    const uint32_t buffer[] = { META, 16u << 16, 128, 0x5204 };
    uint32_t sampler[] = { 0x92, 4095u << 12, (5u << 20) | (2u << 24) | (2u << 26), 0 };
    uint32_t root[] = {
        DESC + 0x200, 0,
        LAYERED_BASE >> 8, (3u << 30) | (7u << 20), (63u << 14) | 15, 0xD0500204, 31, 0x700000, 0, 0,
        TEXELS >> 8, (3u << 30) | (77u << 20), 63, 0x90000FAC, 0, 0x700000, 0, 0,
    };
    CHECK(rectangle_write(DESC + 0x100, buffer, sizeof buffer));
    CHECK(rectangle_write(META + 16, sampler, sizeof sampler));
    for (unsigned i = 0; i < 1024; i++)
        g_mem[(TEXELS - BASE) / 4 + i] = 0x3F000000;
    const struct { unsigned index, flip; uint32_t frame; const char *reason; } cases[] = {
        { 0, 1, 0x42000000, "layered scalar address" },
        { 0, 0, 0x7F800000, "layered scalar value" },
        { 0, 0, 0x3FC00000, "layered scalar value" },
        { 0, 0, 0xBF800000, "layered scalar value" },
        { 3, 1 << 20, 0x42000000, "layered array" },
        { 4, 1, 0x42000000, "layered array" },
        { 5, 1 << 20, 0x42000000, "layered array" },
        { 6, 1, 0x42000000, "layered array" },
        { 8, 1, 0x42000000, "layered array" },
        { 11, 1 << 20, 0x42000000, "layered sample" },
        { 12, 1, 0x42000000, "layered sample" },
        { 13, 1, 0x42000000, "layered sample" },
        { 16, 1, 0x42000000, "layered sample" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        root[cases[i].index] ^= cases[i].flip;
        CHECK(rectangle_write(DESC + 8, root, sizeof root));
        root[cases[i].index] ^= cases[i].flip;
        CHECK(rectangle_write(DESC + 0x200, &cases[i].frame, 4));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
        if (!strstr(p->error, cases[i].reason))
            fprintf(stderr, "layered near miss %u: %s\n", i, p->error);
        CHECK(strstr(p->error, cases[i].reason));
        for (unsigned pixel = 0; pixel < 1024; pixel++)
            CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + pixel], 0x55555555u);
    }
    CHECK(rectangle_write(DESC + 8, root, sizeof root));
    for (unsigned bit = 0; bit < 128; bit++) {
        sampler[bit / 32] ^= 1u << (bit % 32);
        CHECK(rectangle_write(META + 16, sampler, sizeof sampler));
        sampler[bit / 32] ^= 1u << (bit % 32);
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
        if (!strstr(p->error, "layered sampler"))
            fprintf(stderr, "layered sampler near miss %u: %s\n", bit, p->error);
        CHECK(strstr(p->error, "layered sampler"));
        for (unsigned pixel = 0; pixel < 1024; pixel++)
            CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + pixel], 0x55555555u);
    }
    CHECK(rectangle_write(META + 16, sampler, sizeof sampler));
    const rlvk_dev *device = rl_vkdev();
    bool barycentric = false;
    for (uint32_t i = 0; i < device->ndevice_exts; i++)
        barycentric |= !strcmp(device->device_exts[i], "VK_KHR_fragment_shader_barycentric");
    for (unsigned z = 0; z < 32; z++)
        for (unsigned y = 0; y < 64; y++)
            for (unsigned x = 0; x < 64; x++) {
                unsigned off = (x & 7) | ((y & 7) << 3) | ((x & 8) << 3) | ((y & 8) << 4) |
                    ((x & 16) << 4) | ((y & 16) << 5) | ((x & 32) << 5) | ((y & 32) << 6);
                const uint16_t values[] = { 0, 65535, 32768 };
                layered_texels[z * 4096 + off] = values[(x + 2 * y + z) % 3];
            }
    for (unsigned z = 0; z < 32; z++) {
        float frame = 480.0f + z;
        CHECK(rectangle_write(DESC + 0x200, &frame, 4));
        memset(g_mem + (OUTPUT - BASE) / 4, 0x55, 4096);
        p->error[0] = p->detail[0] = 0;
        bool ok = rl_orbis_draw_catalog(&program, p, &packet, &draw);
        const char *missing = "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric";
        if (ok != barycentric || (!ok && !strstr(p->error, missing)))
            fprintf(stderr, "layered draw stop: %s\n", p->error);
        CHECK(ok == barycentric);
        if (!ok)
            CHECK(strstr(p->error, missing));
        for (unsigned y = 0; y < 32; y++) {
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                const uint32_t channels[] = { 96, 159, 128 };
                uint32_t component = channels[(x + 2 * y + z) % 3];
                uint32_t expect = inside && ok ? component * 0x01010101u : 0x55555555u;
                CHECK_EQ(g_mem[(OUTPUT - BASE) / 4 + y * 32 + x], expect);
            }
        }
    }
    fprintf(stderr, "layered snapshot: %s on %s\n",
            barycentric ? "32 slices x 256 exact pixels" : "32 named refusals unchanged", device->name);
    rl_orbis_pm4_free(p);
}
