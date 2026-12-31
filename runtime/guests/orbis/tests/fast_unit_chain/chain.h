/** @file chain.h
 * @brief Gate-only one-wave adapters. No match, catalog pin or guest draw. */
#ifndef RL_FAST_CHAIN_TEST_H
#define RL_FAST_CHAIN_TEST_H

#include "../../fast_unit_draw_internal.h"

typedef struct {
    rl_fast_pair pair;
    rl_fast_token token;
    rl_fast_geometry geometry;
} chain_receipt;

const char *chain_pair(const rl_fast_unit_match *fixture, const rl_fast_pair_input *raster, rl_fast_pair *pair);
const char *chain_run(const rl_fast_unit_match *fixture, const rl_fast_wave *start,
                      const rl_fast_inputs *in, chain_receipt *result);
const char *chain_consume(chain_receipt *receipt, const rl_fast_inputs *in,
                          const rl_fast_target *target, rl_fast_pixels *out);

#endif
