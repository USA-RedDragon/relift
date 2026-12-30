#include "pixel_discard_lod_spv.inc"

static void discard_lod_pixels(const rl_orbis_graphics *pixel, const rl_orbis_indirect *record,
                               bool scalar_first, bool subtract)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { code = 0x600000, source = code + RL_ORBIS_PAGE, target = source + RL_ORBIS_PAGE };
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(code, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(target, RL_ORBIS_PAGE, rw), 0);
    const uint32_t vs[] = { 0xbf810000u };
    rl_orbis_graphics rows[] = {
        { DiscardLodCode, DiscardLod, sizeof DiscardLodCode, sizeof DiscardLod, 1, 12, 0xc0000, 0x100, 9, 64,
          .requirements = RL_ORBIS_PS_DISCARD_LOD },
        { vs, mip_diagonal_vert, sizeof vs, sizeof mip_diagonal_vert, 3, 1, 0, 0, 0, 32, .source = code + 256 },
    };
    if (pixel) {
        rows[0] = *pixel;
        rows[0].source = code;
    }
    const rl_orbis_program catalog = { .gfx10 = true, .graphics = rows, .graphics_count = 2,
        .indirect = record, .indirect_count = record ? 1 : 0 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_read;
    p->write = rl_orbis_write;
    p->ordered_memory = pixel != NULL;
    CHECK(rl_orbis_write(code, rows[0].code, rows[0].code_bytes));
    CHECK(rl_orbis_write(code + 256, vs, sizeof vs));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ code >> 8, 0, 0xc0000, pixel ? 6u : 24u }, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ (code + 256) >> 8, 0, 0, 2, 0x3f800000 }, 5));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; ++i) {
        rl_orbis_pm4_space space = state[i] >= 0xC000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT;
        CHECK(rl_orbis_pm4_set(p, space, state[i], (uint32_t[]){ 0 }, 1));
    }
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 0x100, 0x100 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA203, (uint32_t[]){ 0x40 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 9 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 1u << 23 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA08F, (uint32_t[]){ 15 }, 1));
    const uint32_t image[] = { source >> 8, (3u << 30) | (56u << 20), 0x8003c003u,
                               0x90010facu, 0, 0x10, 0, 0, 18, 64u << 12, 0x08500000u, 0 };
    const uint32_t table = code + 512;
    if (pixel) {
        CHECK(rl_orbis_write(table, image, sizeof image));
#ifdef RELIFT_LOD_ROOT_FIXTURE
        CHECK(rl_orbis_write(table + 48, (uint32_t[]){ table + 96, 0 }, 8));
        CHECK(rl_orbis_write(table + 64, (uint32_t[]){ table + 104, 0, 8, 0 }, 16));
        CHECK(rl_orbis_write(table + 96, (uint32_t[]){ 0, 4, 0x3f800000u, 0 }, 16));
#endif
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, (uint32_t[]){ table, 0, 0 }, 3));
    } else {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0C, image, 12));
    }
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 23, .bottom = 32 },
        .color[0] = { .image = { target, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    draw.color[0].rgb = (rl_orbis_equation){ VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD };
    draw.color[0].alpha = draw.color[0].rgb;
    const uint32_t sentinel = 0x7e362198u;
    uint32_t pixels[1024], untouched[1024];
    for (unsigned n = 0; n < 1024; n++)
        untouched[n] = sentinel;
    CHECK(rl_orbis_write(target, untouched, sizeof untouched));
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "texture mip level 1 outside readable mapped memory"));
    CHECK(rl_orbis_read(target, pixels, sizeof pixels));
    CHECK(!memcmp(pixels, untouched, sizeof untouched));
    p->error[0] = 0;
    CHECK_EQ(rl_orbis_map_fixed(source, RL_ORBIS_PAGE, rw), 0);
#ifdef RELIFT_LOD_ROOT_FIXTURE
    if (pixel) {
        CHECK(rl_orbis_write(table + 96, (uint32_t[]){ 8 }, 4));
        CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
        CHECK(strstr(p->error, "PS scalar buffer bounds or stride"));
        CHECK(rl_orbis_read(target, pixels, sizeof pixels));
        CHECK(!memcmp(pixels, untouched, sizeof untouched));
        p->error[0] = 0;
        CHECK(rl_orbis_write(table + 96, (uint32_t[]){ 0 }, 4));
    }
#endif
    for (unsigned pass = 0; pass < (pixel ? 3u : 2u); pass++) {
        unsigned max_lod = pass ? 192u : 64u;
        bool bypass = pass == 2;
        if (pixel) {
            CHECK(rl_orbis_write(table + 36, (uint32_t[]){ max_lod << 12 }, 4));
#ifdef RELIFT_LOD_ROOT_FIXTURE
            CHECK(rl_orbis_write(table + 48, (uint32_t[]){ table + (bypass != scalar_first ? 96 : 100) }, 4));
#else
            uint32_t scalar = bypass != scalar_first ? 0x3f800000u : 0;
            CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C0E, &scalar, 1));
#endif
        } else {
            CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C15, (uint32_t[]){ max_lod << 12 }, 1));
        }
        CHECK(rl_orbis_write(target, untouched, sizeof untouched));
        if (!rl_orbis_draw_catalog(&catalog, p, &packet, &draw)) {
            fprintf(stderr, "discard IMAGE_GET_LOD: %s\n", p->error);
            CHECK(false);
        }
        CHECK(rl_orbis_read(target, pixels, sizeof pixels));
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool covered = x >= 17 && x < 23 && y >= 8 && y < 24;
                uint32_t color = bypass ? 0xff000000u : 0xff00ff00u | (max_lod == 64 ? 64u : 191u);
                if (subtract)
                    color = 0xff000000u | (bypass ? 255u : max_lod == 64 ? 191u : 128u);
                CHECK_EQ(pixels[y * 32 + x], covered ? color : sentinel);
            }
    }
    CHECK(rl_orbis_write(target, untouched, sizeof untouched));
    if (pixel) {
        CHECK(rl_orbis_write(table + 40, (uint32_t[]){ 0x04500000u }, 4));
    } else {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C16, (uint32_t[]){ 0x04500000u }, 1));
    }
    CHECK(!rl_orbis_draw_catalog(&catalog, p, &packet, &draw));
    CHECK(strstr(p->error, "IMAGE_GET_LOD requires base-level-zero and linear mip filtering"));
    CHECK(rl_orbis_read(target, pixels, sizeof pixels));
    CHECK(!memcmp(pixels, untouched, sizeof untouched));
    fprintf(stderr, "discard IMAGE_GET_LOD: exact 32x32 RGBA8 raw/clamped LOD, partial quads, and sampler refusal on %s\n", rl_vkdev()->name);
    rl_orbis_pm4_free(p);
    rl_orbis_release(code, 3 * RL_ORBIS_PAGE);
    CHECK(!rl_orbis_mapped(code, 1) && !rl_orbis_mapped(source, 1) && !rl_orbis_mapped(target, 1));
}
TEST(pm4_gfx10_catalog_discard_lod)
{
    discard_lod_pixels(NULL, NULL, false, false);
}

#ifdef RELIFT_UNIFORM_VCC_FIXTURE
TEST(pm4_gfx10_discard_uniform_vcc)
{
#include "pixel_discard_uniform_vcc.inc"
    discard_lod_pixels(graphics, indirect, false, false);
}
TEST(pm4_gfx10_discard_sdwa_vcc)
{
#include "sdwa.inc"
    discard_lod_pixels(graphics, indirect, true, false);
}
#endif

#ifdef RELIFT_LOD_ROOT_FIXTURE
TEST(pm4_gfx10_discard_waited_root)
{
#include "root.inc"
    discard_lod_pixels(graphics, indirect, true, true);
}
#endif

#ifdef RELIFT_LOD_SUB_FIXTURE
TEST(pm4_gfx10_discard_sub_same)
{
#include "same.inc"
    discard_lod_pixels(graphics, indirect, true, true);
}
TEST(pm4_gfx10_discard_sub_other)
{
#include "other.inc"
    discard_lod_pixels(graphics, indirect, true, true);
}
#endif
