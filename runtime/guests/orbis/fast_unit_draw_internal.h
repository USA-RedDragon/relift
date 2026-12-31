/** @file fast_unit_draw_internal.h
 * @brief Private transitions for one authored unit triangle. */
#ifndef RL_ORBIS_FAST_UNIT_DRAW_INTERNAL_H
#define RL_ORBIS_FAST_UNIT_DRAW_INTERNAL_H

#include "fast_draw_internal.h"
#include "fast_unit_draw.h"

const char *rl_fast_unit_pair(const rl_fast_unit_draw_input *unit, rl_fast_pair *pair);
const char *rl_fast_unit_compute(const rl_fast_unit_match *match, const rl_fast_inputs *in,
                                 rl_fast_token *out, rl_fast_geometry *geometry);
const char *rl_fast_unit_draw_record(const rl_fast_unit_draw_input *unit, const rl_fast_inputs *in,
                                     const rl_fast_geometry *geometry, rl_fast_words record);

#endif
