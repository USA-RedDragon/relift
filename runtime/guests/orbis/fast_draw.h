/** @file fast_draw.h
 * @brief Detached authored FAST draw. No catalog fallback or guest publication. */
#ifndef RL_ORBIS_FAST_DRAW_H
#define RL_ORBIS_FAST_DRAW_H

#include "fast_pair.h"
#include "fast_run.h"

/** @brief Both provenance flags refer only to sealed fixture data. No live
 * caller can assert either. Borrow exactly width * height * 4 private bytes
 * (tight, single-layer RGBA8 UNORM) for the duration of the transaction. */
typedef struct {
    const uint8_t *seed;
    size_t bytes;
    bool authored_group, authored_vectors;
} rl_fast_target;

typedef struct {
    uint8_t *pixels;
    size_t bytes;
} rl_fast_pixels;

/** @brief Register compute and draw before creating the device. As for
 * rl_fast_run, require immutable pins and external exclusion throughout.
 * Pass an empty private result. On success free pixels after use, e.g.
 * rl_ps_spans_collect(spans, 0, result.pixels, result.bytes). The owner
 * must still revalidate before publishing. Failure leaves no pixel result. */
const char *rl_fast_draw(const rl_fast_pair_input *draw, const rl_fast_inputs *in,
                         const rl_fast_target *target, rl_fast_pixels *out);

#endif
