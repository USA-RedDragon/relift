/** @file pix1_sink.h
 * @brief One isolated, single-sample linear RGBA8 or RGBA16F result. No live admission. */
#ifndef RELIFT_ORBIS_PIX1_SINK_H
#define RELIFT_ORBIS_PIX1_SINK_H

#include "ps_draw_owner.h"
#include "ps_refill_colors.h"
#include <stdatomic.h>

typedef struct rl_pix1_sink rl_pix1_sink;

/** @brief Enter unlocked, with a null handle, stable player modes, managed
 * writers and no external borrowers. Supply a prior rl_ps_draw_own_locked
 * observation with one exact padded target on an already mapped delta view.
 * Returns a private tight seed into caller storage; no lock survives return.
 * The isolated caller owns queue order and the disjoint private buffers. */
const char *rl_pix1_sink_begin(rl_pix1_sink **out, rl_ps_ownership mode, const rl_ps_draw_owner *owner,
                               const rl_ps_colors *set, unsigned samples, uint8_t *seed, size_t bytes);

/** @brief Consume once, including on abandonment. Pass clean only after a
 * completed fence, invalidation and fault review. Sticky cancellation and
 * device loss are sampled at the locked commit decision, not after stores. */
const char *rl_pix1_sink_finish(rl_pix1_sink **handle, bool clean, const atomic_bool *cancelled,
                                const uint8_t *pixels, size_t bytes);

#endif
