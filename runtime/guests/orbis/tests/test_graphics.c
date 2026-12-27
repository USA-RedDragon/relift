/** @file test_graphics.c
 * @brief Exact shader selection from command state and guest memory.
 */
#include "graphics.h"
#include "runner.h"
#include <string.h>

static uint32_t image[130];

static bool read_code(uint64_t addr, void *dst, size_t bytes)
{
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
    rl_orbis_pm4_free(p);
}
