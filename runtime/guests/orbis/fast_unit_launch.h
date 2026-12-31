/** @file fast_unit_launch.h
 * @brief Authored UnitGroupDraw input only. No live partition or execution claim. */
#ifndef RL_ORBIS_FAST_UNIT_LAUNCH_H
#define RL_ORBIS_FAST_UNIT_LAUNCH_H

#include "fast_launch.h"

enum { RL_FAST_UNIT_GROUP_DRAW = 2 };

/** @brief Wave zero only. Input i owns vertex slot i on vertex_lane[i].
 * The sole primitive occupies slot zero on primitive_lane. Its strip becomes
 * one list triangle in indices order, without reversal. No other owners.
 * Both independent logical bounds are ordered vertices, primitives. */
typedef struct {
    uint32_t contract, groups, waves, wave_size, primitives, reuse;
    uint32_t vertex_lane[3], primitive_lane, indices[3];
    uint32_t declared[2], reserved[2];
} rl_fast_unit_group;

typedef struct {
    rl_fast_unit_group group;
    rl_orbis_fast_launch launch;
    uint32_t es_lo, es_hi, vs_out_cntl;
} rl_fast_unit_launch;

/** @brief Check the author's assignment, not a hardware-derived wave map. */
static inline const char *rl_fast_unit_shape(const rl_fast_unit_group *g)
{
    if (!g || g->contract != RL_FAST_UNIT_GROUP_DRAW)
        return "unit contract";
    if (g->groups != 1)
        return "unit group count";
    if (g->waves != 1)
        return "unit wave count";
    if (g->wave_size != 64)
        return "unit Wave64";
    if (g->primitives != 1)
        return "unit primitive count";
    if (g->reuse)
        return "unit reuse";
    if (g->primitive_lane != 0)
        return "unit primitive lane";
    for (uint32_t i = 0; i < 3; ++i) {
        if (g->vertex_lane[i] != i)
            return "unit vertex lane";
        if (g->indices[i] != i)
            return "unit index order";
    }
    if (g->declared[0] != 3)
        return "unit declared vertices";
    if (g->declared[1] != 1)
        return "unit declared primitives";
    if (g->reserved[0] != 3)
        return "unit reserved vertices";
    if (g->reserved[1] != 1)
        return "unit reserved primitives";
    return NULL;
}

/** @brief Fixed position and optional single PARAM fixture. GE groups three vertices and one primitive;
 * on-chip E=3, P=1, J=1. Factor one, zero LDS and nine explicit users.
 * The effective ES pair is relocated; ownership and identity are separate. */
static inline const char *rl_fast_unit_registers(const rl_orbis_pm4 *p, rl_fast_unit_launch *u, bool linked)
{
    rl_orbis_fast_launch *f = &u->launch;
    const struct {
        uint32_t reg, expected;
        uint32_t *save;
        const char *missing, *mismatch;
    } fields[] = {
#define RL_UNIT_FIELD(reg, value, dest, name) { reg, value, dest, #name " unwritten", #name }
        RL_UNIT_FIELD(0xC242, RL_ORBIS_PRIM_TRIANGLES, &f->primitive, VGT_PRIMITIVE_TYPE),
        RL_UNIT_FIELD(0xC24D, 1, &f->instances, VGT_NUM_INSTANCES),
        RL_UNIT_FIELD(0xA2D5, 0x82030, &f->stages, VGT_SHADER_STAGES_EN),
        RL_UNIT_FIELD(0xC25B, (3u << 9) | 1, &f->ge_cntl, GE_CNTL),
        RL_UNIT_FIELD(0xA291, (1u << 22) | (1u << 11) | 3, &f->onchip, VGT_GS_ONCHIP_CNTL),
        RL_UNIT_FIELD(0xA2D3, 1, &f->subgroup, GE_NGG_SUBGRP_CNTL),
        RL_UNIT_FIELD(0xA1FF, 3, &f->max_output, GE_MAX_OUTPUT_PER_SUBGROUP),
        RL_UNIT_FIELD(0xA2CE, 3, &f->max_vert_out, VGT_GS_MAX_VERT_OUT),
        RL_UNIT_FIELD(0xA2E4, 0, &f->gs_instance, VGT_GS_INSTANCE_CNT),
        RL_UNIT_FIELD(0x2C8A, 0x002C0007, &f->rsrc1, SPI_SHADER_PGM_RSRC1_GS),
        RL_UNIT_FIELD(0x2C8B, 9u << 1, &f->rsrc2, SPI_SHADER_PGM_RSRC2_GS),
        RL_UNIT_FIELD(0xA1C2, 1, &f->idx_format, SPI_SHADER_IDX_FORMAT),
        RL_UNIT_FIELD(0xA1C3, 4, &f->pos_format, SPI_SHADER_POS_FORMAT),
        RL_UNIT_FIELD(0xA1B1, linked ? 0u : 128u, &f->out_config, SPI_VS_OUT_CONFIG),
        RL_UNIT_FIELD(0xA207, 0, &u->vs_out_cntl, PA_CL_VS_OUT_CNTL),
        RL_UNIT_FIELD(0xA29B, 2, &f->out_primitive, VGT_GS_OUT_PRIM_TYPE),
        RL_UNIT_FIELD(0xC24A, 0, NULL, GE_INDX_OFFSET),
        RL_UNIT_FIELD(0xA102, 0, NULL, VGT_INDX_OFFSET),
        RL_UNIT_FIELD(0xC25A, 0, NULL, VGT_INSTANCE_BASE_ID),
        RL_UNIT_FIELD(0xC24B, 0, NULL, GE_MULTI_PRIM_IB_RESET_EN),
        RL_UNIT_FIELD(0xA2A5, 0, NULL, VGT_MULTI_PRIM_IB_RESET_EN),
        RL_UNIT_FIELD(0xA210, 0, NULL, PA_STEREO_CNTL),
        RL_UNIT_FIELD(0xC25F, 0, NULL, GE_STEREO_CNTL),
        RL_UNIT_FIELD(0xC262, 0, NULL, GE_USER_VGPR_EN),
        RL_UNIT_FIELD(0xA2E5, 0, NULL, VGT_STRMOUT_CONFIG),
#undef RL_UNIT_FIELD
    };
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        if (!rl_fast_written(p, fields[i].reg))
            return fields[i].missing;
        uint32_t value = rl_orbis_pm4_reg(p, fields[i].reg);
        if (value != fields[i].expected)
            return fields[i].mismatch;
        if (fields[i].save)
            *fields[i].save = value;
    }
    if (!rl_fast_written(p, 0x2CC8))
        return "SPI_SHADER_PGM_LO_ES unwritten";
    if (!rl_fast_written(p, 0x2CC9))
        return "SPI_SHADER_PGM_HI_ES unwritten";
    u->es_lo = rl_orbis_pm4_reg(p, 0x2CC8);
    u->es_hi = rl_orbis_pm4_reg(p, 0x2CC9);
    if (u->es_hi > 255)
        return "SPI_SHADER_PGM_HI_ES";
    if (!u->es_hi && !u->es_lo)
        return "SPI_SHADER_PGM_LO_ES";
    f->user_count = (f->rsrc2 >> 1) & 31;
    for (uint32_t i = 0; i < f->user_count; ++i) {
        if (!rl_fast_written(p, 0x2C8C + i))
            return "SPI_SHADER_USER_DATA_GS unwritten";
        f->user[i] = rl_orbis_pm4_reg(p, 0x2C8C + i);
    }
    f->wave_size = 64;
    f->threads_field = (f->subgroup >> 9) & 511;
    f->vertex_limit = f->max_output & 1023;
    f->primitive_limit = (f->onchip >> 22) * (f->subgroup & 511);
    return NULL;
}

/** @brief Each logical axis must agree with both independent budgets. */
static inline const char *rl_fast_unit_bounds(const rl_fast_unit_launch *u)
{
    if (u->launch.vertex_limit != u->group.declared[0] || u->launch.vertex_limit != u->group.reserved[0])
        return "unit vertex limit";
    if (u->launch.primitive_limit != u->group.declared[1] || u->launch.primitive_limit != u->group.reserved[1])
        return "unit primitive limit";
    return NULL;
}

/** @brief At the prepared callback. NULL saves a complete input snapshot;
 * refusal leaves out untouched. No pin, start values or draw permission. */
static inline const char *rl_fast_unit_profile_snapshot(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                                      const rl_orbis_pm4_draw *d, const rl_fast_unit_group *group,
                                                      rl_fast_unit_launch *out, bool linked)
{
    if (!p || p->profile != &rl_orbis_pm4_gfx10 || !k || !d || !out)
        return "unit draw context";
    if (!p->regs[RL_PM4_SH] || !p->written[RL_PM4_SH] || !p->regs[RL_PM4_CONTEXT] ||
        !p->written[RL_PM4_CONTEXT] || !p->regs[RL_PM4_UCONFIG] || !p->written[RL_PM4_UCONFIG])
        return "unit register storage";
    const char *stop = rl_fast_unit_shape(group);
    if (stop)
        return stop;
    if (k->predicate || p->predicate_set || (k->header & 1))
        return "unit predicated draw";
    if (k->opcode != RL_PM4_DRAW_INDEX_AUTO || d->opcode != k->opcode ||
        d->index_stride || d->index_addr || d->index_max)
        return "unit indexed draw";
    if (k->header != 0xC0012D00u || k->count != 2 || !k->body || k->compute || d->addr != k->addr)
        return "unit AUTO packet";
    if (d->restart)
        return "unit restart";
    if (d->initiator != 2 || k->body[1] != d->initiator)
        return "unit initiator";
    if (d->count != 3 || k->body[0] != d->count)
        return "unit count";
    if (d->instances != 1)
        return "unit instanced draw";
    if (d->primitive != RL_ORBIS_PRIM_TRIANGLES)
        return "unit triangle list";
    rl_fast_unit_launch u = { .group = *group, .launch = { .count = d->count, .initiator = d->initiator } };
    stop = rl_fast_unit_registers(p, &u, linked);
    if (stop)
        return stop;
    stop = rl_fast_unit_bounds(&u);
    if (stop)
        return stop;
    *out = u;
    return NULL;
}

static inline const char *rl_orbis_fast_unit_snapshot(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                                      const rl_orbis_pm4_draw *d, const rl_fast_unit_group *group,
                                                      rl_fast_unit_launch *out)
{
    return rl_fast_unit_profile_snapshot(p, k, d, group, out, false);
}

#endif
