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

/** @brief Position-only PS. The input address selects compact Z instead of XY. */
static inline bool rl_orbis_packed_z(const rl_orbis_graphics *ps)
{
    return ps && ps->requirements == RL_ORBIS_PS_POSITION_XY && ps->ps_input_addr == 0x402;
}

static inline bool rl_orbis_sampled_inputs(uint32_t addr)
{
    return (addr & 0x77u) && !(addr & ~0x7F77u) && (!(addr & 0x800u) || (addr & 7u));
}

static inline bool rl_orbis_material_view(const rl_orbis_graphics *ps, const rl_orbis_sample *s)
{
    enum { sample = 1, clamp = 2, load = 4, query = 8, compare = 16 };
    static const unsigned views[] = {
        sample, sample | clamp | load | query | compare, sample | clamp | load,
        sample, 0, sample | clamp | load, 0, 0,
    };
    if (!(ps->requirements & RL_ORBIS_PS_ARITHMETIC) || !rl_orbis_sampled_inputs(ps->ps_input_addr) ||
        s->constant_sampler || s->literal_word3 || s->allow_skipped || s->dimension >= sizeof views / sizeof *views)
        return false;
    bool fetch = s->inline_sampler[0] == UINT32_MAX;
    if ((fetch && (s->query_lod || s->depth_compare || s->lod_clamp)) ||
        (s->query_lod && (s->depth_compare || s->lod_clamp)))
        return false;
    unsigned access = fetch ? load : s->query_lod ? query : s->depth_compare ? compare : sample;
    if (s->lod_clamp)
        access |= clamp;
    if (access & ~views[s->dimension])
        return false;
    if (s->path_id && (s->dimension != 1 || access != sample || (ps->requirements & RL_ORBIS_PS_DISCARD)))
        return false;
    return ps->wave_size == 64 || (ps->wave_size == 32 && s->dimension == 1 &&
           (access == sample || (ps->ps_input_addr == 2 && access == (sample | clamp))));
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
    if (format == 5)
        return mask == 15 && !ps->depth_format && pair->pixel_snapshot_images;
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

/** @brief Internal planning only. Returns a unique checked pixel candidate, never a drawable pair. */
const rl_orbis_graphics *rl_orbis_graphics_plan_checked(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                                        rl_orbis_primitive primitive);

/** @brief Returns NULL on success or a diagnostic in pair->error. */
const char *rl_orbis_graphics_select_draw(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                          rl_orbis_primitive primitive, rl_orbis_graphics_pair *pair);

static inline const char *rl_orbis_graphics_select(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair)
{
    return rl_orbis_graphics_select_draw(program, p, (rl_orbis_primitive)rl_orbis_pm4_reg(p, 0xC242), pair);
}

#endif
