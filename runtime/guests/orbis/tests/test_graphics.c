/** @file test_graphics.c
 * @brief Exact shader selection from command state and guest memory.
 */
#include "graphics.h"
#include "draw.h"
#include "runner.h"
#include <string.h>

static uint32_t image[130];
static unsigned descriptor_reads;

static bool read_code(uint64_t addr, void *dst, size_t bytes)
{
    if (addr == 0x20000)
        descriptor_reads++;
    if (addr < 0x10000 || addr - 0x10000 >= sizeof image || bytes > sizeof image - (addr - 0x10000))
        return false;
    memcpy(dst, (uint8_t *)image + (addr - 0x10000), bytes);
    return true;
}

static void set(rl_orbis_pm4 *p, unsigned reg, uint32_t value)
{
    CHECK(rl_orbis_pm4_set(p, reg >= 0xC000 ? RL_PM4_UCONFIG : reg >= 0xA000 ? RL_PM4_CONTEXT : RL_PM4_SH, reg, &value, 1));
}

TEST(orbis_graphics_exact_variants)
{
    const uint32_t code[] = { 1, 2 }, vs[] = { 3, 4 }, module[] = { 0x07230203, 0x10000, 0, 1, 0 };
    rl_orbis_graphics catalog[] = {
        { code, module, sizeof code, sizeof module, 1, 4, 0x8F0000, 17, 9, 64, .source = 0 },
        { vs, module, sizeof vs, sizeof module, 3, 0, 0, 0, 0, 32, .source = 0 },
        { 0 },
    };
    rl_orbis_program program = { .gfx10 = true, .graphics = catalog, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_code;
    memcpy(image, code, sizeof code);
    memcpy(image + 64, vs, sizeof vs);
    set(p, 0x2C08, 0x100);
    set(p, 0x2C0A, 0x8F0001);
    set(p, 0x2C0B, 8);
    set(p, 0x2C48, 0x101);
    set(p, 0xA1B3, 17);
    set(p, 0xA1B4, 17);
    set(p, 0xA1C5, 9);
    set(p, 0xA2D5, 1u << 23);
    rl_orbis_graphics_pair pair;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    CHECK(pair.pixel == catalog && pair.vertex == catalog + 1);
    set(p, 0x2C0B, 6);
    const char *reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && !strstr(reason, "fnv1a64") && !strstr(reason, " at 0x") && strstr(reason, "pixel") && strstr(reason, "USER_SGPR"));
    set(p, 0xA1C4, 1);
    set(p, 0xA2E5, 1);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "SPI_SHADER_Z_FORMAT") && strstr(reason, "VGT_STRMOUT_CONFIG") && strstr(reason, "USER_SGPR"));
    set(p, 0xA1C4, 0);
    set(p, 0xA2E5, 0);
    set(p, 0x2C0B, 8);
    image[1]++;
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "pixel") != NULL);
    image[1]--;
    catalog[2] = catalog[0];
    program.graphics_count++;
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "ambiguous") != NULL);
    program.graphics_count--;
    const unsigned regs[] = { 0x2C09, 0x2C0A, 0x2C0B, 0xA1B3, 0xA1B4, 0xA1B6, 0xA1C4, 0xA1C5, 0xA2D5, 0xA2E5, 0x2C48 };
    const unsigned bits[] = { 8, 12, 27, 1, 1, 15, 0, 1, 23, 0, 1 };
    for (size_t i = 0; i < sizeof regs / sizeof *regs; i++) {
        uint32_t value = rl_orbis_pm4_reg(p, regs[i]);
        set(p, regs[i], value ^ (1u << bits[i]));
        CHECK(rl_orbis_graphics_select(&program, p, &pair) != NULL);
        set(p, regs[i], value);
    }
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    const uint32_t bundle[] = { 5, 0x07230203, 0x10000, 0, 1, 0, 0x07230203, 0x10000, 0, 1, 0 };
    catalog[1].spv = bundle;
    catalog[1].spv_bytes = sizeof bundle;
    catalog[1].requirements = 16;
    set(p, 0xA1B1, 0x80);
    set(p, 0xA1C3, 4);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    catalog[1].requirements = 16 | (1u << 8);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B1, 0);
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "SPI_VS_OUT_CONFIG"));
    set(p, 0xA1B1, 0x80);
    catalog[1].requirements = 16 | (34u << 8);
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "unsupported VS requirements"));
    catalog[1].requirements = 16;
    catalog[1].spv_bytes -= 4;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "invalid AOT module"));
    catalog[1].spv_bytes = sizeof bundle;
    const unsigned vs_regs[] = { 0xA1B1, 0xA1C3, 0xA207, 0x2C4B, 0xC24A, 0xC25A, 0xA102 };
    for (unsigned i = 0; i < sizeof vs_regs / sizeof *vs_regs; i++) {
        uint32_t value = rl_orbis_pm4_reg(p, vs_regs[i]);
        set(p, vs_regs[i], value ^ 1);
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        set(p, vs_regs[i], value);
    }
    catalog[1].spv = module;
    catalog[1].spv_bytes = sizeof module;
    catalog[1].requirements = 0;
    catalog[1].stage = 2;
    set(p, 0x2CC8, 0x101);
    uint32_t passthrough = (1u << 25) | (1u << 22) | (1u << 13) | (2u << 3);
    set(p, 0xA2D5, passthrough);
    set(p, 0xA1B1, 0x80);
    set(p, 0xA1C3, 0x44);
    set(p, 0xA1C2, 1);
    set(p, 0xA207, (1u << 18) | (1u << 21) | (1u << 24));
    set(p, 0xA2D3, 1);
    set(p, 0xA1FF, 3);
    set(p, 0xC25B, 1 | (3 << 9));
    set(p, 0x2C8A, 3u << 29);
    set(p, 0x2C8B, 3u << 16);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    CHECK(pair.vertex == catalog + 1);
    const struct { unsigned reg, bit; const char *field; } invalid[] = {
        { 0xA1B1, 7, "SPI_VS_OUT_CONFIG" }, { 0xA1C3, 5, "SPI_SHADER_POS_FORMAT" },
        { 0xA1C2, 1, "SPI_SHADER_IDX_FORMAT" }, { 0xA207, 1, "CLIP_DIST" }, { 0xA207, 8, "CULL_DIST" },
        { 0xA207, 19, "USE_VTX_VIEWPORT_INDX" }, { 0xA207, 18, "USE_VTX_RENDER_TARGET_INDX" },
        { 0xA207, 20, "USE_VTX_KILL_FLAG" }, { 0xA207, 24, "VS_OUT_MISC_SIDE_BUS_ENA" },
        { 0xA2D3, 1, "GE_NGG_SUBGRP_CNTL" }, { 0xA2E4, 0, "VGT_GS_INSTANCE_CNT" },
        { 0x2C8A, 29, "GS_VGPR_COMP_CNT" }, { 0x2C8B, 16, "ES_VGPR_COMP_CNT" }, { 0x2C8B, 0, "SCRATCH_EN" },
        { 0xA2E5, 0, "VGT_STRMOUT_CONFIG" },
        { 0xA1FF, 0, "GE_MAX_OUTPUT_PER_SUBGROUP" }, { 0xC25B, 0, "PRIM_GRP_SIZE" },
        { 0xC25B, 9, "VERT_GRP_SIZE" }, { 0xA210, 0, "PA_STEREO_CNTL" },
        { 0xC25F, 0, "GE_STEREO_CNTL" }, { 0xC262, 0, "GE_USER_VGPR_EN" },
        { 0xC25A, 0, "VGT_INSTANCE_BASE_ID" }, { 0xC24A, 0, "GE_INDX_OFFSET" }, { 0xA102, 0, "VGT_INDX_OFFSET" },
    };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        unsigned reg = invalid[i].reg, value = rl_orbis_pm4_reg(p, reg);
        set(p, reg, value ^ (1u << invalid[i].bit));
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, invalid[i].field) && !pair.vertex && !pair.pixel);
        set(p, reg, value);
    }
    const unsigned forbidden[] = { 0, 2, 3, 4, 5, 13, 19, 20, 25, 26 };
    for (size_t i = 0; i < sizeof forbidden / sizeof *forbidden; i++) {
        set(p, 0xA2D5, passthrough ^ (1u << forbidden[i]));
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "VGT_SHADER_STAGES_EN") && !pair.vertex && !pair.pixel);
    }
    set(p, 0xA2D5, passthrough);
    set(p, 0xA207, 0);
    set(p, 0xA1B1, 0);
    set(p, 0xA1C3, 4);
    set(p, 0xA1B6, 1);
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    set(p, 0x2C0A, 0xC0000);
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_QUAD_CONTROL;
    catalog[0].rsrc1_mode = 0xC0000;
    catalog[0].ps_input_addr = 2;
    catalog[1].requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    for (uint32_t bit = 1; bit; bit <<= 1) {
        if (bit == RL_ORBIS_PS_QUAD_CONTROL)
            continue;
        catalog[0].requirements ^= bit;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "quad requirements"));
        catalog[0].requirements ^= bit;
    }
    set(p, 0x2C0A, 0x2C0000);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    catalog[0].requirements |= RL_ORBIS_PS_DX10_CLAMP;
    catalog[0].rsrc1_mode = 0x2C0000;
    catalog[0].dx10_clamp_key = 2;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0x2C0A, 0xC0000);
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    catalog[2] = catalog[0];
    catalog[2].rsrc1_mode = 0xC0000;
    catalog[2].dx10_clamp_key = 1;
    program.graphics_count++;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.pixel == catalog + 2);
    set(p, 0x2C0A, 0x2C0000);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.pixel == catalog);
    program.graphics_count--;
    for (unsigned bit = 0; bit < 2; bit++) {
        catalog[0].rsrc1_mode = 0xC0000 | (bit << 21);
        set(p, 0x2C0A, catalog[0].rsrc1_mode);
        catalog[0].dx10_clamp_key = 0;
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        catalog[0].dx10_clamp_key = 2 - bit;
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        catalog[0].dx10_clamp_key = 1 + bit;
        catalog[0].requirements ^= RL_ORBIS_PS_DX10_CLAMP;
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        catalog[0].requirements ^= RL_ORBIS_PS_DX10_CLAMP;
    }
    catalog[0].requirements ^= RL_ORBIS_PS_DX10_CLAMP;
    catalog[0].dx10_clamp_key = 0;
    catalog[0].rsrc1_mode = 0xC0000;
    set(p, 0x2C0A, 0xC0000);
    for (unsigned variant = 0; variant < 3; variant++) {
        bool joined = variant != 0;
        unsigned clamp = variant == 2, other_users = joined ? 4 : 6, other_color = joined ? 9 : 4;
        unsigned ieee = 0x8C0000 | (clamp << 21);
        if (joined) {
            catalog[0].requirements = 15634;
            catalog[0].user_sgprs = 6;
            catalog[0].color_format = 4;
            catalog[0].rsrc1_mode = 0xC0000 | (clamp << 21);
            set(p, 0x2C0B, 12);
            set(p, 0xA1C5, 4);
            set(p, 0x2C0A, catalog[0].rsrc1_mode);
            catalog[0].dx10_clamp_key = 2 - clamp;
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "DX10_CLAMP key"));
            catalog[0].dx10_clamp_key = 1 + clamp;
            for (uint32_t bit = 1; bit; bit <<= 1) {
                set(p, 0xA1B8, bit);
                reason = rl_orbis_graphics_select(&program, p, &pair);
                if (bit == (1u << 24))
                    CHECK(!reason);
                else
                    CHECK(reason && strstr(reason, "SPI_BARYC_CNTL"));
            }
            set(p, 0xA1B8, 1u << 24);
            for (uint32_t bit = 1; bit; bit <<= 1) {
                catalog[0].requirements ^= bit;
                reason = rl_orbis_graphics_select(&program, p, &pair);
                CHECK(reason && strstr(reason, "quad requirements"));
                catalog[0].requirements ^= bit;
            }
        }
        const struct { unsigned reg, value; uint32_t *field; unsigned key; const char *stop; } bad[] = {
            { 0x2C0B, other_users * 2, &catalog[0].user_sgprs, other_users, "quad USER_SGPR" },
            { 0x2C0A, ieee, &catalog[0].rsrc1_mode, ieee, "quad RSRC1_MODE" },
            { 0xA1B6, 0x8001, &catalog[0].wave_size, 32, "quad wave" },
            { 0xA1C5, other_color, &catalog[0].color_format, other_color, "quad SPI_SHADER_COL_FORMAT" },
            { 0xA1B3, 0, NULL, 0, "SPI_PS_INPUT_ENA" },
            { 0xA1B4, 0, &catalog[0].ps_input_addr, 0, "SPI_PS_INPUT_ENA" },
            { 0xA1B6, 2, NULL, 0, "SPI_PS_IN_CONTROL" },
            { 0xA191, 1, NULL, 0, "SPI_PS_INPUT_CNTL_0" },
            { 0xA191, 0, &catalog[1].requirements, RL_ORBIS_GS_PARAM0, "quad requirements" },
        };
        for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            uint32_t previous = rl_orbis_pm4_reg(p, bad[i].reg);
            uint32_t *field = bad[i].field, key = field ? *field : 0;
            set(p, bad[i].reg, bad[i].value);
            if (field)
                *field = bad[i].key;
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, bad[i].stop));
            if (field)
                *field = key;
            set(p, bad[i].reg, previous);
        }
        CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    }
    catalog[0].requirements = 256 | 2 | 16 | 1024 | 16384 | 4096 | 8192;
    catalog[0].ps_input_addr = 0x2002;
    set(p, 0xA1B3, 0x2002);
    set(p, 0xA1B4, 0x2002);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "PA_SC_MODE_CNTL_0.MSAA_ENABLE"));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1C4, 0xA000, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; i++)
        set(p, state[i], 0);
    rl_orbis_graphics original = catalog[0];
    catalog[0].requirements = 32768 | 256;
    catalog[0].ps_input_addr = 2;
    catalog[0].color_format = 9;
    catalog[0].dx10_clamp_key = 0;
    catalog[0].rsrc1_mode = 0xC0000;
    set(p, 0x2C0A, 0xC0000);
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    set(p, 0xA1C5, 9);
    set(p, 0xA203, 0);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    const unsigned restricted[] = { 0xA200, 0xA203, 0xA292, 0xA2F8 };
    for (unsigned i = 0; i < sizeof restricted / sizeof *restricted; i++) {
        set(p, restricted[i], 1);
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        set(p, restricted[i], 0);
    }
    uint32_t saved_vertex = catalog[1].requirements;
    catalog[1].requirements |= RL_ORBIS_GS_PARAM0_ZW;
    catalog[0].requirements = RL_ORBIS_PS_MULTIPLIER | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_DX10_CLAMP;
    catalog[0].color_format = 4;
    catalog[0].dx10_clamp_key = 1;
    set(p, 0xA1C5, 4);
    set(p, 0xA1B8, 0);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA203, 0x10);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA200, 2);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "DB_DEPTH_CONTROL.Z_ENABLE"));
    set(p, 0xA200, 0);
    const struct { uint32_t value; const char *field; } order[] = {
        { 0x20, "Z_ORDER" }, { 0x30, "Z_ORDER" }, { 0x11, "Z_EXPORT_ENABLE" }, { 0x50, "KILL_ENABLE" },
        { 0x210, "EXEC_ON_HIER_FAIL" }, { 0x410, "EXEC_ON_NOOP" }, { 0x1010, "DEPTH_BEFORE_SHADER" },
    };
    for (unsigned i = 0; i < sizeof order / sizeof *order; i++) {
        set(p, 0xA203, order[i].value);
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, order[i].field));
    }
    set(p, 0xA203, 0);
    set(p, 0x2C0A, 0x2C0000);
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    catalog[0].dx10_clamp_key = 2;
    catalog[0].rsrc1_mode = 0x2C0000;
    set(p, 0xA1B8, 1u << 24);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B3, 2 | (1u << 12));
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B3, 2);
    set(p, 0xA1B8, 1);
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B8, 0);
    catalog[0].dx10_clamp_key = 1;
    catalog[0].rsrc1_mode = 0xC0000;
    set(p, 0x2C0A, 0xC0000);
    catalog[1].requirements = saved_vertex;
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    catalog[0].color_format = 9;
    catalog[0].dx10_clamp_key = 0;
    set(p, 0xA1C5, 9);
    catalog[0].requirements = 65536 | 256;
    set(p, 0xA1B8, 0);
    catalog[0].user_sgprs = 4;
    set(p, 0x2C0B, 8);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    for (unsigned i = 0; i < sizeof restricted / sizeof *restricted; i++) {
        set(p, restricted[i], 1);
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        set(p, restricted[i], 0);
    }
    set(p, 0xA1B8, 1u << 24);
    set(p, 0x2C0B, original.user_sgprs * 2);
    catalog[0] = original;
    set(p, 0xA1B3, 0x2002);
    set(p, 0xA1B4, 0x2002);
    set(p, 0xA1C5, 4);
    set(p, 0xA203, 0x40);
    for (unsigned clamp = 0; clamp < 2; clamp++) {
        catalog[0].rsrc1_mode = 0xC0000 | (clamp << 21);
        set(p, 0x2C0A, catalog[0].rsrc1_mode);
        catalog[0].dx10_clamp_key = 2 - clamp;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "DX10_CLAMP key"));
        catalog[0].dx10_clamp_key = 1 + clamp;
        CHECK(!rl_orbis_graphics_select(&program, p, &pair));
        for (uint32_t bit = 1; bit; bit <<= 1) {
            catalog[0].requirements ^= bit;
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "requirements"));
            catalog[0].requirements ^= bit;
        }
    }
    set(p, 0xC25B, 1 | (32 << 9));
    set(p, 0xA1FF, 32);
    set(p, 0xA291, 32 | (1 << 11) | (1 << 22));
    set(p, 0xA08F, 15);
    set(p, 0x2C0C, 0x20000);
    set(p, 0x2C0D, 0);
    const rl_orbis_indirect recipe = { .version = 1, .guard = 3, .image.words = 8, .sampler.words = 4 };
    program.indirect = &recipe;
    program.indirect_count = 1;
    p->ordered_memory = true;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .instances = 1, .count = 3,
                                     .primitive = RL_ORBIS_PRIM_TRIANGLES, .color[0].format = RL_ORBIS_RGBA8 };
    const struct { unsigned reg, bit; const char *field; } changes[] = {
        { 0xA292, 0, "PA_SC_MODE_CNTL_0.MSAA_ENABLE" }, { 0xA293, 16, "PA_SC_MODE_CNTL_1.PS_ITER_SAMPLE" },
        { 0xA2F8, 2, "PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES" }, { 0xA2F8, 22, "PA_SC_AA_CONFIG.MSAA_EXPOSED_SAMPLES" },
        { 0xA201, 4, "DB_EQAA.PS_ITER_SAMPLES" }, { 0xA201, 1, "DB_EQAA.MAX_ANCHOR_SAMPLES" },
        { 0xA201, 8, "DB_EQAA.MASK_EXPORT_NUM_SAMPLES" }, { 0xA201, 14, "DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES" },
        { 0xA201, 25, "DB_EQAA.OVERRASTERIZATION_AMOUNT" }, { 0xA201, 27, "DB_EQAA.ENABLE_POSTZ_OVERRASTERIZATION" },
        { 0xA31D, 12, "CB_COLOR0_ATTRIB.NUM_SAMPLES" }, { 0xA31D, 16, "CB_COLOR0_ATTRIB.NUM_FRAGMENTS" },
        { 0xA200, 0, "DB_DEPTH_CONTROL.STENCIL_ENABLE" }, { 0xA200, 1, "DB_DEPTH_CONTROL.Z_ENABLE" },
        { 0xA200, 2, "DB_DEPTH_CONTROL.Z_WRITE_ENABLE" }, { 0xA200, 3, "DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE" },
        { 0xA203, 4, "DB_SHADER_CONTROL.Z_ORDER" }, { 0xA203, 6, "DB_SHADER_CONTROL.KILL_ENABLE" },
        { 0xA203, 12, "DB_SHADER_CONTROL.DEPTH_BEFORE_SHADER" }, { 0xA203, 8, "DB_SHADER_CONTROL.MASK_EXPORT_ENABLE" },
        { 0xA2DC, 0, "DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE" }, { 0xC263, 0, "GE_VRS_RATE" },
        { 0xA019, 4, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_X" }, { 0xA212, 6, "PA_CL_VRS_CNTL.HTILE_RATE_COMBINER_MODE" },
        { 0xA203, 0, "DB_SHADER_CONTROL.Z_EXPORT_ENABLE" }, { 0xA203, 1, "DB_SHADER_CONTROL.STENCIL_TEST_VAL_EXPORT_ENABLE" },
        { 0xA203, 2, "DB_SHADER_CONTROL.STENCIL_OP_VAL_EXPORT_ENABLE" }, { 0xA203, 7, "DB_SHADER_CONTROL.COVERAGE_TO_MASK_ENABLE" },
        { 0xA191, 1, "SPI_PS_INPUT_CNTL_0" }, { 0xA1B8, 0, "SPI_BARYC_CNTL" },
        { 0xA1C4, 0, "SPI_SHADER_Z_FORMAT" }, { 0xA000, 0, "DB_RENDER_CONTROL" },
    };
    for (unsigned i = 0; i < sizeof changes / sizeof *changes; i++) {
        unsigned reg = changes[i].reg, saved = rl_orbis_pm4_reg(p, reg);
        rl_orbis_pm4_space space = reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
        p->written[space][reg - p->profile->ranges[space].first] = 0;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "unwritten") && strstr(reason, changes[i].field));
        set(p, reg, saved ^ (1u << changes[i].bit));
        for (unsigned guard = 0; guard < 2; guard++) {
            set(p, 0x2C0E, guard);
            p->error[0] = p->detail[0] = 0;
            CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
            CHECK(strstr(p->error, changes[i].field) && !descriptor_reads);
        }
        set(p, reg, saved);
        CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    }
    set(p, 0xA200, 2);
    set(p, 0xA010, 4);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "DB_Z_INFO.NUM_SAMPLES"));
    set(p, 0xA200, 0);
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
    CHECK(strstr(p->error, "indirect descriptor unreadable") && descriptor_reads == 1);
    CHECK(strstr(rl_orbis_quad_stop(false, true, true), "VK_KHR_shader_quad_control"));
    CHECK(strstr(rl_orbis_quad_stop(true, false, true), "VK_KHR_shader_maximal_reconvergence"));
    CHECK(strstr(rl_orbis_quad_stop(true, true, false), "fragment subgroup QUAD"));
    CHECK(!rl_orbis_quad_stop(true, true, true));
    const char *const missing[] = { "Vulkan 1.2", "barycentric", "RTE", "signed zero", "vertexPipelineStoresAndAtomics",
                                    "fragmentStoresAndAtomics", "maximal_reconvergence", "quad_control", "subgroup QUAD" };
    for (unsigned i = 0; i < sizeof missing / sizeof *missing; i++) {
        reason = rl_orbis_joined_quad_stop(0x1FFu ^ (1u << i));
        CHECK(reason && strstr(reason, missing[i]));
    }
    CHECK(!rl_orbis_joined_quad_stop(0x1FF));
    rl_orbis_pm4_free(p);
}
