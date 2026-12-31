/** @file ps_spans.h
 * @brief One private output transaction for an isolated, color-only fixture. */
#ifndef RELIFT_ORBIS_PS_SPANS_H
#define RELIFT_ORBIS_PS_SPANS_H

#include "ps_refill_colors.h"
#include <stdatomic.h>

typedef struct rl_ps_spans rl_ps_spans;

/** @brief Pass a null handle before loading the targets. Keep the handle private
 * to one owner with stable observer settings. No live input or queue proof.
 * Collect each dense slot once in any order, after the final fence, using tight
 * guest-format bytes with all masks and A8 contraction already applied. No
 * caller buffers are retained. Commit consumes the attempt even on failure;
 * cancellation is sampled at the final locked decision. Free on every exit. */
const char *rl_ps_spans_begin(rl_ps_spans **out, rl_ps_ownership ownership, const rl_ps_colors *set);
/** @brief Copy the resolved, tight RGBA8 seed of a DCC slot for each attempt
 * before its final collection. No live guest access or retained caller pointer. */
bool rl_ps_spans_seed(const rl_ps_spans *s, unsigned slot, uint8_t *pixels, size_t bytes);
const char *rl_ps_spans_collect(rl_ps_spans *s, unsigned slot, const uint8_t *pixels, size_t bytes);
const char *rl_ps_spans_commit(rl_ps_spans *s, const atomic_bool *cancelled);
void rl_ps_spans_free(rl_ps_spans *s);

#endif
