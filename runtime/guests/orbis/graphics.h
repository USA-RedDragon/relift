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

static inline bool rl_orbis_sampled_inputs(uint32_t addr)
{
    return (addr & 0x77u) && !(addr & ~0x7F77u) && (!(addr & 0x800u) || (addr & 7u));
}

static inline bool rl_orbis_scalar_material(const rl_orbis_graphics *ps)
{
    return ps && ps->pixel_load_count && ps->pixel_loads && !ps->depth_format &&
           (ps->requirements & (RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_DISCARD)) == RL_ORBIS_PS_ARITHMETIC &&
           rl_orbis_sampled_inputs(ps->ps_input_addr);
}

static inline bool rl_orbis_center_export(const rl_orbis_graphics_pair *pair)
{
    const rl_orbis_graphics *ps = pair->pixel;
    if (!ps || (!pair->pixel_snapshot_images && !rl_orbis_scalar_material(ps)) || !(ps->requirements & RL_ORBIS_PS_ARITHMETIC) ||
        !rl_orbis_sampled_inputs(ps->ps_input_addr) || ps->depth_format > 1)
        return false;
    uint32_t mask = ps->shader_mask, format = ps->color_format;
    if (!format)
        return ps->depth_format == 1 && !mask;
    if (format == 4 && mask == 15)
        return false;
    while (format) {
        unsigned channels = mask & 15;
        switch (format & 15) {
        case 1: if (channels != 1) return false; break;
        case 4: if (channels != 3 && channels != 15) return false; break;
        case 9: if (channels != 15) return false; break;
        default: return false;
        }
        mask >>= 4;
        format >>= 4;
    }
    return !mask;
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
