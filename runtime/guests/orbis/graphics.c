/** @file graphics.c
 * @brief Query the immutable shader catalog by live GFX10 draw state.
 * Mesa gfx10.json, radv_cmd_buffer.c and radv_shader.c at d31140da.
 * Program addresses identify the bytes to compare, not variant identity.
 */
#include "graphics.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static bool matches(const rl_orbis_pm4 *p, uint64_t pc, const rl_orbis_graphics *v)
{
    if (!v->code || !v->code_bytes || v->code_bytes % 4 || v->code_bytes > (UINT64_C(1) << 48) - pc)
        return false;
    uint8_t bytes[256];
    for (size_t i = 0; i < v->code_bytes;) {
        size_t n = v->code_bytes - i;
        if (n > sizeof bytes)
            n = sizeof bytes;
        if (!p->read(pc + i, bytes, n) || memcmp(bytes, (const uint8_t *)v->code + i, n))
            return false;
        i += n;
    }
    return true;
}

/** @brief GFX10 passthrough with POS0, layer in POS1.z and no parameters.
 * Mesa d31140da radv_shader_graphics.c and ac_nir_prerast_utils.c. */
static const char *ngg_outputs(const rl_orbis_pm4 *p, uint32_t r2)
{
    if (rl_orbis_pm4_reg(p, 0xC25A))
        return "VGT_INSTANCE_BASE_ID";
    if (rl_orbis_pm4_reg(p, 0xC24A))
        return "GE_INDX_OFFSET";
    if (rl_orbis_pm4_reg(p, 0xA102))
        return "VGT_INDX_OFFSET";
    if (rl_orbis_pm4_reg(p, 0xA210))
        return "PA_STEREO_CNTL";
    if (rl_orbis_pm4_reg(p, 0xC25F))
        return "GE_STEREO_CNTL";
    if (rl_orbis_pm4_reg(p, 0xC262))
        return "GE_USER_VGPR_EN";
    uint32_t capacity = rl_orbis_pm4_reg(p, 0xA1FF);
    if (capacity < 3 || capacity > 256)
        return "GE_MAX_OUTPUT_PER_SUBGROUP";
    uint32_t group = rl_orbis_pm4_reg(p, 0xC25B);
    if (!(group & 511))
        return "GE_CNTL.PRIM_GRP_SIZE";
    if (((group >> 9) & 511) < 3 || ((group >> 9) & 511) > 256)
        return "GE_CNTL.VERT_GRP_SIZE";
    if (group >> 20)
        return "GE_CNTL reserved bits";
    uint32_t out = rl_orbis_pm4_reg(p, 0xA207);
    if (out & 0xFF)
        return "PA_CL_VS_OUT_CNTL.CLIP_DIST_ENA";
    if (out & 0xFF00)
        return "PA_CL_VS_OUT_CNTL.CULL_DIST_ENA";
    static const char *const fields[] = {
        "USE_VTX_POINT_SIZE", "USE_VTX_EDGE_FLAG", "USE_VTX_RENDER_TARGET_INDX", "USE_VTX_VIEWPORT_INDX",
        "USE_VTX_KILL_FLAG", "VS_OUT_MISC_VEC_ENA", "VS_OUT_CCDIST0_VEC_ENA", "VS_OUT_CCDIST1_VEC_ENA",
        "VS_OUT_MISC_SIDE_BUS_ENA", "USE_VTX_GS_CUT_FLAG", "USE_VTX_SHD_OBJPRIM_ID", "USE_VTX_LINE_WIDTH",
    };
    uint32_t delta = out ^ ((1u << 18) | (1u << 21) | (1u << 24));
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
        if (delta & (1u << (16 + i)))
            return fields[i];
    if (delta)
        return "PA_CL_VS_OUT_CNTL reserved bits";
    if (rl_orbis_pm4_reg(p, 0xA1B1) != 0x80)
        return "SPI_VS_OUT_CONFIG";
    if (rl_orbis_pm4_reg(p, 0xA1C3) != 0x44)
        return "SPI_SHADER_POS_FORMAT";
    if (rl_orbis_pm4_reg(p, 0xA1C2) != 1)
        return "SPI_SHADER_IDX_FORMAT";
    if (rl_orbis_pm4_reg(p, 0xA2D3) != 1)
        return "GE_NGG_SUBGRP_CNTL";
    if (rl_orbis_pm4_reg(p, 0xA2E4))
        return "VGT_GS_INSTANCE_CNT";
    if (((rl_orbis_pm4_reg(p, 0x2C8A) >> 29) & 3) != 3)
        return "GS_VGPR_COMP_CNT";
    if (((r2 >> 16) & 3) != 3)
        return "ES_VGPR_COMP_CNT";
    if (r2 & 1)
        return "SPI_SHADER_PGM_RSRC2_GS.SCRATCH_EN";
    if (r2 & 0xF004FFC0)
        return "SPI_SHADER_PGM_RSRC2_GS shared VGPR, off-chip LDS, trap or exception";
    return NULL;
}

static bool select_stage(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair, unsigned stage)
{
    bool ps = stage == 1, ngg = stage == 2;
    uint32_t base = ps ? 0x2C08 : ngg ? 0x2CC8 : 0x2C48;
    uint32_t rsrc = ngg ? 0x2C8A : base + 2;
    uint32_t mode = rl_orbis_pm4_reg(p, rsrc) & 0x8FF000;
    uint32_t r2 = rl_orbis_pm4_reg(p, rsrc + 1);
    uint32_t users = ((r2 >> 1) & 31) | ((r2 >> 22) & 32);
    uint32_t inputs = ps ? rl_orbis_pm4_reg(p, 0xA1B4) : 0;
    uint32_t color = ps ? rl_orbis_pm4_reg(p, 0xA1C5) : 0;
    uint32_t stages = rl_orbis_pm4_reg(p, 0xA2D5);
    uint32_t w32 = ps ? rl_orbis_pm4_reg(p, 0xA1B6) & 0x8000 : stages & (1u << (ngg ? 22 : 23));
    uint32_t wave = w32 ? 32 : 64;
    uint64_t hi = rl_orbis_pm4_reg(p, base + 1);
    uint64_t pc = (hi << 40) | ((uint64_t)rl_orbis_pm4_reg(p, base) << 8);
    const char *reason = NULL;
    if (hi > 255)
        reason = "PGM_HI";
    else if (users > 32)
        reason = "USER_SGPR overflow";
    else if (ps && rl_orbis_pm4_reg(p, 0xA1B3) != inputs)
        reason = "SPI_PS_INPUT_ENA != ADDR";
    else if (ps && rl_orbis_pm4_reg(p, 0xA1C4))
        reason = "SPI_SHADER_Z_FORMAT";
    else if (!ps && rl_orbis_pm4_reg(p, 0xA2E5))
        reason = "VGT_STRMOUT_CONFIG";
    else if (!ps && (stages & ~0xE78000u) != (ngg ? 0x02002010u : 0))
        reason = "VGT_SHADER_STAGES_EN";
    else if (ngg)
        reason = ngg_outputs(p, r2);
    const rl_orbis_graphics *found = NULL;
    size_t extent = 0;
    unsigned different = 0;
    for (size_t i = 0; program->graphics && i < program->graphics_count; i++) {
        const rl_orbis_graphics *v = &program->graphics[i];
        if (v->stage != stage || hi > 255)
            continue;
        if (v->source == pc && v->code_bytes > extent)
            extent = v->code_bytes;
        if (!matches(p, pc, v))
            continue;
        extent = v->code_bytes;
        unsigned mismatch = (v->user_sgprs != users) | ((v->rsrc1_mode != mode) << 1) | ((v->wave_size != wave) << 2) |
                            ((v->ps_input_addr != inputs) << 3) | ((v->color_format != color) << 4);
        if (mismatch) {
            different |= mismatch;
            continue;
        }
        if (!v->spv || v->spv_bytes < 20 || v->spv_bytes % 4 || v->spv[0] != 0x07230203)
            reason = "invalid AOT module";
        if (found)
            reason = "ambiguous AOT shader";
        found = v;
    }
    if (found && !reason) {
        if (ps)
            pair->pixel = found;
        else
            pair->vertex = found;
        return true;
    }
    uint64_t hash = UINT64_C(14695981039346656037);
    size_t n = 0;
    while (hi <= 255 && n < (extent ? extent : 256) && n < (UINT64_C(1) << 48) - pc) {
        uint8_t bytes[4];
        if (!p->read(pc + n, bytes, sizeof bytes))
            break;
        for (unsigned j = 0; j < 4; j++)
            hash = (hash ^ bytes[j]) * UINT64_C(1099511628211);
        n += 4;
    }
    snprintf(pair->error, sizeof pair->error,
             "%s: %s at %#" PRIx64 " fnv1a64=%016" PRIx64 " (%zu bytes%s); %sUSER_SGPR=%u %sRSRC1_MODE=%#x %swave=%u "
             "%sSPI_PS_INPUT_ADDR=%#x %sSPI_SHADER_COL_FORMAT=%#x VGT_SHADER_STAGES_EN=%#x (* differs)",
             reason ? reason : different ? "AOT state mismatch" : "no AOT code match", ps ? "pixel" : ngg ? "NGG" : "vertex",
             pc, hash, n, !n ? ", unreadable" : n != extent ? ", prefix" : "", different & 1 ? "*" : "", users,
             different & 2 ? "*" : "", mode, different & 4 ? "*" : "", wave, different & 8 ? "*" : "", inputs,
             different & 16 ? "*" : "", color, stages);
    return false;
}

const char *rl_orbis_graphics_select(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair)
{
    *pair = (rl_orbis_graphics_pair){ 0 };
    if (!program->gfx10 || p->profile != &rl_orbis_pm4_gfx10)
        return "not a GFX10 draw";
    unsigned stage = rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13) ? 2 : 3;
    if (!select_stage(program, p, pair, 1) || !select_stage(program, p, pair, stage)) {
        pair->pixel = pair->vertex = NULL;
        return pair->error;
    }
    return NULL;
}
