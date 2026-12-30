/** @file sample_kept_test.inc
 * @brief Compare a single PM4 stream against two separate walks over the same draws.
 */
enum { KEPT_INPUT = 0x1000000, KEPT_OUTPUT = 0x4000000, KEPT_KEYS = 0x8000000 };
enum kept_case { KEPT_PLAIN, KEPT_SRGB, KEPT_CPU, KEPT_COMPUTE, KEPT_SWAP, KEPT_CLEAR, KEPT_REMAP };

typedef struct kept_pair {
    enum kept_case mode;
    unsigned draws;
    uint32_t width, height, output_width, output_height;
} kept_pair;

static const uint32_t kept_code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };

static bool kept_dispatch(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_dispatch *d)
{
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    rl_orbis_compute kernel = {
        .code = kept_code, .code_bytes = sizeof kept_code, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = KEPT_INPUT, .bytes = 16,
    };
    kept_pair *pair = user;
    return pair->mode == KEPT_COMPUTE && pair->draws == 1 && rl_orbis_compute_dispatch(&kernel, p, k, d);
}

static bool kept_draw(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *decoded)
{
    kept_pair *pair = user;
    uint32_t w = pair->width, h = pair->height, ow = pair->output_width, oh = pair->output_height;
    rl_orbis_attachment input = { KEPT_INPUT, w, h, w * 4, 4, RL_ORBIS_64KB_R_X, 0, (h + 127) & ~127u };
    uint32_t abi[2][36] = { { 0x3f800000 } };
    if (!rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1))
        return false;
    if (!pair->draws++) {
        const float corners[][8] = {
            { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
        };
        memcpy(abi[0], corners, sizeof corners);
        rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, &submit_device, .abi = abi };
        rl_orbis_pm4_draw d = { .opcode = decoded->opcode, .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_RECTANGLES,
            .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = w, .height = h,
                        .max_depth = 1, .right = w, .bottom = 1 },
            .color[0] = { .image = input, .format = RL_ORBIS_RGBA8, .write_mask = 8, .swap_rb = pair->mode == KEPT_SWAP,
                          .dcc_base = KEPT_KEYS, .dcc_bytes = rl_orbis_gfx10_dcc_bytes(w, h) } };
        return rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1) &&
               rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2) &&
               rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1) &&
               rl_orbis_draw_execute(&programs, p, k, &d) &&
               rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0 }, 1) &&
               rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 0 }, 1) &&
               rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 0 }, 1);
    }
    if (pair->mode == KEPT_CPU && !rl_orbis_write(KEPT_INPUT, (uint32_t[]){ 0x12345678 }, 4))
        return false;
    if (pair->mode == KEPT_CLEAR && !rl_orbis_write(KEPT_KEYS, (uint8_t[]){ 0x80 }, 1))
        return false;
    rl_orbis_texture texture = { .image = input, .combined = true, .depth = 1, .mip_levels = 1, .clamp_x = 2, .clamp_y = 2,
        .dcc_base = KEPT_KEYS, .remap = pair->mode == KEPT_REMAP, .selectors = 0xfac ^ 0x82,
        .sampled_format = pair->mode == KEPT_SRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM };
    rl_orbis_draw_programs programs = { mip_diagonal_vert, mip_smooth_frag, sizeof mip_diagonal_vert, sizeof mip_smooth_frag,
                                        &submit_device, .abi = abi, .texture = &texture };
    rl_orbis_pm4_draw d = { .opcode = decoded->opcode, .count = 6, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = oh, .width = ow, .height = -(float)oh,
                    .max_depth = 1, .right = ow, .bottom = oh },
        .color[0] = { .image = { KEPT_OUTPUT, ow, oh, ow * 4, 4, RL_ORBIS_64KB_R_X, 0, (oh + 127) & ~127u },
                      .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    return rl_orbis_draw_execute(&programs, p, k, &d);
}

static bool kept_run(kept_pair *pair, bool split)
{
    uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x81, 0x80000000, 0x40004000,
        hdr(0x2F, 1), 1, hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        hdr(RL_PM4_SET_SH_REG, 4) | 2, 0x207, 1, 1, 1,
        hdr(RL_PM4_SET_SH_REG, 3) | 2, 0x20c, (BASE + 2048) >> 8, 0,
        hdr(RL_PM4_SET_SH_REG, 3) | 2, 0x212, 0x8f0000, 6,
        hdr(RL_PM4_SET_SH_REG, 4) | 2, 0x240, KEPT_INPUT, 0, 0xfedcba98,
        0xc0031502, 1, 1, 1, 0x8001,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 6, 2,
    };
    if (pair->mode != KEPT_COMPUTE)
        words[9] = hdr(RL_PM4_NOP, 22);
    memcpy(g_mem + 512, kept_code, sizeof kept_code);
    memcpy(g_mem, words, sizeof words);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){
        .user = pair, .draw = kept_draw, .dispatch = kept_dispatch });
    if (!p)
        return false;
    p->read = mapped_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    pair->draws = target_uploads = 0;
    bool ok = split ? rl_orbis_pm4_run(p, BASE, 9) && rl_orbis_pm4_run(p, BASE + 36, sizeof words / 4 - 9) : rl_orbis_pm4_run(p, BASE, sizeof words / 4);
    if (!ok)
        fprintf(stderr, "kept case %u draws %u: %s\n", pair->mode, pair->draws, p->error);
    rl_orbis_pm4_free(p);
    return ok && pair->draws == 2;
}

TEST(pm4_gfx10_sample_kept)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(submit_setup());
    static uint32_t source[256 * 256], output[512 * 512], expected[512 * 512];
    static uint8_t keys[4096];
    memset(keys, 0xff, sizeof keys);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(KEPT_INPUT, sizeof source, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(KEPT_OUTPUT, sizeof output, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(KEPT_KEYS, RL_ORBIS_PAGE, rw), 0);
    for (unsigned y = 0; y < 256; y++)
        for (unsigned x = 0; x < 256; x++) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 256, x, y, 0, &off));
            source[off / 4] = x * 0x01010101u ^ 0x0055aa00u;
        }
    for (unsigned mode = KEPT_PLAIN; mode <= KEPT_REMAP; mode++) {
        kept_pair pair = { mode, 0, 256, 256, 512, 512 };
        for (unsigned arm = 0; arm < 2; arm++) {
            memset(output, 0, sizeof output);
            CHECK(rl_orbis_write(KEPT_OUTPUT, output, sizeof output));
            CHECK(rl_orbis_write(KEPT_INPUT, source, sizeof source));
            CHECK(rl_orbis_write(KEPT_KEYS, keys, sizeof keys));
            CHECK(kept_run(&pair, !arm));
            CHECK(rl_orbis_read(KEPT_OUTPUT, output, sizeof output));
            if (!arm)
                memcpy(expected, output, sizeof output);
            CHECK(!memcmp(expected, output, sizeof output));
            uint32_t first;
            CHECK(rl_orbis_read(KEPT_INPUT, &first, 4));
            CHECK_EQ(first, mode == KEPT_CPU ? 0x12345678u : mode == KEPT_COMPUTE ? 0xfedcba98u : 0xff55aa00u);
            if (mode == KEPT_PLAIN || mode == KEPT_SRGB) {
                bool present[256] = { false };
                for (unsigned x = 128; x < 384; x++) {
                    uint64_t off;
                    CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 512, x, 256, 0, &off));
                    uint32_t pixel = output[off / 4];
                    present[pixel >> 24] = true;
                    if (mode == KEPT_PLAIN)
                        CHECK_EQ(pixel, (pixel >> 24) * 0x01010101u ^ 0x0055aa00u);
                }
                for (unsigned i = 0; i < 256; i++)
                    CHECK(present[i]);
            }
            CHECK_EQ(target_uploads, arm && mode <= KEPT_SRGB ? 2 : 3);
        }
    }
}
