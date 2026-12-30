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
    const rl_orbis_indirect *pixel_snapshot_images;
    bool use_param_spv, rectangle_param1, rectangle_offset_one, vrs_start;
    char error[2048];
} rl_orbis_graphics_pair;

/** @brief Optional lookup for an immutable catalog. Free after its last walker exits. */
struct rl_orbis_graphics_index *rl_orbis_graphics_index_new(const rl_orbis_program *program);

void rl_orbis_graphics_reset(void);

/** @brief Validate and select the NGG vec4/vec2 link from proven catalog rows. */
bool rl_orbis_graphics_rectangle_parameters(rl_orbis_graphics_pair *pair);

/** @brief Returns NULL on success or a diagnostic in pair->error. */
const char *rl_orbis_graphics_select_draw(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                          rl_orbis_primitive primitive, rl_orbis_graphics_pair *pair);

static inline const char *rl_orbis_graphics_select(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair)
{
    return rl_orbis_graphics_select_draw(program, p, (rl_orbis_primitive)rl_orbis_pm4_reg(p, 0xC242), pair);
}

#endif
