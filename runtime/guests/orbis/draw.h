/** @file draw.h
 * @brief A pair of build-time vertex and pixel programs and a private texture snapshot.
 */
#ifndef RELIFT_ORBIS_DRAW_H
#define RELIFT_ORBIS_DRAW_H

#include "pm4.h"
#include "ps_inputs.h"
#include "orbis.h"

bool rl_orbis_draw_catalog(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d);

/** @brief Isolated fixture only. Keep program, decoded draw, packet and mappings fixed for the epoch.
 * Start empty, discard on capture failure. Returns private color zero in host format; never publishes.
 */
bool rl_orbis_draw_isolated(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                            const rl_orbis_pm4_draw *d, rl_ps_inputs *inputs, void *color, size_t bytes);

bool rl_orbis_draw_window(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          const rl_orbis_graphics *s, uint32_t *abi, uint32_t *bytes);
bool rl_orbis_draw_global_span(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                               const rl_orbis_vertex_tables *t, const uint32_t *packed, const uint32_t *abi,
                               const uint16_t *indices, uint64_t *address, uint32_t *length);

bool rl_orbis_draw_constants(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                             const rl_orbis_vertex_tables *table, const uint32_t user[4], unsigned users,
                             uint32_t values[64]);

bool rl_orbis_pixel_loads(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          const rl_orbis_graphics *ps, const uint32_t *user, uint32_t flat[128]);

/** @brief Private transfer selector, distinct from RDNA swizzle modes. */
enum { RL_ORBIS_CI_DEPTH_1D = 0x105 };

enum { RL_ORBIS_MAX_MIPS = 16 };

typedef struct rl_orbis_texture {
    rl_orbis_attachment image;
    rl_orbis_attachment extra_mips[RL_ORBIS_MAX_MIPS - 1];
    uint32_t mip_levels;
    uint64_t dcc_base;
    uint8_t extra_x[RL_ORBIS_MAX_MIPS - 1], extra_y[RL_ORBIS_MAX_MIPS - 1];
    bool combined, mag_linear, min_linear, volume, array;
    unsigned clamp_x, clamp_y, clamp_z;
    uint32_t sampled_format, block_format, tail_x, tail_y;
    uint32_t depth, selectors, first_layer;
    bool remap, mip_linear, internal_zero, white_border, transparent_border;
    float min_lod, max_lod, anisotropy;
    bool depth_compare;
    uint32_t depth_compare_op;
    uint64_t face_stride;
    bool line;
} rl_orbis_texture;

typedef struct rl_orbis_draw_programs {
    const uint32_t *vertex, *pixel;
    size_t vertex_bytes, pixel_bytes;
    const struct rlvk_dev *device;
    const uint32_t (*abi)[36];
    const rl_orbis_texture *texture;
    uint32_t raw_bytes;
    uint32_t packed_wave;
    const uint16_t *index_snapshot;
    const void *raw_appendix;
    uint32_t raw_appendix_bytes;
    uint64_t global_address;
    bool rectangle_param1, rectangle_offset_one;
    uint32_t texture_count;
    const uint32_t *fragment_shadow;
    uint32_t texture_version;
    const rl_orbis_attachment *fragment_store;
    uint32_t shadow_words;
    uint32_t ngg_vertices;
    uint8_t logexp_abi;
    bool depth_only;
    bool vertex_trig;
    const rl_orbis_trig_bank *trig;
} rl_orbis_draw_programs;

bool rl_orbis_indirect_sample(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                              const rl_orbis_pm4_draw *d, const rl_orbis_graphics *ps, const uint32_t *user,
                              rl_orbis_texture *texture, uint32_t flat[128], uint32_t *texture_count);

struct rl_orbis_graphics_pair;
bool rl_orbis_pixel_snapshot(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                             const struct rl_orbis_graphics_pair *pair, const uint32_t *user, rl_orbis_texture *texture,
                             uint32_t *flat, uint32_t *texture_count);

enum {
    RL_DRAW_VK12 = 1, RL_DRAW_BARYCENTRIC = 2, RL_DRAW_RTE = 4, RL_DRAW_PRESERVE = 8,
    RL_DRAW_VERTEX_STORES = 16, RL_DRAW_FRAGMENT_STORES = 32, RL_DRAW_RECONVERGENCE = 64,
    RL_DRAW_QUAD_CONTROL = 128, RL_DRAW_FRAGMENT_QUAD = 256,
};
const char *rl_orbis_joined_quad_stop(unsigned available);
const char *rl_orbis_quad_stop(bool control, bool reconvergence, bool fragment);
const char *rl_orbis_ngg_clip_stop(unsigned count, bool feature, uint32_t limit);
void rl_orbis_draw_submit(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords);
void rl_orbis_draw_reset(void);
bool rl_orbis_draw_require(void);
bool rl_orbis_ci_require(void);
uint64_t rl_orbis_gnm_submit(const rl_orbis_program *program, rl_orbis_call *k);
bool rl_orbis_draw_linear_ci(const rl_orbis_draw_programs *pair, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d);
bool rl_orbis_draw_execute(void *programs, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d);

#endif
