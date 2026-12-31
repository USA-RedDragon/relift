/** @file fast_draw_internal.h
 * @brief Single-use bridge between two submissions on the same guest queue. */
#ifndef RL_ORBIS_FAST_DRAW_INTERNAL_H
#define RL_ORBIS_FAST_DRAW_INTERNAL_H

#include "fast_draw.h"
#include "vkdev.h"

typedef struct {
    const rlvk_dev *device;
    rlvk_buf buffer;
    uint32_t vertices, triangles;
} rl_fast_geometry;

/** @brief Shared preflight for a sealed authored reader and its pixel stage. */
const char *rl_fast_draw_pair(const rl_fast_pair_input *draw, rl_fast_pair *pair);

/** @brief As rl_fast_run, but also move binding 2 to the private consumer. */
const char *rl_fast_compute(const rl_fast_match *match, const rl_fast_inputs *in, rl_fast_token *out,
                            rl_fast_geometry *geometry);
const char *rl_fast_check_command(rl_fast_words record, uint32_t vertices, uint32_t triangles, uint32_t limit);
const char *rl_fast_recheck(const rl_fast_inputs *in, const rl_fast_token *token);

#endif
