/** @file fast_launch.h
 * @brief Input evidence only for a direct GFX10 FAST point launch.
 * Mesa d31140da gfx103.json, radv_shader_info.c and radv_shader_graphics.c.
 * No wave count, lane values, allocation, linked memory or exports are implied. */
#ifndef RL_ORBIS_FAST_LAUNCH_H
#define RL_ORBIS_FAST_LAUNCH_H

#include "pm4.h"

typedef struct {
    uint32_t count, instances, primitive, initiator;
    uint32_t stages, ge_cntl, onchip, subgroup, max_output, max_vert_out, gs_instance;
    uint32_t rsrc1, rsrc2, idx_format, pos_format, out_config, out_primitive;
    uint32_t wave_size, threads_field, vertex_limit, primitive_limit, user_count, user[32];
} rl_orbis_fast_launch;

/** @brief Only fixed GFX10 register numbers in the three profile ranges. */
static inline bool rl_fast_written(const rl_orbis_pm4 *p, uint32_t reg)
{
    rl_orbis_pm4_space s = reg >= 0xC000 ? RL_PM4_UCONFIG : reg >= 0xA000 ? RL_PM4_CONTEXT : RL_PM4_SH;
    return p->written[s][reg - p->profile->ranges[s].first] != 0;
}

/** @brief At the prepared callback only. NULL means a complete input snapshot,
 * not permission to draw. A refusal leaves the previous record untouched. */
static inline const char *rl_orbis_fast_snapshot(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                                 const rl_orbis_pm4_draw *d, rl_orbis_fast_launch *out)
{
    if (!p || p->profile != &rl_orbis_pm4_gfx10 || !k || !d || !out)
        return "FAST draw context";
    if (k->opcode != RL_PM4_DRAW_INDEX_AUTO || k->header != 0xC0012D00u || k->count != 2 || !k->body ||
        k->predicate || k->compute || p->predicate_set || d->opcode != k->opcode || d->addr != k->addr ||
        d->index_stride || d->index_addr || d->index_max || d->restart)
        return "direct DRAW_INDEX_AUTO required";
    if (d->initiator != 2 || k->body[1] != d->initiator)
        return "VGT_DRAW_INITIATOR";
    if (k->body[0] != d->count)
        return "DRAW_INDEX_AUTO count mismatch";
    if (!d->count)
        return "empty FAST draw";
    rl_orbis_fast_launch f = {
        .count = d->count, .instances = d->instances, .primitive = d->primitive, .initiator = d->initiator,
    };
    const struct {
        uint32_t reg, mask, expected;
        uint32_t *save;
        const char *missing, *mismatch;
    } fields[] = {
#define RL_FAST_FIELD(reg, mask, value, dest, name) { reg, mask, value, dest, #name " unwritten", #name }
        RL_FAST_FIELD(0xC242, UINT32_MAX, RL_ORBIS_PRIM_POINTS, NULL, VGT_PRIMITIVE_TYPE),
        RL_FAST_FIELD(0xC24D, UINT32_MAX, 1, NULL, VGT_NUM_INSTANCES),
        RL_FAST_FIELD(0xA2D5, UINT32_MAX, 0x82030, &f.stages, VGT_SHADER_STAGES_EN),
        RL_FAST_FIELD(0xC25B, UINT32_MAX, 0x201, &f.ge_cntl, GE_CNTL),
        RL_FAST_FIELD(0xA291, UINT32_MAX, 0x400801, &f.onchip, VGT_GS_ONCHIP_CNTL),
        RL_FAST_FIELD(0xA2D3, UINT32_MAX, 128, &f.subgroup, GE_NGG_SUBGRP_CNTL),
        RL_FAST_FIELD(0xA1FF, UINT32_MAX, 128, &f.max_output, GE_MAX_OUTPUT_PER_SUBGROUP),
        RL_FAST_FIELD(0xA2CE, UINT32_MAX, 128, &f.max_vert_out, VGT_GS_MAX_VERT_OUT),
        RL_FAST_FIELD(0xA2E4, UINT32_MAX, 0, &f.gs_instance, VGT_GS_INSTANCE_CNT),
        RL_FAST_FIELD(0x2C8A, 0x10500000u, 0, &f.rsrc1, SPI_SHADER_PGM_RSRC1_GS),
        RL_FAST_FIELD(0x2C8B, 0xF7FCFFC1u, 1u << 19, &f.rsrc2, SPI_SHADER_PGM_RSRC2_GS),
        RL_FAST_FIELD(0xA1C2, UINT32_MAX, 1, &f.idx_format, SPI_SHADER_IDX_FORMAT),
        RL_FAST_FIELD(0xA1C3, 0, 0, &f.pos_format, SPI_SHADER_POS_FORMAT),
        RL_FAST_FIELD(0xA1B1, 0, 0, &f.out_config, SPI_VS_OUT_CONFIG),
        RL_FAST_FIELD(0xA29B, UINT32_MAX, 2, &f.out_primitive, VGT_GS_OUT_PRIM_TYPE),
        RL_FAST_FIELD(0xC24A, UINT32_MAX, 0, NULL, GE_INDX_OFFSET),
        RL_FAST_FIELD(0xA102, UINT32_MAX, 0, NULL, VGT_INDX_OFFSET),
        RL_FAST_FIELD(0xC25A, UINT32_MAX, 0, NULL, VGT_INSTANCE_BASE_ID),
        RL_FAST_FIELD(0xC24B, UINT32_MAX, 0, NULL, GE_MULTI_PRIM_IB_RESET_EN),
        RL_FAST_FIELD(0xA2A5, UINT32_MAX, 0, NULL, VGT_MULTI_PRIM_IB_RESET_EN),
        RL_FAST_FIELD(0xA210, UINT32_MAX, 0, NULL, PA_STEREO_CNTL),
        RL_FAST_FIELD(0xC25F, UINT32_MAX, 0, NULL, GE_STEREO_CNTL),
        RL_FAST_FIELD(0xC262, UINT32_MAX, 0, NULL, GE_USER_VGPR_EN),
        RL_FAST_FIELD(0xA2E5, UINT32_MAX, 0, NULL, VGT_STRMOUT_CONFIG),
#undef RL_FAST_FIELD
    };
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++) {
        if (!rl_fast_written(p, fields[i].reg))
            return fields[i].missing;
        uint32_t value = rl_orbis_pm4_reg(p, fields[i].reg);
        if ((value & fields[i].mask) != fields[i].expected)
            return fields[i].mismatch;
        if (fields[i].save)
            *fields[i].save = value;
    }
    if (f.primitive != RL_ORBIS_PRIM_POINTS || f.instances != 1)
        return "prepared FAST input mismatch";
    f.user_count = ((f.rsrc2 >> 1) & 31) | ((f.rsrc2 >> 22) & 32);
    if (f.user_count > 32)
        return "USER_SGPR overflow";
    for (uint32_t i = 0; i < f.user_count; i++) {
        if (!rl_fast_written(p, 0x2C8C + i))
            return "SPI_SHADER_USER_DATA_GS unwritten";
        f.user[i] = rl_orbis_pm4_reg(p, 0x2C8C + i);
    }
    f.wave_size = f.stages & (1u << 22) ? 32 : 64;
    f.threads_field = (f.subgroup >> 9) & 511;
    f.vertex_limit = f.max_output & 1023;
    f.primitive_limit = (f.onchip >> 22) * (f.subgroup & 511);
    *out = f;
    return NULL;
}

/** @brief One direct input point, not proof of a hardware group or wave count. */
static inline const char *rl_orbis_fast_singleton(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                                  const rl_orbis_pm4_draw *d, rl_orbis_fast_launch *out)
{
    rl_orbis_fast_launch launch;
    const char *stop = rl_orbis_fast_snapshot(p, k, d, out ? &launch : NULL);
    if (stop)
        return stop;
    if (launch.count != 1)
        return "FAST direct singleton";
    *out = launch;
    return NULL;
}

#endif
