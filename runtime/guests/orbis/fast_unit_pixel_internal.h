/** @file fast_unit_pixel_internal.h
 * @brief Reuse the detached pair checks without selecting a draw route. */
#ifndef RL_ORBIS_FAST_UNIT_PIXEL_INTERNAL_H
#define RL_ORBIS_FAST_UNIT_PIXEL_INTERNAL_H

#include "fast_unit_pixel.h"

const char *rl_fast_unit_pixel_layout(const rl_fast_pair_input *d, const rl_fast_unit_pixel_reads *reads,
                                      const rl_fast_unit_pixel_store *store);

#endif
