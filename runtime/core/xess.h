/** @file xess.h
 * @brief Private 64-bit ABI for Intel XeSS-SR (inc/xess/xess_vk.h, 8-byte packing).
 */
#ifndef RELIFT_CORE_XESS_H
#define RELIFT_CORE_XESS_H
#include "vendorup.h"

typedef struct xe_image {
    uint64_t view, image;
    rlvk_image_subresource_range range;
    int32_t format;
    uint32_t width, height;
} xe_image;

typedef struct xe_xy { uint32_t x, y; } xe_xy;
typedef struct xe_frame {
    xe_image color, velocity, depth, exposure, mask, output;
    float jx, jy, exposure_scale;
    uint32_t reset, width, height;
    xe_xy color_base, velocity_base, depth_base, mask_base, reserved, output_base;
} xe_frame;

typedef struct xe_init {
    uint32_t width, height, quality, flags, creation_node, visible_node;
    uint64_t buffer_heap, buffer_offset, texture_heap, texture_offset, cache;
} xe_init;

typedef struct xe_api {
    int (*create)(uint64_t, uint64_t, uint64_t, void **);
    int (*destroy)(void *);
    int (*init)(void *, const xe_init *);
    int (*execute)(void *, uint64_t, const xe_frame *);
    int (*velocity)(void *, float, float);
    int (*exposure)(void *, float);
} xe_api;

xe_api rl_xess_api(void);
rl_vendor_result rl_xess_record(rl_vendor *v, const xe_api *api, uint64_t cmd, const rl_upscale_inputs *in,
                                char *why, size_t size);
#endif
