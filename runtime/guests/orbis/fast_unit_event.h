/** @file fast_unit_event.h
 * @brief Detached GFX10 prepared input. No partition, reservation or execution authority. */
#ifndef RL_ORBIS_FAST_UNIT_EVENT_H
#define RL_ORBIS_FAST_UNIT_EVENT_H

#include "fast_launch.h"

typedef struct {
    uint32_t value;
    bool written;
} rl_fast_unit_word;

/** @brief Effective writes may be inherited. Only user[0..user_count) is declared.
 * Limits are register ceilings, not evidence of allocation. The resource words
 * describe program controls, not system debugger state or its lifetime. */
typedef struct {
    uint64_t addr;
    uint32_t header, opcode, count, initiator, instances, index_stride;
    rl_orbis_primitive primitive;
    bool predicate, restart, provoking_last;
    rl_fast_unit_word topology, num_instances, index_type, reset_index, ge_restart, vgt_restart;
    rl_fast_unit_word ge_offset, vgt_offset, instance_base, mode, pa_stereo, ge_stereo, user_vgpr, streamout;
    rl_fast_unit_word stages, ge_cntl, onchip, subgroup, max_output, max_vert_out, gs_instance, pc_alloc, vrs;
    rl_fast_unit_word es_lo, es_hi, rsrc1, rsrc2, idx_format, pos_format, out_config, vs_out_cntl, out_primitive;
    rl_fast_unit_word user[32];
    uint32_t user_count, vertex_limit, primitive_limit;
} rl_fast_unit_event;

static inline rl_fast_unit_word rl_fast_event_word(const rl_orbis_pm4 *p, uint32_t reg)
{
    if (!rl_fast_written(p, reg))
        return (rl_fast_unit_word){ 0 };
    return (rl_fast_unit_word){ .value = rl_orbis_pm4_reg(p, reg), .written = true };
}

/** @brief Prepared callback only. Check the original packet and resolved draw
 * independently. Refusal leaves out untouched. No guest memory or code reads. */
static inline const char *rl_orbis_fast_unit_event(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                                   const rl_orbis_pm4_draw *d, rl_fast_unit_event *out)
{
    if (!p || p->profile != &rl_orbis_pm4_gfx10 || p->error[0] || !k || !d || !out)
        return "unit draw context";
    if (!p->regs[RL_PM4_SH] || !p->written[RL_PM4_SH] || !p->regs[RL_PM4_CONTEXT] ||
        !p->written[RL_PM4_CONTEXT] || !p->regs[RL_PM4_UCONFIG] || !p->written[RL_PM4_UCONFIG])
        return "unit register storage";
    rl_fast_unit_event e = {
        .addr = k->addr, .header = k->header, .opcode = k->opcode, .count = d->count, .initiator = d->initiator,
        .instances = d->instances, .index_stride = d->index_stride, .primitive = d->primitive,
        .predicate = k->predicate || p->predicate_set || (k->header & 1), .restart = d->restart,
        .provoking_last = d->raster.provoking_last,
    };
    if (e.predicate)
        return "unit predicated draw";
    if (e.opcode != RL_PM4_DRAW_INDEX_AUTO || d->opcode != e.opcode || e.index_stride || d->index_addr || d->index_max)
        return "unit indexed draw";
    if (e.header != 0xC0012D00u || k->count != 2 || !k->body || k->compute || d->addr != e.addr)
        return "unit AUTO packet";
    if (e.restart)
        return "unit restart";
    if (e.initiator != 2 || k->body[1] != e.initiator)
        return "unit initiator";
    if (e.count != 3 || k->body[0] != e.count)
        return "unit count";
    if (e.instances != 1)
        return "unit instanced draw";
    if (e.primitive != RL_ORBIS_PRIM_TRIANGLES)
        return "unit triangle list";
    if (e.provoking_last)
        return "unit provoking last";

    const struct {
        uint32_t reg, mask, expected;
        rl_fast_unit_word *word;
        const char *missing, *mismatch;
    } fields[] = {
#define RL_EVENT_MASK(reg, mask, expected, field, name) { reg, mask, expected, &e.field, #name " unwritten", #name }
#define RL_EVENT(reg, expected, field, name) RL_EVENT_MASK(reg, UINT32_MAX, expected, field, name)
        RL_EVENT(0xC242, RL_ORBIS_PRIM_TRIANGLES, topology, VGT_PRIMITIVE_TYPE),
        RL_EVENT(0xC24D, 1, num_instances, VGT_NUM_INSTANCES),
        RL_EVENT(0xA2D5, 0x82030, stages, VGT_SHADER_STAGES_EN),
        RL_EVENT(0xC25B, 0x601, ge_cntl, GE_CNTL),
        RL_EVENT(0xA291, 0x400803, onchip, VGT_GS_ONCHIP_CNTL),
        RL_EVENT(0xA2D3, 1, subgroup, GE_NGG_SUBGRP_CNTL),
        RL_EVENT(0xA1FF, 3, max_output, GE_MAX_OUTPUT_PER_SUBGROUP),
        RL_EVENT(0xA2CE, 3, max_vert_out, VGT_GS_MAX_VERT_OUT),
        RL_EVENT(0xA2E4, 0, gs_instance, VGT_GS_INSTANCE_CNT),
        RL_EVENT(0xA1C2, 1, idx_format, SPI_SHADER_IDX_FORMAT),
        RL_EVENT(0xA1C3, 4, pos_format, SPI_SHADER_POS_FORMAT),
        RL_EVENT_MASK(0xA1B1, ~128u, 0, out_config, SPI_VS_OUT_CONFIG),
        RL_EVENT(0xA207, 0, vs_out_cntl, PA_CL_VS_OUT_CNTL),
        RL_EVENT(0xA29B, 2, out_primitive, VGT_GS_OUT_PRIM_TYPE),
        RL_EVENT(0xC24A, 0, ge_offset, GE_INDX_OFFSET),
        RL_EVENT(0xA102, 0, vgt_offset, VGT_INDX_OFFSET),
        RL_EVENT(0xC25A, 0, instance_base, VGT_INSTANCE_BASE_ID),
        RL_EVENT(0xC24B, 0, ge_restart, GE_MULTI_PRIM_IB_RESET_EN),
        RL_EVENT(0xA2A5, 0, vgt_restart, VGT_MULTI_PRIM_IB_RESET_EN),
        RL_EVENT(0xA210, 0, pa_stereo, PA_STEREO_CNTL),
        RL_EVENT(0xC25F, 0, ge_stereo, GE_STEREO_CNTL),
        RL_EVENT(0xC262, 0, user_vgpr, GE_USER_VGPR_EN),
        RL_EVENT(0xA2E5, 0, streamout, VGT_STRMOUT_CONFIG),
        RL_EVENT_MASK(0xA205, 1u << 19, 0, mode, PA_SU_SC_MODE_CNTL),
        RL_EVENT_MASK(0x2CC8, 0, 0, es_lo, SPI_SHADER_PGM_LO_ES),
        RL_EVENT_MASK(0x2CC9, ~255u, 0, es_hi, SPI_SHADER_PGM_HI_ES),
        RL_EVENT_MASK(0x2C8A, 0, 0, rsrc1, SPI_SHADER_PGM_RSRC1_GS),
        RL_EVENT_MASK(0x2C8B, 0, 0, rsrc2, SPI_SHADER_PGM_RSRC2_GS),
#undef RL_EVENT
#undef RL_EVENT_MASK
    };
    for (size_t i = 0; i < sizeof fields / sizeof *fields; ++i) {
        rl_fast_unit_word w = rl_fast_event_word(p, fields[i].reg);
        if (!w.written)
            return fields[i].missing;
        if ((w.value & fields[i].mask) != fields[i].expected)
            return fields[i].mismatch;
        *fields[i].word = w;
    }
    if (!e.es_hi.value && !e.es_lo.value)
        return "SPI_SHADER_PGM_LO_ES";
    e.index_type = rl_fast_event_word(p, 0xC243);
    e.reset_index = rl_fast_event_word(p, 0xA103);
    e.pc_alloc = rl_fast_event_word(p, 0xC260);
    e.vrs = rl_fast_event_word(p, 0xC263);
    if (e.pc_alloc.written && (e.pc_alloc.value & ~0x7FFu))
        return "GE_PC_ALLOC";
    if (e.vrs.written && e.vrs.value)
        return "GE_VRS_RATE";
    if (rl_fast_written(p, 0xA2AB))
        return "unit opaque context";
    if (rl_fast_written(p, 0x2C48))
        return "unit vertex program";
    uint32_t r1 = e.rsrc1.value, r2 = e.rsrc2.value;
    if (r1 & (1u << 20))
        return "unit privilege";
    if (r1 & (1u << 22))
        return "unit debug";
    if (r2 & 64)
        return "unit trap";
    if (r2 & 0xFF80)
        return "unit exception";
    if ((r1 & 0x10FFF000u) != 0x002C0000u)
        return "SPI_SHADER_PGM_RSRC1_GS";
    if (r2 & 0xF7FCFFC1u)
        return "SPI_SHADER_PGM_RSRC2_GS";
    e.user_count = ((r2 >> 1) & 31) | ((r2 >> 22) & 32);
    if (e.user_count > 32)
        return "unit user count";
    for (uint32_t i = 0; i < e.user_count; ++i) {
        e.user[i] = rl_fast_event_word(p, 0x2C8C + i);
        if (!e.user[i].written)
            return "SPI_SHADER_USER_DATA_GS unwritten";
    }
    e.vertex_limit = e.max_output.value & 1023;
    e.primitive_limit = (e.onchip.value >> 22) * (e.subgroup.value & 511);
    *out = e;
    return NULL;
}

#endif
