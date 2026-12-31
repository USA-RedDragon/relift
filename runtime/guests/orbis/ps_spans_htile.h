/** @file ps_spans_htile.h
 * @brief Shared draw conversion on validated, tight D32 and optional S8. */
#ifndef RELIFT_ORBIS_PS_SPANS_HTILE_H
#define RELIFT_ORBIS_PS_SPANS_HTILE_H

#include "pm4.h"

typedef struct rl_htile_aspect {
    const uint8_t *before;
    uint8_t *after;
    uint32_t clear;
} rl_htile_aspect;

const char *rl_htile_layout(const rl_orbis_depth *z, const rl_orbis_color *colors, unsigned count);
bool rl_ps_load_htile(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_depth *z,
                      const uint8_t *keys, uint8_t *depth, uint8_t *stencil);
void rl_htile_update(const rl_orbis_depth *z, uint8_t *keys, rl_htile_aspect depth, rl_htile_aspect stencil);

#endif
