/**
 * @file pm4_gfx7.c
 * @brief The PS4 profile of the PM4 front end (Liverpool, gfx7): the
 * register ranges of the generation (config, SH, context and uconfig, Mesa
 * sid.h's SI_CONFIG_REG, SI_SH_REG, SI_CONTEXT_REG and CIK_UCONFIG_REG
 * windows) and the shared handlers only. The PS4 lane adds Gnm's packets.
 */
#include "pm4.h"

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
        [RL_PM4_INDIRECT_BUFFER] = rl_orbis_pm4_indirect_buffer,
        [RL_PM4_SET_CONFIG_REG] = rl_orbis_pm4_set_config_reg,
        [RL_PM4_SET_CONTEXT_REG] = rl_orbis_pm4_set_context_reg,
        [RL_PM4_SET_SH_REG] = rl_orbis_pm4_set_sh_reg,
        [RL_PM4_SET_UCONFIG_REG] = rl_orbis_pm4_set_uconfig_reg,
    },
};
