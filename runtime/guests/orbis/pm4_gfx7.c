/**
 * @file pm4_gfx7.c
 * @brief The PS4 profile of the PM4 front end (Liverpool, gfx7): the
 * register ranges of the generation (config, SH, context and uconfig, Mesa
 * sid.h's SI_CONFIG_REG, SI_SH_REG, SI_CONTEXT_REG and CIK_UCONFIG_REG
 * windows), ME memory uploads and synchronous end-of-pipe writes.
 */
#include "pm4.h"
#include "pm4_shadow.h"

#include <inttypes.h>

enum { EVENT_WRITE_EOP = 0x47 };

/** @brief AMD's MIT si_ci_vi_merged_pm4defs.h and si_ci_vi_merged_enum.h:
 * CI packs the interrupt and data selects into the high address word.
 * The synchronous walk has no pending rendering or dirty GPU cache lines
 * when it reaches a timestamp event. A GPU clock requires a provider. */
static bool event_write_eop(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->count != 5 || k->predicate)
        return rl_orbis_pm4_fail(p, k, "EVENT_WRITE_EOP requires five unpredicated body words");
    uint32_t event = k->body[0], control = k->body[2];
    unsigned type = event & 63, index = (event >> 8) & 15;
    if (index != 5 || (type != 4 && type != 0x14 && type != 0x28 && type != 0x29 && type != 0x2b && type != 0x2d))
        return rl_orbis_pm4_fail(p, k, "EVENT_WRITE_EOP event %u index %u", type, index);
    if ((event & (1u << 24)) || (control & 0x1cfe0000u))
        return rl_orbis_pm4_fail(p, k, "unsupported EVENT_WRITE_EOP control");
    unsigned intr = (control >> 24) & 3, sel = control >> 29;
    if (sel > 3 || intr == 3 || (intr == 1 && sel) || (intr == 2 && !sel))
        return rl_orbis_pm4_fail(p, k, "EVENT_WRITE_EOP interrupt %u data select %u", intr, sel);
    if (intr && !p->cb.interrupt)
        return rl_orbis_pm4_fail(p, k, "EVENT_WRITE_EOP with no interrupt callback");
    uint64_t addr = ((uint64_t)(control & 0xffff) << 32) | k->body[1];
    size_t n = sel == 0 ? 0 : sel == 1 ? 4 : 8;
    if (n && addr % n)
        return rl_orbis_pm4_fail(p, k, "EVENT_WRITE_EOP address %#" PRIx64 " is not %zu-byte aligned", addr, n);
    uint64_t value = k->body[3];
    if (sel == 2)
        value |= (uint64_t)k->body[4] << 32;
    if (sel == 3) {
        if (!p->cb.timestamp)
            return rl_orbis_pm4_fail(p, k, "EVENT_WRITE_EOP timestamp with no clock");
        value = p->cb.timestamp(p->cb.user);
    }
    if (n && !rl_shadow_write(p, SH_LABEL, addr, &value, n))
        return rl_orbis_pm4_fail(p, k, "EVENT_WRITE_EOP writes %zu bytes at %#" PRIx64 ", which is not mapped", n, addr);
    if (intr && !p->cb.interrupt(p->cb.user, p, addr, value))
        return rl_orbis_pm4_fail(p, k, "the EVENT_WRITE_EOP interrupt failed");
    return true;
}

/** @brief CI ME: refuse ATC and unsupported cache policy (AMD si_ci_vi_merged_pm4defs.h). */
static bool write_data(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    return rl_orbis_pm4_write_data(p, k, (15u << 8) | (1u << 16) | (1u << 20) | (1u << 25));
}

const rl_orbis_pm4_profile rl_orbis_pm4_gfx7 = {
    .name = "gfx7",
    .ranges = {
        [RL_PM4_CONFIG] = { 0x2000, 0xC00 },
        [RL_PM4_SH] = { 0x2C00, 0x400 },
        [RL_PM4_CONTEXT] = { 0xA000, 0x2000 },
        [RL_PM4_UCONFIG] = { 0xC000, 0x4000 },
    },
    .handlers = {
        [RL_PM4_NOP] = rl_orbis_pm4_nop,
        [RL_PM4_SET_BASE] = rl_orbis_pm4_set_base,
        [RL_PM4_DISPATCH_DIRECT] = rl_orbis_pm4_dispatch_direct,
        [RL_PM4_DISPATCH_INDIRECT] = rl_orbis_pm4_dispatch_indirect,
        [RL_PM4_DRAW_INDEX_2] = rl_orbis_pm4_draw_index_2,
        [RL_PM4_DRAW_INDEX_AUTO] = rl_orbis_pm4_draw_index_auto,
        [RL_PM4_WRITE_DATA] = write_data,
        [EVENT_WRITE_EOP] = event_write_eop,
        [RL_PM4_INDIRECT_BUFFER] = rl_orbis_pm4_indirect_buffer,
        [RL_PM4_SET_CONFIG_REG] = rl_orbis_pm4_set_config_reg,
        [RL_PM4_SET_CONTEXT_REG] = rl_orbis_pm4_set_context_reg,
        [RL_PM4_SET_SH_REG] = rl_orbis_pm4_set_sh_reg,
        [RL_PM4_SET_UCONFIG_REG] = rl_orbis_pm4_set_uconfig_reg,
    },
};
