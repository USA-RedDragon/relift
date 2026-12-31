/** @file plan.h
 * @brief Detached, authored triangles only. No creation, link, guest execution or publication authority.
 */
#ifndef RELIFT_FAST_PS_PLAN_H
#define RELIFT_FAST_PS_PLAN_H

#include "../draw.h"
#include "../draw_input.h"
#include "../graphics.h"

enum { RL_FAST_PS_IMAGES = 4, RL_FAST_PS_WORDS = 128 };

/** @brief Caller-owned, address-stable until retirement. Keep the complete trusted catalog, sealed
 * input set, mappings and decoded draw immutable. The vertex slot is intentionally empty. A flat
 * requirement still needs an independently verified first-provoking PARAM0.x reader.
 */
typedef struct rl_fast_ps_plan {
    const rl_orbis_graphics *row;
    const rl_ps_inputs *inputs;
    rl_orbis_pm4_draw draw;
    uint32_t rsrc1, rsrc2, written, users[32];
    uint32_t enable, address, control, barycentric, parameter, shader_mask, target_mask, db;
    uint32_t abi[2][36], shadow[RL_FAST_PS_WORDS];
    rl_orbis_texture textures[RL_FAST_PS_IMAGES];
    rl_orbis_draw_programs programs;
} rl_fast_ps_plan;

/** @brief Start with a fresh, private GFX10 PM4 object configured for isolated replay. */
const char *rl_fast_ps_build(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                             const rl_orbis_pm4_draw *draw, rl_fast_ps_plan *out);

/** @brief Internal seams for the original translation units, not alternate live selectors. */
const char *rl_fast_ps_choose(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair);
const char *rl_fast_ps_derive(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                              const rl_orbis_pm4_draw *draw, rl_fast_ps_plan *out);

#endif
