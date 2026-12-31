/** @file fast_publish.h
 * @brief One isolated authored geometry transaction. No guest draw admission. */
#ifndef RL_ORBIS_FAST_PUBLISH_H
#define RL_ORBIS_FAST_PUBLISH_H

#include "fast_draw.h"
#include "pix1_sink.h"

typedef struct {
    rl_ps_ownership mode;
    const rl_ps_draw_owner *owner;
    rl_ps_colors set;
    bool authored_group, authored_vectors;
} rl_fast_output;

/** @brief Call unlocked, once, with immutable same-draw pins and sticky cancel.
 * The isolated fixture holds external exclusion and queue order from before
 * rl_ps_draw_own_locked (all exact inputs plus one padded output) through
 * retirement. VM sections for seed, inputs and commit are disjoint from queue
 * submission and GPU waits. Discard the observation even on failure. NULL
 * means committed. Neither launch fact may be inferred for a real draw. */
const char *rl_fast_publish(const rl_fast_pair_input *draw, const rl_fast_inputs *in, const rl_fast_output *out);

#endif
