/** @file draw_checked.h
 * @brief One private, non-publishing Vulkan attempt for an authored scalar pixel program.
 */
#ifndef RL_ORBIS_DRAW_CHECKED_H
#define RL_ORBIS_DRAW_CHECKED_H

#include "draw.h"

/** @brief Trusted validated modules only: vertex index triangle, checked v1 one-site PS,
 * no guest memory window, interpolants, tables or extra resources. Full viewport and scissor.
 * Device dispatch must outlive retirement. Neither status word may be preseeded.
 */
typedef struct rl_checked_plan {
    const struct rlvk_dev *device;
    const uint32_t *vertex, *pixel;
    size_t vertex_bytes, pixel_bytes;
    uint32_t width, height, abi[2][36];
} rl_checked_plan;

typedef struct rl_checked_result {
    uint32_t vertex_status, pixel_status, request[12];
} rl_checked_result;

const char *rl_orbis_checked_draw_features(unsigned features, bool int64);

/** @brief Call without VM or queue locks. All ranges disjoint, immutable inputs.
 * Exactly 12 zero request words, 33 view words and tight RGBA8 pixels. A NULL return
 * delivers private results only. Discard the pixels on any request or nonzero status.
 * On failure neither output is changed.
 */
const char *rl_orbis_draw_checked(const rl_checked_plan *plan, const uint32_t *request, size_t request_words,
                                  const uint32_t *view, size_t view_words, const void *seed, void *pixels,
                                  size_t bytes, rl_checked_result *result);

#endif
