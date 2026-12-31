/** @file ps_spans.h
 * @brief One private output transaction for an isolated fixture. */
#ifndef RELIFT_ORBIS_PS_SPANS_H
#define RELIFT_ORBIS_PS_SPANS_H

#include "ps_refill_colors.h"
#include "ps_draw_owner.h"
#include <stdatomic.h>

typedef struct rl_ps_spans rl_ps_spans;

enum { RL_PS_SPANS_DEPTH = 8, RL_PS_SPANS_STENCIL };

/** @brief Pass a null handle before loading the targets. Keep the handle private
 * to one owner with stable observer settings. No live input or queue proof.
 * Collect each dense slot once in any order, after the final fence, using tight
 * guest-format bytes with all masks and A8 contraction already applied. No
 * caller buffers are retained. Commit consumes the attempt even on failure;
 * cancellation is sampled at the final locked decision. Free on every exit. */
const char *rl_ps_spans_begin(rl_ps_spans **out, rl_ps_ownership ownership, const rl_ps_colors *set);
/** @brief Pass the decoded depth attachment iff set->depth. Tested aspects
 * join the snapshot even when read-only. Collect only write-enabled aspects,
 * as tight D16_UNORM or D32_SFLOAT and separate S8_UINT transfer bytes. */
const char *rl_ps_spans_begin_depth(rl_ps_spans **out, rl_ps_ownership ownership, const rl_ps_colors *set,
                                    const rl_orbis_depth *z);
/** @brief For HTILE pass the decoded draw, including the GFX10 context with
 * written clear registers. No pointer retained. Key errors borrow p->error. */
const char *rl_ps_spans_begin_htile(rl_ps_spans **out, rl_ps_ownership ownership, const rl_ps_colors *set,
                                    const rl_orbis_depth *z, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k);
/** @brief Copy a tight DCC (resolved RGBA8), depth or stencil seed before
 * final collection. No live guest access or retained caller pointer. */
bool rl_ps_spans_seed(const rl_ps_spans *s, unsigned slot, uint8_t *pixels, size_t bytes);
const char *rl_ps_spans_collect(rl_ps_spans *s, unsigned slot, const uint8_t *pixels, size_t bytes);
const char *rl_ps_spans_commit(rl_ps_spans *s, const atomic_bool *cancelled);
/** @brief Final sink for rl_ps_submit_publish only. Each written plane needs
 * target coverage; each read-only plane needs input coverage. Capture after
 * the owner witnesses, including on restart. Caller holds the versions lock. */
const char *rl_ps_spans_publish_locked(void *arg, const rl_ps_draw_owner *owner, const atomic_bool *cancelled);
void rl_ps_spans_free(rl_ps_spans *s);

#endif
