/** @file ps_refill_colors.h
 * @brief Private linear colors for an isolated refill fixture, not a live draw. */
#ifndef RELIFT_ORBIS_PS_REFILL_COLORS_H
#define RELIFT_ORBIS_PS_REFILL_COLORS_H

#include "ps_refill.h"
#include "color_set.h"

typedef struct rl_ps_colors {
    rl_orbis_color colors[8];
    unsigned count;
    uint32_t format, shader_mask;
    bool depth;
} rl_ps_colors;

/** @brief Begin freezes dense export slots and records versions only. The initial
 * attempt probes for requests. Only REPEAT or RESTART exposes tight seeded pixels,
 * mutable until the next fenced step. COMPLETE packs these bytes before returning;
 * use commit only for a repeated draw. End the owner epoch on every exit. */
const char *rl_ps_refill_targets(rl_ps_refill *r, rl_ps_ownership ownership, const rl_ps_site *sites,
                                 unsigned count, const rl_ps_colors *set);
uint8_t *rl_ps_refill_pixels(const rl_ps_refill *r, unsigned slot);

#endif
