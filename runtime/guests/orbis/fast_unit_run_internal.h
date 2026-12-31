/** @file fast_unit_run_internal.h
 * @brief Checked projections for the shared detached compute transaction. */
#ifndef RL_ORBIS_FAST_UNIT_RUN_INTERNAL_H
#define RL_ORBIS_FAST_UNIT_RUN_INTERNAL_H

#include "fast_unit_linked_internal.h"

enum { RL_FAST_UNIT_MAX_PARAMS = 31 };

const char *rl_fast_unit_preflight(const rl_fast_unit_match *m, const rl_fast_unit_linked_match *linked,
                                   const rl_fast_inputs *in, rl_fast_wave *wave);
const char *rl_fast_unit_scratch(const rl_fast_unit_group *g, const rl_fast_candidate *c, uint32_t *param,
                                 const uint32_t *scratch, uint32_t position[12]);
const char *rl_fast_unit_record(const rl_fast_unit_group *g, const rl_fast_candidate *c,
                                const uint32_t position[12],
                                const uint32_t *param, const uint32_t *record);

#endif
