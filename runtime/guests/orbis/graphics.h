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

static inline bool rl_orbis_center_export(const rl_orbis_graphics_pair *pair)
{
    const rl_orbis_graphics *ps = pair->pixel;
    if (!ps || !pair->pixel_snapshot_images || !(ps->requirements & RL_ORBIS_PS_ARITHMETIC) ||
        ps->ps_input_addr != 2 || ps->depth_format)
        return false;
    unsigned mask = ps->shader_mask;
    switch (ps->color_format) {
    case 1: return mask == 1;
    case 4: return mask == 3;
    case 9: return mask == 15;
    case 0x14: return mask == 0x13 || mask == 0x1F;
    case 0x44: return mask == 0x33 || mask == 0x3F || mask == 0xF3 || mask == 0xFF;
    default: return false;
    }
}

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
