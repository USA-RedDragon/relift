/** @file draw.h
 * @brief A pair of build-time vertex and pixel programs and a private texture snapshot.
 */
#ifndef RELIFT_ORBIS_DRAW_H
#define RELIFT_ORBIS_DRAW_H

#include "pm4.h"
#include "orbis.h"

bool rl_orbis_draw_catalog(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d);

typedef struct rl_orbis_texture {
    rl_orbis_attachment image;
    bool combined, linear, volume;
    unsigned clamp_x, clamp_y, clamp_z;
    uint32_t sampled_format, block_format, tail_x, tail_y;
    uint32_t depth, selectors;
    bool remap, mip_linear, internal_zero;
    float min_lod, max_lod;
} rl_orbis_texture;

typedef struct rl_orbis_draw_programs {
    const uint32_t *vertex, *pixel;
    size_t vertex_bytes, pixel_bytes;
    const struct rlvk_dev *device;
    const uint32_t (*abi)[36];
    const rl_orbis_texture *texture;
    uint32_t raw_bytes;
} rl_orbis_draw_programs;

const char *rl_orbis_quad_stop(bool control, bool reconvergence, bool fragment);
bool rl_orbis_draw_require(void);
bool rl_orbis_draw_execute(void *programs, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d);

#endif
