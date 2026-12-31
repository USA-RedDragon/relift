/** @file fast_unit_draw.h
 * @brief Authored POS0 fixture only. Never a game draw or publication. */
#ifndef RL_ORBIS_FAST_UNIT_DRAW_H
#define RL_ORBIS_FAST_UNIT_DRAW_H

#include "fast_draw.h"
#include "fast_unit_run.h"

/** @brief A successful unit match and the independently sealed sole no-input
 * catalog pixel pin for this fixture. Supply the normalized authored raster
 * state for the same draw, including independent header and payload copies.
 * Leave raster.match null: a point match cannot certify a unit launch. */
typedef struct {
    const rl_fast_unit_match *match;
    const rl_fast_ps_pin *pixel;
    rl_fast_pair_input raster;
} rl_fast_unit_draw_input;

/** @brief Hold all match, pixel, resource and target storage frozen through
 * retirement under the private fixture owner's exclusion. Follow the device,
 * input and result rules of rl_fast_unit_run and rl_fast_draw. The triangle
 * list input becomes one ordered strip triple consumed as a triangle list.
 * RL_FAST_UNIT_SEPARATE_OBSERVATIONS remains open even on success. Return
 * private heap pixels only; free after comparison. Never publish them. */
const char *rl_fast_unit_draw(const rl_fast_unit_draw_input *unit, const rl_fast_inputs *in,
                              const rl_fast_target *target, rl_fast_pixels *out);

#endif
