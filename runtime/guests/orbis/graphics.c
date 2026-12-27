/** @file graphics.c
 * @brief Query the immutable shader catalog by live GFX10 draw state.
 * Mesa gfx10.json, radv_cmd_buffer.c and radv_shader.c at d31140da.
 * Program addresses identify the bytes to compare, not variant identity.
 */
#include "graphics.h"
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

static void issue(rl_orbis_graphics_pair *pair, const char *field)
{
    size_t used = strlen(pair->error);
    snprintf(pair->error + used, sizeof pair->error - used, "%s%s", used ? "; " : "", field);
}

/** @brief GFX10 passthrough with POS0 and either POS1.z or a PARAM0.
 * Mesa d31140da radv_shader_graphics.c and ac_nir_prerast_utils.c. */
static void ngg_outputs(const rl_orbis_pm4 *p, uint32_t r2, rl_orbis_graphics_pair *pair, bool param)
{
    if (rl_orbis_pm4_reg(p, 0xC25A))
        issue(pair, "VGT_INSTANCE_BASE_ID");
    if (rl_orbis_pm4_reg(p, 0xC24A))
        issue(pair, "GE_INDX_OFFSET");
    if (rl_orbis_pm4_reg(p, 0xA102))
        issue(pair, "VGT_INDX_OFFSET");
    if (rl_orbis_pm4_reg(p, 0xA210))
        issue(pair, "PA_STEREO_CNTL");
    if (rl_orbis_pm4_reg(p, 0xC25F))
        issue(pair, "GE_STEREO_CNTL");
    if (rl_orbis_pm4_reg(p, 0xC262))
        issue(pair, "GE_USER_VGPR_EN");
    uint32_t capacity = rl_orbis_pm4_reg(p, 0xA1FF);
    if (capacity < 3 || capacity > 256)
        issue(pair, "GE_MAX_OUTPUT_PER_SUBGROUP");
    uint32_t group = rl_orbis_pm4_reg(p, 0xC25B);
    if (!(group & 511))
        issue(pair, "GE_CNTL.PRIM_GRP_SIZE");
    if (((group >> 9) & 511) < 3 || ((group >> 9) & 511) > 256)
        issue(pair, "GE_CNTL.VERT_GRP_SIZE");
    if (group >> 20)
        issue(pair, "GE_CNTL reserved bits");
    uint32_t out = rl_orbis_pm4_reg(p, 0xA207);
    if (out & 0xFF)
        issue(pair, "PA_CL_VS_OUT_CNTL.CLIP_DIST_ENA");
    if (out & 0xFF00)
        issue(pair, "PA_CL_VS_OUT_CNTL.CULL_DIST_ENA");
    static const char *const fields[] = {
        "USE_VTX_POINT_SIZE", "USE_VTX_EDGE_FLAG", "USE_VTX_RENDER_TARGET_INDX", "USE_VTX_VIEWPORT_INDX",
        "USE_VTX_KILL_FLAG", "VS_OUT_MISC_VEC_ENA", "VS_OUT_CCDIST0_VEC_ENA", "VS_OUT_CCDIST1_VEC_ENA",
        "VS_OUT_MISC_SIDE_BUS_ENA", "USE_VTX_GS_CUT_FLAG", "USE_VTX_SHD_OBJPRIM_ID", "USE_VTX_LINE_WIDTH",
    };
    uint32_t delta = param ? out : out ^ ((1u << 18) | (1u << 21) | (1u << 24));
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
        if (delta & (1u << (16 + i)))
            issue(pair, fields[i]);
    if (delta >> 28)
        issue(pair, "PA_CL_VS_OUT_CNTL reserved bits");
    if (rl_orbis_pm4_reg(p, 0xA1B1) != (param ? 0 : 0x80))
        issue(pair, "SPI_VS_OUT_CONFIG");
    if (rl_orbis_pm4_reg(p, 0xA1C3) != (param ? 4 : 0x44))
        issue(pair, "SPI_SHADER_POS_FORMAT");
    if (rl_orbis_pm4_reg(p, 0xA1C2) != 1)
        issue(pair, "SPI_SHADER_IDX_FORMAT");
    if (rl_orbis_pm4_reg(p, 0xA2D3) != 1)
        issue(pair, "GE_NGG_SUBGRP_CNTL");
    if (rl_orbis_pm4_reg(p, 0xA2E4))
        issue(pair, "VGT_GS_INSTANCE_CNT");
    if (((rl_orbis_pm4_reg(p, 0x2C8A) >> 29) & 3) != 3)
        issue(pair, "GS_VGPR_COMP_CNT");
    if (((r2 >> 16) & 3) != 3)
        issue(pair, "ES_VGPR_COMP_CNT");
    if (r2 & 1)
        issue(pair, "SPI_SHADER_PGM_RSRC2_GS.SCRATCH_EN");
    if (r2 & 0xF004FFC0)
        issue(pair, "SPI_SHADER_PGM_RSRC2_GS shared VGPR, off-chip LDS, trap or exception");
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
    size_t start = strlen(pair->error);
    if (hi > 255)
        issue(pair, "PGM_HI");
    if (users > 32)
        issue(pair, "USER_SGPR overflow");
    if (ps && rl_orbis_pm4_reg(p, 0xA1B3) != inputs)
        issue(pair, "SPI_PS_INPUT_ENA != ADDR");
    if (ps && rl_orbis_pm4_reg(p, 0xA1C4))
        issue(pair, "SPI_SHADER_Z_FORMAT");
    if (!ps && rl_orbis_pm4_reg(p, 0xA2E5))
        issue(pair, "VGT_STRMOUT_CONFIG");
    if (!ps && (stages & ~0xE78000u) != (ngg ? 0x02002010u : 0))
        issue(pair, "VGT_SHADER_STAGES_EN");
    const rl_orbis_graphics *found = NULL;
    unsigned different = 0, candidates = 0;
    for (size_t i = 0; program->graphics && i < program->graphics_count; i++) {
        const rl_orbis_graphics *v = &program->graphics[i];
        if (v->stage != stage || hi > 255)
            continue;
        if (!matches(p, pc, v))
            continue;
        bool clamp = ps && (v->requirements & RL_ORBIS_PS_DX10_CLAMP);
        uint32_t expected = clamp ? 1 + ((v->rsrc1_mode >> 21) & 1) : 0;
        if (v->dx10_clamp_key != expected || (clamp && !(v->requirements & RL_ORBIS_PS_QUAD_CONTROL)))
            issue(pair, "quad requirements: DX10_CLAMP key");
        uint32_t keyed_mode = mode | (clamp ? rl_orbis_pm4_reg(p, rsrc) & (1u << 21) : 0);
        unsigned mismatch = (v->user_sgprs != users) | ((v->rsrc1_mode != keyed_mode) << 1) | ((v->wave_size != wave) << 2) |
                            ((v->ps_input_addr != inputs) << 3) | ((v->color_format != color) << 4);
        if (mismatch) {
            different |= mismatch;
            continue;
        }
        if (!v->spv || v->spv_bytes < 20 || v->spv_bytes % 4 || v->spv[0] != 0x07230203)
            issue(pair, "invalid AOT module");
        if (found)
            issue(pair, "ambiguous AOT shader");
        candidates++;
        found = v;
    }
    if (candidates == 1 && users <= 32) {
        if (ps)
            pair->diagnostic_pixel = found;
        else
            pair->diagnostic_vertex = found;
    }
    if (ngg)
        ngg_outputs(p, r2, pair, found && (found->requirements & RL_ORBIS_GS_PARAM0));
    if (found && !pair->error[start]) {
        if (ps)
            pair->pixel = found;
        else
            pair->vertex = found;
        return true;
    }
    size_t used = strlen(pair->error);
    snprintf(pair->error + used, sizeof pair->error - used,
             "%s%s: %s; %sUSER_SGPR=%u %sRSRC1_MODE=%#x %swave %sSPI_PS_INPUT_ADDR=%#x "
             "%sSPI_SHADER_COL_FORMAT=%#x",
             used ? "; " : "", found ? "unsupported state" : different ? "AOT state mismatch" : "no AOT code match",
             ps ? "pixel" : ngg ? "NGG" : "vertex", different & 1 ? "*" : "", users,
             different & 2 ? "*" : "", mode, different & 4 ? "*" : "", different & 8 ? "*" : "", inputs,
             different & 16 ? "*" : "", color);
    return false;
}

const char *rl_orbis_graphics_select(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair)
{
    *pair = (rl_orbis_graphics_pair){ 0 };
    if (!program->gfx10 || p->profile != &rl_orbis_pm4_gfx10)
        return "not a GFX10 draw";
    unsigned stage = rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13) ? 2 : 3;
    bool pixel = select_stage(program, p, pair, 1);
    bool vertex = select_stage(program, p, pair, stage);
    if (pixel && vertex) {
        /** @brief Mesa gfx103.json and radv_shader_graphics.c: PARAM0 offset
         * zero, one interpolator, perspective center enabled only. */
        uint32_t gs = pair->vertex->requirements, ps = pair->pixel->requirements;
        bool param = stage == 2 && (gs & RL_ORBIS_GS_PARAM0);
        if (ps & RL_ORBIS_PS_QUAD_CONTROL) {
            const rl_orbis_graphics *v = pair->pixel;
            bool joined = (ps & RL_ORBIS_PS_GUARDED_JOIN) != 0;
            unsigned required = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_QUAD_CONTROL;
            if (joined)
                required |= RL_ORBIS_PS_GUARDED_JOIN | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER |
                            RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_DX10_CLAMP;
            if ((joined ? ps : ps & ~RL_ORBIS_PS_DX10_CLAMP) != required || !param ||
                gs != (RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0))
                issue(pair, ps & RL_ORBIS_PS_GUARDED_JOIN ? "quad requirements; guarded perspective requirements" : "quad requirements");
            /** @brief Mesa gfx103.json: FRONT_FACE_ALL_BITS has no consumer with
             * only PERSP_CENTER_ENA. Keep all interpolation controls at zero. */
            if (joined && (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
                issue(pair, "quad SPI_BARYC_CNTL");
            if (v->user_sgprs != (joined ? 6u : 4u))
                issue(pair, "quad USER_SGPR");
            if (v->wave_size != 64)
                issue(pair, "quad wave");
            if ((v->rsrc1_mode & ~(1u << 21)) != 0xC0000)
                issue(pair, "quad RSRC1_MODE");
            if (v->color_format != (joined ? 4u : 9u))
                issue(pair, "quad SPI_SHADER_COL_FORMAT");
            ps = RL_ORBIS_PS_PERSP_PARAM0;
        }
        if (ps & RL_ORBIS_PS_GUARDED_JOIN) {
            const rl_orbis_graphics *v = pair->pixel;
            if (ps != (RL_ORBIS_PS_GUARDED_JOIN | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_TEXTURE |
                       RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT) ||
                gs != (RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0) || !param)
                issue(pair, "guarded perspective requirements");
            if (v->user_sgprs != 6)
                issue(pair, "guarded perspective USER_SGPR");
            if (v->wave_size != 64 || v->rsrc1_mode != 0xC0000)
                issue(pair, "guarded perspective wave or RSRC1_MODE");
            if (v->color_format != 4)
                issue(pair, "guarded perspective SPI_SHADER_COL_FORMAT");
            ps = RL_ORBIS_PS_PERSP_PARAM0;
        }
        if (ps & RL_ORBIS_PS_MRT) {
            if (rl_orbis_color_count(pair->pixel->color_format) == 1)
                issue(pair, "unsupported multiple render targets");
            ps &= ~RL_ORBIS_PS_MRT;
        }
        uint32_t mode = ps & (RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PERSP_PARAM0);
        if (param != !!mode || (!param && ((ps & RL_ORBIS_PS_PARAM0_ZW) || (gs & RL_ORBIS_GS_PARAM0_ZW))))
            issue(pair, "mismatched PARAM0 stages");
        if (param) {
            if (!(gs & RL_ORBIS_GS_VERTEX_PASSTHROUGH) || (ps & ~(mode | RL_ORBIS_PS_PARAM0_ZW)) ||
                (mode != RL_ORBIS_PS_FLAT_PARAM0 && mode != RL_ORBIS_PS_PERSP_PARAM0))
                issue(pair, "PARAM0 requirements");
            if ((ps & RL_ORBIS_PS_PARAM0_ZW) && !(gs & RL_ORBIS_GS_PARAM0_ZW))
                issue(pair, "PARAM0_ZW missing");
            if (rl_orbis_pm4_reg(p, 0xA191) != (mode == RL_ORBIS_PS_FLAT_PARAM0 ? 1u << 10 : 0))
                issue(pair, "SPI_PS_INPUT_CNTL_0");
            if ((rl_orbis_pm4_reg(p, 0xA1B6) & ~0x8000u) != 1)
                issue(pair, "SPI_PS_IN_CONTROL");
            if (pair->pixel->ps_input_addr != 2)
                issue(pair, "PARAM0 SPI_PS_INPUT_ADDR");
        }
    }
    if (!pixel || !vertex || pair->error[0]) {
        pair->pixel = pair->vertex = NULL;
        return pair->error;
    }
    return NULL;
}
