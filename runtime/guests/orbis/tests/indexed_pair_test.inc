TEST(pm4_gfx10_indexed_pair_pixels)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    enum { PS = BASE, VS = BASE + 0x1000, DESC = BASE + 0x4000, META = BASE + 0x8000,
           OUTPUT = BASE + 0xC000, LOW = BASE + 0x10000, HIGH = BASE + 0x20000 };
    const uint32_t ro = RL_ORBIS_PROT_READ;
    CHECK_EQ(rl_orbis_map_fixed(DESC, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(META, RL_ORBIS_PAGE, ro), 0);
    CHECK_EQ(rl_orbis_map_fixed(LOW, 2 * 65536, ro), 0);
#include "indexed_pair_spv.inc"
#include "indexed_pair_vert.inc"
    static const uint32_t vs_key[] = { 0xbf800000, 0xbf810000 };
    CHECK_EQ(sizeof graphics / sizeof *graphics, 2u);
    CHECK_EQ(sizeof indirect / sizeof *indirect, 2u);
    memcpy(g_mem + (VS - BASE) / 4, vs_key, sizeof vs_key);
    rl_orbis_graphics rows[] = { graphics[0],
        { .code = vs_key, .code_bytes = sizeof vs_key, .spv = indexed_pair_vert, .spv_bytes = sizeof indexed_pair_vert,
          .stage = 2, .user_sgprs = 1, .wave_size = 32, .param_channels = { 0xFF },
          .param_spv = indexed_pair_vert, .param_spv_bytes = sizeof indexed_pair_vert,
          .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | (1u << 8) },
    };
    rl_orbis_indirect recipe = indirect[0];
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2, .indirect = &recipe, .indirect_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = read_mem;
    p->write = rectangle_write;
    static const struct { unsigned reg, value; } registers[] = {
        { 0x2C08, PS >> 8 }, { 0x2C0A, 0x22C0101 }, { 0x2C0B, 10 }, { 0x2C0C, DESC + 0x100 }, { 0x2C0D, 0 },
        { 0x2C0E, DESC }, { 0x2C0F, 0 }, { 0x2C10, 1 },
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
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 4, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLE_STRIP,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { OUTPUT, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    const uint32_t buffer[] = { META, 1u << 16, 32, 0x31014FACu };
    const uint32_t sampler[] = { 1u << 27, 0, 0, 0 };
    uint32_t descriptors[] = {
        LOW >> 8, (3u << 30) | (56u << 20), (15u << 14) | 3u, 0x91B00FAC, 0, 0x700000, 0, 0,
        HIGH >> 8, (3u << 30) | (56u << 20), (15u << 14) | 3u, 0x91B00FAC, 0, 0x700000, 0, 0,
    };
    CHECK(rectangle_write(DESC + 0x100, buffer, sizeof buffer));
    CHECK(rectangle_write(META + 16, sampler, sizeof sampler));
    for (unsigned i = 0; i < 65536 / 4; i++) {
        g_mem[(LOW - BASE) / 4 + i] = 0xFFFFFFFFu;
        g_mem[(HIGH - BASE) / 4 + i] = 0x0000FF00u;
    }
    uint32_t *pixels = g_mem + (OUTPUT - BASE) / 4;
    const rlvk_dev *device = rl_vkdev();
    bool barycentric = false;
    for (uint32_t i = 0; i < device->ndevice_exts; i++)
        barycentric |= !strcmp(device->device_exts[i], "VK_KHR_fragment_shader_barycentric");
    unsigned orders = 0;
    for (unsigned variant = 0; variant < 2; variant++) {
        rows[0] = graphics[variant];
        recipe = indirect[variant];
        CHECK_EQ(recipe.row, variant);
        recipe.row = 0;
        CHECK(rows[0].code_bytes <= VS - PS);
        memcpy(g_mem + (PS - BASE) / 4, rows[0].code, rows[0].code_bytes);
        const unsigned first = recipe.sampler_vsharp.image_halves[0];
        const unsigned second = recipe.sampler_vsharp.image_halves[1];
        CHECK(first < 2 && second == 1 - first);
        orders |= 1u << first;
        const struct { bool same; int bad_half; bool unmapped; const char *stop; } cases[] = {
            { false, -1, false, NULL },
            { true,  -1, false, NULL },
            { false, (int)first, false, "unsupported indexed sampler metadata" },
            { false, 2, false, "unsupported indexed sampler metadata" },
            { false, -1, true, NULL },
        };
        for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
            descriptors[0] = LOW >> 8;
            descriptors[8] = (cases[i].same ? LOW : HIGH) >> 8;
            if (cases[i].unmapped)
                descriptors[8 * second] = (BASE + 0x80000) >> 8;
            CHECK(rectangle_write(DESC + 8, descriptors, sizeof descriptors));
            recipe.sampler_vsharp.image_halves[1] = cases[i].bad_half < 0 ? second : (unsigned)cases[i].bad_half;
            const char *stop = cases[i].stop;
            if (!stop && !barycentric)
                stop = "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric";
            if (!stop && cases[i].unmapped)
                stop = "guest texture read failed";
            memset(pixels, 0x55, 4096);
            p->error[0] = p->detail[0] = 0;
            bool ok = rl_orbis_draw_catalog(&program, p, &packet, &draw);
            if (ok != !stop || (stop && !strstr(p->error, stop)))
                fprintf(stderr, "indexed pair case %u/%u: expected %s, got %s\n", variant, i, stop ? stop : "draw", p->error);
            CHECK(ok == !stop);
            if (stop)
                CHECK(strstr(p->error, stop));
            for (unsigned y = 0; y < 32; y++) {
                for (unsigned x = 0; x < 32; x++) {
                    bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                    uint32_t expect = cases[i].same ? 0xFFFFFFFFu : 0x00FFFFFFu;
                    CHECK_EQ(pixels[y * 32 + x], inside && ok ? expect : 0x55555555u);
                }
            }
        }
    }
    CHECK_EQ(orders, 3u);
    fprintf(stderr, "indexed pair: %s on %s\n", barycentric ? "4 draws x 256 exact pixels" : "named refusals unchanged", device->name);
    rl_orbis_pm4_free(p);
}
