#include "pixel_discard_spv.inc"
#include "pixel_discard_load_spv.inc"
#include "pixel_discard_snapshot_spv.inc"
#include "pixel_discard_mrt_spv.inc"
#include "pixel_discard_snapshot_mrt_spv.inc"
#include "pixel_discard_lz_operands_spv.inc"
#include "pixel_discard_compare_spv.inc"

TEST(pm4_gfx10_catalog_discard_compare)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { source = 0x4000, target = 0x8000 };
    const uint32_t vs[] = { 0xbf810000u };
    const rl_orbis_graphics rows[] = {
        { DiscardCompareCode, DiscardCompare, sizeof DiscardCompareCode, sizeof DiscardCompare, 1, 12, 0xc0000, 256, 9, 64,
          .requirements = RL_ORBIS_PS_DISCARD_LOAD, .depth_compare_sample = true },
        { vs, mip_diagonal_vert, sizeof vs, sizeof mip_diagonal_vert, 3, 1, 0, 0, 0, 32, .source = BASE + 256 },
    };
    const rl_orbis_program catalog = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    memcpy(g_mem, DiscardCompareCode, sizeof DiscardCompareCode);
    memcpy(g_mem + 64, vs, sizeof vs);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 24 }, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (BASE + 256) >> 8, 0, 0, 2, 0x3f800000 }, 5));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; ++i) {
        rl_orbis_pm4_space space = state[i] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
        CHECK(rl_orbis_pm4_set(p, space, state[i], (uint32_t[]){ 0 }, 1));
    }
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 256, 256 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x40 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 1u << 23 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA08F, (uint32_t[]){ 15 }, 1));
    const uint32_t image[] = { (BASE + source) >> 8, (3u << 30) | (22u << 20), 0x8003c003u,
                               0x90000804u, 63, 0, 0, 0 };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, image, 8));
    for (unsigned y = 0; y < 16; y++)
        for (unsigned x = 0; x < 16; x++)
            g_mem[source / 4 + y * 64 + x] = y == 4 && x >= 10 ? 0x3f200000u : 0x3ec00000u;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE + target, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    uint32_t compare[] = { 1, 4 };
    for (unsigned i = 0; i < sizeof compare / sizeof *compare; ++i) {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C14, (uint32_t[]){ (1u << 27) | (compare[i] << 12) | 18, 0, 0, 0 }, 4));
        for (unsigned n = 0; n < 1024; n++)
            g_mem[target / 4 + n] = 0xffff0000u;
        if (!rl_orbis_draw_catalog(&catalog, p, &packet, &draw)) {
            fprintf(stderr, "discard IMAGE_SAMPLE_C_LZ compare %u: %s\n", compare[i], p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool covered = x >= 17 && x < 24 && y >= 8 && y < 24;
                bool passes = (x >= 20) == (compare[i] == 1);
                uint32_t color = 0x80000000u | (passes ? 0xffffffu : 0);
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], covered ? color : 0xffff0000u);
            }
    }
    for (unsigned n = 0; n < 1024; n++)
        g_mem[target / 4 + n] = 0xffff0000u;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0D, (uint32_t[]){ (3u << 30) | (56u << 20) }, 1));
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "IMAGE_SAMPLE_C_LZ requires a linear single-level D32 view"));
    for (unsigned n = 0; n < 1024; n++)
        CHECK_EQ(g_mem[target / 4 + n], 0xffff0000u);
    fprintf(stderr, "discard IMAGE_SAMPLE_C_LZ: exact 32x32 RGBA8 pixels, LESS and GREATER, on %s\n", rl_vkdev()->name);
    rl_orbis_pm4_free(p);
}

static void catalog_discard_mrt(bool snapshot)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { color0 = 0x8000, color1 = 0x9000, zbuffer = 0xa000, scalar = 0x3000, pixels = 32 * 32 };
    if (snapshot) {
        CHECK_EQ(rl_orbis_init(NULL), 0);
        CHECK_EQ(rl_orbis_map_fixed(BASE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    }
    const uint32_t vs[] = { 0xbf810000u };
    const rl_orbis_pixel_load load = { .root = 1, .words = 1 };
    rl_orbis_graphics rows[] = {
        { DiscardMrtCode, DiscardMrt, sizeof DiscardMrtCode, sizeof DiscardMrt, 1, 1, 0xc0000, 0, 0x14, 64,
          .requirements = RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_MRT, .shader_mask = 0x1f },
        { vs, mip_diagonal_vert, sizeof vs, sizeof mip_diagonal_vert, 3, 1, 0, 0, 0, 32, .source = BASE + 256 },
    };
    const rl_orbis_program catalog = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    if (snapshot) {
        rows[0] = (rl_orbis_graphics){ DiscardSnapshotMrtCode, DiscardSnapshotMrt,
            sizeof DiscardSnapshotMrtCode, sizeof DiscardSnapshotMrt, 1, 2, 0xc0000, 0, 0x14, 64,
            .requirements = rows[0].requirements | RL_ORBIS_PS_DX10_CLAMP, .shader_mask = 0x1f,
            .pixel_loads = &load, .pixel_load_count = 1, .dx10_clamp_key = 1 };
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, (uint32_t[]){ BASE + scalar, 0 }, 2));
        p->ordered_memory = true;
    }
    memcpy(g_mem, rows[0].code, rows[0].code_bytes);
    memcpy(g_mem + 64, vs, sizeof vs);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 2u * rows[0].user_sgprs }, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (BASE + 256) >> 8, 0, 0, 2, 0x3f800000 }, 5));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B3, 0xA1B4, 0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; i++) {
        rl_orbis_pm4_space space = state[i] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
        CHECK(rl_orbis_pm4_set(p, space, state[i], (uint32_t[]){ 0 }, 1));
    }
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA200, (uint32_t[]){ 6 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x40 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 0x14 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 1u << 23 }, 1));
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color = {
            { .image = { BASE + color0, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 },
            { .image = { BASE + color1, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_R32F, .write_mask = 1 },
        },
        .depth = { .test = true, .write = true, .zrange_precision = true, .compare = VK_COMPARE_OP_LESS,
                   .image = { BASE + zbuffer, 32, 32, 128, 4, 0, 0, 32 } },
    };
    const uint32_t offsets[] = { color0 / 4, color1 / 4, zbuffer / 4 };
    const uint32_t before[] = { 0x8f5a31b9, 0x3f600000, 0x3f400000 };
    const uint32_t after[] = { 0xff4080ff, 0x3e800000, 0x3f000000 };
    for (unsigned run = 0; run < 4; run++) {
        if (snapshot)
            g_mem[scalar / 4] = run ? 0x3f800000 : 0;
        else
            CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, (uint32_t[]){ run ? 0x3f800000 : 0 }, 1));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA08F, (uint32_t[]){ run == 2 ? 0xff : 0x1f }, 1));
        if (run == 3)
            draw.color[1].format = RL_ORBIS_RGBA8;
        for (unsigned i = 0; i < 3; i++)
            for (unsigned n = 0; n < pixels; n++)
                g_mem[offsets[i] + n] = before[i];
        bool ok = rl_orbis_draw_catalog(&catalog, p, &packet, &draw);
        if (run < 2 && !ok)
            fprintf(stderr, "discard MRT run %u: %s\n", run, p->error);
        CHECK_EQ(ok, run < 2);
        if (run == 2)
            CHECK(strstr(p->error, "CB_SHADER_MASK"));
        if (run == 3)
            CHECK(strstr(p->error, "MRT export incompatible with CB_COLOR1_INFO"));
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                const bool keep = run == 1 && x >= 8 && x < 24 && y >= 8 && y < 24;
                for (unsigned i = 0; i < 3; i++)
                    CHECK_EQ(g_mem[offsets[i] + y * 32 + x], keep ? after[i] : before[i]);
            }
        p->error[0] = '\0';
    }
    if (snapshot) {
        rows[0].ps_input_addr = 0xf02;
        rows[0].requirements = RL_ORBIS_PS_POSITION_DISCARD_MRT;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 0xf02, 0xf02 }, 2));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA200, (uint32_t[]){ 0 }, 1));
        rl_orbis_graphics_pair pair;
        CHECK(!rl_orbis_graphics_select_draw(&catalog, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x1050 }, 1));
        CHECK(!rl_orbis_graphics_select_draw(&catalog, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA200, (uint32_t[]){ 6 }, 1));
        const char *err = rl_orbis_graphics_select_draw(&catalog, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(err && strstr(err, "DB_DEPTH_CONTROL"));
        for (unsigned bit = 1; bit <= 8; bit <<= 1) {
            CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA200, &bit, 1));
            err = rl_orbis_graphics_select_draw(&catalog, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            CHECK(err && strstr(err, "DB_DEPTH_CONTROL"));
        }
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA200, (uint32_t[]){ 0 }, 1));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x10 }, 1));
        err = rl_orbis_graphics_select_draw(&catalog, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(err && strstr(err, "DB_SHADER_CONTROL"));
    }
    fprintf(stderr, "discard MRT%s: exact 32x32 RGBA8, R32F and depth pixels on %s\n",
            snapshot ? " (v7 snapshot)" : "", rl_vkdev()->name);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_catalog_discard_mrt)
{
    catalog_discard_mrt(false);
}

TEST(pm4_gfx10_catalog_discard_snapshot_mrt)
{
    catalog_discard_mrt(true);
}

static unsigned snapshot_limit;

static void RLVK_CALL snapshot_properties(VkPhysicalDevice device, VkPhysicalDeviceProperties *properties)
{
    const rlvk_dev *v = rl_vkdev();
    PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    get(device, properties);
    VkPhysicalDeviceLimits *l = &properties->limits;
    switch (snapshot_limit) {
    case 0: l->maxPerStageDescriptorSamplers = 11; break;
    case 1: l->maxPerStageDescriptorSampledImages = 11; break;
    case 2: l->maxDescriptorSetSamplers = 11; break;
    case 3: l->maxDescriptorSetSampledImages = 11; break;
    case 4: l->maxPerStageResources = 15; break;
    case 5: l->maxStorageBufferRange = 146 * 4 - 1; break;
    case 6: l->maxDescriptorSetStorageBuffers = 4; break;
    case 7: l->maxPerStageDescriptorStorageBuffers = 2; break;
    }
}

static void *RLVK_CALL snapshot_proc(rlvk_handle instance, const char *name)
{
    if (!strcmp(name, "vkGetPhysicalDeviceProperties"))
        return (void *)(uintptr_t)snapshot_properties;
    return rl_vkdev()->gipa(instance, name);
}

TEST(pm4_gfx10_snapshot_device_limits)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rlvk_dev small = *rl_vkdev();
    small.gipa = snapshot_proc;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    uint32_t abi[2][36] = { { 0 } }, shadow[146] = { 0 };
    rl_orbis_texture textures[12] = { 0 };
    rl_orbis_draw_programs programs = { mip_diagonal_vert, DiscardSnapshot, sizeof mip_diagonal_vert, sizeof DiscardSnapshot,
        &small, .abi = abi, .texture = textures, .texture_count = 12, .texture_version = 8,
        .fragment_shadow = shadow, .shadow_words = 146 };
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE + 0x8000, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    const char *stops[] = { "maxPerStageDescriptorSamplers", "maxPerStageDescriptorSampledImages",
                            "maxDescriptorSetSamplers", "maxDescriptorSetSampledImages",
                            "maxPerStageResources", "maxStorageBufferRange", "maxDescriptorSetStorageBuffers",
                            "maxPerStageDescriptorStorageBuffers" };
    for (unsigned i = 0; i < 1024; ++i)
        g_mem[0x8000 / 4 + i] = 0xfeedcafe;
    for (snapshot_limit = 0; snapshot_limit < sizeof stops / sizeof *stops; ++snapshot_limit) {
        p->error[0] = 0;
        CHECK(!rl_orbis_draw_execute(&programs, p, &packet, &draw));
        CHECK(strstr(p->error, stops[snapshot_limit]));
    }
    for (unsigned i = 0; i < 1024; ++i)
        CHECK_EQ(g_mem[0x8000 / 4 + i], 0xfeedcafeu);
    rl_orbis_pm4_free(p);
}

static unsigned discard_snapshot_reads[2];

static bool discard_snapshot_read(uint64_t addr, void *dst, size_t bytes)
{
    if (addr == BASE + 0x3000 && bytes == 32)
        discard_snapshot_reads[0]++;
    if (addr == BASE + 0x3020 && bytes == 8)
        discard_snapshot_reads[1]++;
    return read_mem(addr, dst, bytes);
}

static void catalog_discard_load(bool snapshot, const rl_orbis_graphics *extended, const rl_orbis_indirect *record)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { descriptor = 0x3000, source = 0x4000, target = 0x8000 };
    if (snapshot) {
        CHECK_EQ(rl_orbis_init(NULL), 0);
        CHECK_EQ(rl_orbis_map_fixed(BASE, 3 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    }
    const uint32_t vs[] = { 0xbf810000u };
    const rl_orbis_pixel_load loads[] = { { .root = 1, .words = 8 }, { .root = 1, .words = 2, .byte_offset = 32 } };
    const rl_orbis_indirect indirect = { .row = 0, .version = 7, .load_count = 1,
        .samples = { { .image_sgpr = 0, .dimension = 1, .inline_sampler = { UINT32_MAX } } } };
    rl_orbis_graphics rows[] = {
        { DiscardLoadCode, DiscardLoad, sizeof DiscardLoadCode, sizeof DiscardLoad, 1, 10, 0xc0000, 0, 9, 64,
          .requirements = RL_ORBIS_PS_DISCARD_LOAD },
        { vs, mip_diagonal_vert, sizeof vs, sizeof mip_diagonal_vert, 3, 1, 0, 0, 0, 32, .source = BASE + 512 },
    };
    if (snapshot)
        rows[0] = (rl_orbis_graphics){ DiscardSnapshotCode, DiscardSnapshot, sizeof DiscardSnapshotCode, sizeof DiscardSnapshot,
            1, 2, 0xc0000, 0, 9, 64, .requirements = RL_ORBIS_PS_DISCARD_LOAD | RL_ORBIS_PS_INLINE_SAMPLER |
                RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_DX10_CLAMP, .dx10_clamp_key = 1, .pixel_loads = loads, .pixel_load_count = 2 };
    if (extended) {
        CHECK(extended->code_bytes <= 512);
        rows[0] = *extended;
    }
    const rl_orbis_program catalog = { .gfx10 = true, .graphics = rows, .graphics_count = 2,
        .indirect = extended ? record : snapshot ? &indirect : NULL, .indirect_count = snapshot };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = snapshot ? discard_snapshot_read : read_mem;
    p->write = rectangle_write;
    p->ordered_memory = snapshot;
    memcpy(g_mem, rows[0].code, rows[0].code_bytes);
    memcpy(g_mem + 128, vs, sizeof vs);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 2u * rows[0].user_sgprs }, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (BASE + 512) >> 8, 0, 0, 2, 0x3f800000 }, 5));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B3, 0xA1B4, 0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; ++i) {
        rl_orbis_pm4_space space = state[i] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
        CHECK(rl_orbis_pm4_set(p, space, state[i], (uint32_t[]){ 0 }, 1));
    }
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x40 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 1u << 23 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA08F, (uint32_t[]){ 15 }, 1));
    const uint32_t image[] = { (BASE + source) >> 8, (3u << 30) | (56u << 20), 0x8003c003u,
                               0x90000facu, 63, 0, 0, 0 };
    if (snapshot) {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, (uint32_t[]){ BASE + descriptor, 0 }, 2));
        memcpy(g_mem + descriptor / 4, image, sizeof image);
        if (extended) {
            memcpy(g_mem + descriptor / 4 + 16, image, sizeof image);
            g_mem[descriptor / 4 + 16] = (BASE + 0x6000) >> 8;
            for (unsigned i = 0; i < 1024; ++i)
                g_mem[0x6000 / 4 + i] = 0xfeedcafe;
        }
    } else {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, image, 8));
    }
    for (unsigned i = 0; i < 1024; i++)
        g_mem[source / 4 + i] = 0x815aaaa5u;
    g_mem[source / 4 + 64] = 0xc07f4000u;
    g_mem[source / 4 + 68] = 0x103355aau;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE + target, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    const struct { uint32_t x, live, color; } cases[] = {
        { 0, 0x3f800000, 0xc07f7f00u },
        { 4, 0x3f800000, 0x103333aau },
        { 16, 0x3f800000, 0 },
        { UINT32_MAX, 0x3f800000, 0 },
        { 0, 0, 0xffff0000u },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        if (snapshot) {
            discard_snapshot_reads[0] = discard_snapshot_reads[1] = 0;
            g_mem[descriptor / 4 + 8] = cases[i].x;
            g_mem[descriptor / 4 + 9] = cases[i].live;
        } else {
            CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C14, (uint32_t[]){ cases[i].x, cases[i].live }, 2));
        }
        for (unsigned n = 0; n < 1024; n++)
            g_mem[target / 4 + n] = 0xffff0000u;
        if (!rl_orbis_draw_catalog(&catalog, p, &packet, &draw)) {
            fprintf(stderr, "discard IMAGE_LOAD (%s) case %u: %s\n", extended ? "v8" : snapshot ? "v7" : "inline", i, p->error);
            CHECK(false);
        }
        if (snapshot) {
            CHECK_EQ(discard_snapshot_reads[0], 1u);
            CHECK_EQ(discard_snapshot_reads[1], 1u);
        }
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool covered = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], covered ? cases[i].color : 0xffff0000u);
            }
    }
    if (snapshot) {
        g_mem[descriptor / 4 + 3] ^= 1;
    } else {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0F, (uint32_t[]){ image[3] | (1u << 16) }, 1));
    }
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "IMAGE_LOAD requires identity single-level RGBA8"));
    CHECK_EQ(g_mem[target / 4 + 16 * 32 + 16], 0xffff0000u);
    if (snapshot) {
        p->error[0] = 0;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, (uint32_t[]){ BASE + target, 0 }, 2));
        CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
        CHECK(strstr(p->error, "PS scalar values overlaps color"));
        for (unsigned i = 0; i < 1024; i++)
            CHECK_EQ(g_mem[target / 4 + i], 0xffff0000u);
    }
    fprintf(stderr, "discard IMAGE_LOAD (%s): exact 32x32 RGBA8 pixels in five cases on %s\n",
            extended ? "v8" : snapshot ? "v7" : "inline", rl_vkdev()->name);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_catalog_discard_load)
{
    catalog_discard_load(false, NULL, NULL);
}

TEST(pm4_gfx10_catalog_discard_snapshot)
{
    catalog_discard_load(true, NULL, NULL);
}

#ifdef RELIFT_DISCARD_EXTENDED_FIXTURE
#include "pixel_discard_extended.inc"
TEST(pm4_gfx10_catalog_discard_extended)
{
    catalog_discard_load(true, extended_graphics, extended_indirect);
}
#endif

#include "pixel_discard_guarded_spv.inc"
#include "pixel_discard_nested_spv.inc"

static unsigned discard_guard_reads[2], discard_guard_writes;

static bool discard_guard_read(uint64_t addr, void *dst, size_t bytes)
{
    if (bytes == 4 && addr >= BASE + 3 * RL_ORBIS_PAGE && addr < BASE + 5 * RL_ORBIS_PAGE)
        discard_guard_reads[(addr & 4) != 0]++;
    return read_mem(addr, dst, bytes);
}

static bool discard_guard_write(uint64_t addr, const void *src, size_t bytes)
{
    discard_guard_writes++;
    return rectangle_write(addr, src, bytes);
}

static void catalog_discard_guarded(unsigned first, unsigned count, bool nested, bool survivors)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(BASE, 4 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t vs[] = { 0xbf810000u };
    rl_orbis_pixel_load loads[] = {
        { .root = 1, .words = 1, .guard = 3, .value = 1, .equal = 1 },
        { .root = 1, .words = 1, .byte_offset = 4, .guard = 3, .value = 1, .equal = 1 },
    };
    if (nested) {
        loads[1].inner_guard = 33;
    } else if (survivors) {
        loads[0].guard = 0;
    }
    rl_orbis_graphics rows[] = {
        { DiscardGuardedCode, DiscardGuarded, sizeof DiscardGuardedCode, sizeof DiscardGuarded, 1, 3, 0xc0000, 0, 9, 64,
          .requirements = RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_DX10_CLAMP,
          .pixel_loads = loads, .pixel_load_count = 2, .dx10_clamp_key = 1 },
        { vs, mip_diagonal_vert, sizeof vs, sizeof mip_diagonal_vert, 3, 1, 0, 0, 0, 32, .source = BASE + 256 },
    };
    if (nested) {
        rows[0].code = DiscardNestedCode;
        rows[0].spv = DiscardNested;
        rows[0].code_bytes = sizeof DiscardNestedCode;
        rows[0].spv_bytes = sizeof DiscardNested;
    } else if (survivors) {
        rows[0].code = DiscardSurvivorsCode;
        rows[0].spv = DiscardSurvivors;
        rows[0].code_bytes = sizeof DiscardSurvivorsCode;
        rows[0].spv_bytes = sizeof DiscardSurvivors;
        rows[0].pixel_load_count = 1;
    }
    const rl_orbis_program catalog = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = discard_guard_read;
    p->write = discard_guard_write;
    p->ordered_memory = true;
    memcpy(g_mem, rows[0].code, rows[0].code_bytes);
    memcpy(g_mem + 64, vs, sizeof vs);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, 0xc0000, 6 }, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (BASE + 256) >> 8, 0, 0, 2, 0x3f800000 }, 5));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B3, 0xA1B4, 0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; ++i) {
        rl_orbis_pm4_space space = state[i] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
        CHECK(rl_orbis_pm4_set(p, space, state[i], (uint32_t[]){ 0 }, 1));
    }
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x40 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 1u << 23 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA08F, (uint32_t[]){ 15 }, 1));
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    enum { target = 0x8000, source = 3 * RL_ORBIS_PAGE, unmapped = 4 * RL_ORBIS_PAGE };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE + target, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    const uint32_t sentinel = 0xffff0000u;
    const struct { uint32_t root, guard, a, b; bool keep; } cases[] = {
        { source, 0, 0, 0, true },
        { source, 1, 0x3f800000, 0x3f800000, true },
        { source, 1, 0, 0x3f800000, false },
        { source, 1, 0x3f800000, 0, false },
        { unmapped, 0, 0, 0, true },
        { unmapped, 1, 0, 0, false },
        { source, 0xbf800000, 0x3f800000, 0, false },
        { source, 0x3f800000, 0x3f800000, 0, true },
        { source, 0x3f000000, 0x3f800000, 0, true },
        { unmapped, 0x3f800000, 0, 0, false },
    };
    CHECK(first + count <= sizeof cases / sizeof *cases);
    for (unsigned i = first; i < first + count; ++i) {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, (uint32_t[]){ BASE + cases[i].root, 0, cases[i].guard }, 3));
        discard_guard_reads[0] = discard_guard_reads[1] = discard_guard_writes = 0;
        g_mem[source / 4] = cases[i].a;
        g_mem[source / 4 + 1] = cases[i].b;
        for (unsigned n = 0; n < 1024; n++)
            g_mem[target / 4 + n] = sentinel;
        bool refused = cases[i].root == unmapped && cases[i].guard;
        bool submitted = rl_orbis_draw_catalog(&catalog, p, &packet, &draw);
        if (refused) {
            CHECK(!submitted);
            CHECK(strstr(p->error, "PS scalar values requires one readable block"));
            CHECK_EQ(discard_guard_writes, 0);
        } else if (!submitted) {
            fprintf(stderr, "guarded discard case %u: %s\n", i, p->error);
            CHECK(false);
        }
        unsigned reads = (survivors || cases[i].guard) && !refused;
        CHECK_EQ(discard_guard_reads[0], reads);
        CHECK_EQ(discard_guard_reads[1], reads && !survivors && (!nested || cases[i].a));
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool white = cases[i].keep && x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], white ? UINT32_MAX : sentinel);
            }
    }
    fprintf(stderr, "guarded discard cases %u..%u passed on %s\n", first, first + count - 1, rl_vkdev()->name);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_discard_guarded_bypass_pixels)
{
    catalog_discard_guarded(0, 1, false, false);
}

TEST(pm4_gfx10_discard_guarded_taken_pixels)
{
    catalog_discard_guarded(1, 3, false, false);
}

TEST(pm4_gfx10_discard_guarded_bypass_unmapped)
{
    catalog_discard_guarded(4, 1, false, false);
}

TEST(pm4_gfx10_discard_guarded_taken_unmapped)
{
    catalog_discard_guarded(5, 1, false, false);
}

TEST(pm4_gfx10_discard_guarded_nested)
{
    catalog_discard_guarded(0, 6, true, false);
}

TEST(pm4_gfx10_discard_guarded_survivors)
{
    catalog_discard_guarded(7, 2, false, true);
}

TEST(pm4_gfx10_discard_guarded_empty_wave)
{
    catalog_discard_guarded(6, 1, false, true);
}

TEST(pm4_gfx10_discard_guarded_survivors_unmapped)
{
    catalog_discard_guarded(9, 1, false, true);
}

TEST(pm4_gfx10_exact_discard)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *device = rl_vkdev();
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    uint32_t abi[2][36] = {{ 0x3f800000 }};
    rl_orbis_texture texture = {
        .image = { BASE + 0x4000, 16, 16, 256, 4, 0, 0, 16 },
        .extra_mips = { { BASE + 0x5000, 8, 8, 256, 4, 0, 0, 8 } },
        .mip_levels = 1, .combined = true, .clamp_x = 2, .clamp_y = 2, .depth = 1,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM,
    };
    rl_orbis_draw_programs programs = { mip_diagonal_vert, NULL, sizeof mip_diagonal_vert, 0, device, .abi = abi };
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
    };
    enum { target = 0x8000, zbuffer = 0x9000 };
    draw.color[0].image = (rl_orbis_attachment){ BASE + target, 32, 32, 32 * 4, 4, 0, 0, 32 };
    draw.color[0].format = RL_ORBIS_RGBA8;
    draw.color[0].write_mask = 15;
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x)
            g_mem[0x4000 / 4 + 64 * y + x] = x < 8 ? 0x000000ff : 0xff0000ff;
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x)
            g_mem[0x5000 / 4 + 64 * y + x] = 0xff00ff00;
    const struct { const uint32_t *spv; size_t bytes; bool texture, depth, blending, none; } cases[] = {
        { DiscardBefore, sizeof DiscardBefore, true, false, false, false },
        { DiscardAfter, sizeof DiscardAfter, true, false, false, false },
        { DiscardBranch, sizeof DiscardBranch, false, false, false, false },
        { DiscardAll, sizeof DiscardAll, false, false, false, true },
        { DiscardDepth, sizeof DiscardDepth, false, true, false, false },
        { DiscardBranch, sizeof DiscardBranch, false, false, true, false },
        { DiscardLevelZero, sizeof DiscardLevelZero, true, false, false, false },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        programs.pixel = cases[i].spv;
        programs.pixel_bytes = cases[i].bytes;
        const bool explicit_lod = cases[i].spv == DiscardLevelZero;
        texture.mip_levels = explicit_lod ? 2 : 1;
        texture.max_lod = explicit_lod ? 1 : 0;
        programs.texture = cases[i].texture ? &texture : NULL;
        draw.color[0].blend = cases[i].blending;
        draw.depth = (rl_orbis_depth){0};
        if (cases[i].depth)
            draw.depth = (rl_orbis_depth){ .test = true, .write = true, .zrange_precision = true,
                .compare = VK_COMPARE_OP_LESS, .image = { BASE + zbuffer, 32, 32, 32 * 4, 4, 0, 0, 32 },
            };
        for (unsigned n = 0; n < 32 * 32; ++n) {
            g_mem[target / 4 + n] = 0xffff0000;
            g_mem[zbuffer / 4 + n] = 0x3f400000;
        }
        if (!rl_orbis_draw_execute(&programs, p, &k, &draw)) {
            fprintf(stderr, "discard case %u: %s\n", i, p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 32; ++y)
            for (unsigned x = 0; x < 32; ++x) {
                const bool keep = !cases[i].none && x >= 16 && x < 24 && y >= 8 && y < 24;
                const uint32_t color = keep ? (cases[i].blending ? 0xffff00ff : 0xff0000ff) : 0xffff0000;
                const uint32_t z = keep && cases[i].depth ? 0x3e800000 : 0x3f400000;
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], color);
                CHECK_EQ(g_mem[zbuffer / 4 + y * 32 + x], z);
            }
    }
    fprintf(stderr, "pixel discard: exact 32x32 color/depth pixels, including explicit LOD0, on %s\n", device->name);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_discard_lz_operands)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *device = rl_vkdev();
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    enum { source = 0x4000, target = 0x8000 };
    uint32_t abi[2][36] = {{ 0x3f800000 }};
    rl_orbis_texture texture = {
        .image = { BASE + source, 4, 4, 16, 4, 0, 0, 8 },
        .mip_levels = 1, .combined = true, .clamp_x = 2, .clamp_y = 2, .depth = 2, .array = true,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM,
    };
    rl_orbis_draw_programs programs = {
        mip_diagonal_vert, DiscardLzOperands, sizeof mip_diagonal_vert, sizeof DiscardLzOperands,
        device, .abi = abi, .texture = &texture,
    };
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32,
                    .height = -32, .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE + target, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    const uint32_t untouched = 0x91821324u;
    for (unsigned pass = 0; pass < 2; ++pass) {
        const uint32_t texel = pass == 0 ? 0xffd6194bu : 0xff21e8b4u;
        for (unsigned j = 0; j < 32; ++j)
            g_mem[source / 4 + j] = 0xffa0b0c0u;
        g_mem[source / 4 + 16 + 8] = texel;
        for (unsigned j = 0; j < 32 * 32; ++j)
            g_mem[target / 4 + j] = untouched;
        if (!rl_orbis_draw_execute(&programs, p, &packet, &draw)) {
            fprintf(stderr, "discard IMAGE_SAMPLE_LZ operands: %s\n", p->error);
            CHECK(false);
        }
        const uint32_t expected = 0xff000000u | (texel & 255u);
        for (unsigned y = 0; y < 32; ++y)
            for (unsigned x = 0; x < 32; ++x)
                CHECK_EQ(g_mem[target / 4 + y * 32 + x], x >= 16 && x < 24 && y >= 8 && y < 24 ? expected : untouched);
    }
    fprintf(stderr, "discard IMAGE_SAMPLE_LZ operands: exact 32x32 RGBA8 pixels on %s\n", device->name);
    rl_orbis_pm4_free(p);
}
