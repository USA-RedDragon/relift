/** @file fast_unit_pixel.h
 * @brief Detached compatibility only. No draw, ownership or installation. */
#ifndef RL_ORBIS_FAST_UNIT_PIXEL_H
#define RL_ORBIS_FAST_UNIT_PIXEL_H

#include "fast_pair.h"

/** @brief The owner supplies a unique immutable identity for one executed
 * draw and both independently resolved stage generations. Never reuse its
 * storage while observations survive. This module cannot issue or renew it. */
struct rl_fast_unit_event_token;

/** @brief From one checked factor-one PlainRecord or ManyRecord. Candidate
 * includes the exact reader, key, extension and capacities of both workers.
 * Copy the sealed controls in order; unused slots must be zero. */
typedef struct {
    const struct rl_fast_unit_event_token *event;
    const rl_fast_candidate *candidate;
    uint32_t count, controls[32];
    bool packed, provoking_last;
} rl_fast_unit_pixel_link;

/** @brief Independent ordinary PixelBinding and checked reachable reads.
 * One four-bit mask per attribute, least significant first. Never infer
 * reads from exports or assume that absent row metadata means no reads. */
typedef struct {
    const struct rl_fast_unit_event_token *event;
    const rl_fast_ps_pin *pin;
    uint32_t channels[4], flat;
} rl_fast_unit_pixel_reads;

/** @brief NULL for a matching layout and restricted raster, otherwise the
 * first refusal. Supply a complete witnessed catalog snapshot by value, not
 * a point match. Borrow only frozen, validated compiler outputs and readable
 * spans. No worker selection, device enablement, lease or publication proof. */
const char *rl_fast_unit_pixel(rl_fast_unit_pixel_link link, rl_fast_unit_pixel_reads reads,
                               const struct rl_fast_unit_event_token *event, rl_fast_pair_input draw);

#endif
