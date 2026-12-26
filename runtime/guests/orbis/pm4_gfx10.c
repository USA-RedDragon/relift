/**
 * @file pm4_gfx10.c
 * @brief The PS5 profile of the PM4 front end (gfx10.3): the SH, context
 * and uconfig windows of Mesa's sid.h (gfx9 and later have no SET_CONFIG_REG,
 * so no config range) and the shared handlers. AGC's own packets (the
 * gfx10 RELEASE_MEM and ACQUIRE_MEM forms, the indexed SET_*_REG packets)
 * come next; EVENT_WRITE_EOP and INDEX_TYPE, which gfx10 dropped, stay
 * unhandled.
 */
#include "pm4.h"

const rl_orbis_pm4_profile rl_orbis_pm4_gfx10 = {
    .name = "gfx10.3",
    .ranges = {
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
        [RL_PM4_INDIRECT_BUFFER] = rl_orbis_pm4_indirect_buffer,
        [RL_PM4_SET_CONTEXT_REG] = rl_orbis_pm4_set_context_reg,
        [RL_PM4_SET_SH_REG] = rl_orbis_pm4_set_sh_reg,
        [RL_PM4_SET_UCONFIG_REG] = rl_orbis_pm4_set_uconfig_reg,
    },
};
