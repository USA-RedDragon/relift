/** @file graphics.h
 * @brief Immutable build-time shader selection for a GFX10 draw.
 */
#ifndef RELIFT_ORBIS_GRAPHICS_H
#define RELIFT_ORBIS_GRAPHICS_H

#include "orbis.h"
#include "pm4.h"

typedef struct rl_orbis_graphics_pair {
    const rl_orbis_graphics *vertex, *pixel;
    const rl_orbis_graphics *diagnostic_vertex, *diagnostic_pixel;
    bool use_param_spv;
    char error[2048];
} rl_orbis_graphics_pair;

/** @brief Returns NULL on success or a diagnostic in pair->error. */
const char *rl_orbis_graphics_select(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair);

#endif
