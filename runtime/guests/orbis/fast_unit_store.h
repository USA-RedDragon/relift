/** @file fast_unit_store.h
 * @brief One isolated store-capable unit triangle, never a player call. */
#ifndef RL_ORBIS_FAST_UNIT_STORE_H
#define RL_ORBIS_FAST_UNIT_STORE_H

#include "fast_store_owner.h"
#include "fast_unit_draw.h"

/** @brief Borrow a frozen adapter-3 match, sole pixel pin, normalized raster
 * and independently pinned issue. The only shader input is the s4:s5 table.
 * Supply exactly three VA-ordered direct grants: that table, the entire
 * structured buffer and the tight RGBA8 picture. Hold queue and external
 * exclusion over the fixture, including code, commands and both observations,
 * through retirement. Call unlocked. No replay or fallback after refusal.
 * RL_FAST_UNIT_SEPARATE_OBSERVATIONS remains open even on success. */
const char *rl_fast_unit_store(rl_ps_ownership mode, const rl_fast_unit_draw_input *unit,
                               const rl_fast_inputs *in, const rl_fast_store_plan *plan,
                               const rl_ps_draw_range ranges[3]);

#endif
