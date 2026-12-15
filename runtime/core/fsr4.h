/** @file fsr4.h
 * @brief Private 64-bit ABI for the Vulkan upscaler in AMD FSR SDK 2.4 (ffx_api.h, ffx_api_vk.h, ffx_upscale.h).
 */
#ifndef RELIFT_CORE_FSR4_H
#define RELIFT_CORE_FSR4_H
#include "vendorup.h"

typedef struct f4_header {
    uint64_t type;
    struct f4_header *next;
} f4_header;

typedef struct f4_device {
    uint64_t device, gpu;
    void *gdpa;
} f4_device;

typedef struct f4_versions {
    f4_header header;
    uint64_t effect;
    f4_device *device;
    uint64_t *count, *ids;
    const char **names;
} f4_versions;

typedef struct f4_provider {
    f4_header header;
    uint64_t id;
    const char *name;
} f4_provider;

typedef struct f4_override {
    f4_header header;
    uint64_t id;
} f4_override;

typedef struct f4_init {
    f4_header header;
    uint32_t flags, max_render[2], max_output[2];
    void *message;
} f4_init;

typedef struct f4_image {
    uint64_t image;
    uint32_t type, format, width, height, depth, mips, flags, usage, state;
} f4_image;

typedef struct f4_frame {
    f4_header header;
    uint64_t cmd;
    f4_image color, depth, motion, exposure, reactive, transparency, output;
    float jitter[2], scale[2];
    uint32_t render[2], upscale[2];
    bool sharpen;
    float sharpness, delta_ms, pre_exposure;
    bool reset;
    float near_plane, far_plane, fov, meters;
    uint32_t flags;
} f4_frame;

typedef struct f4_api {
    uint32_t (*create)(void **, f4_header *, const void *);
    uint32_t (*destroy)(void **, const void *);
    uint32_t (*query)(void **, f4_header *);
    uint32_t (*dispatch)(void **, const f4_header *);
} f4_api;

f4_api rl_fsr4_api(void);
bool rl_fsr4_provider(const rl_post_device *device, const f4_api *api, uint64_t *id, char *why, size_t size);
rl_vendor_result rl_fsr4_record(rl_vendor *v, const f4_api *api, uint64_t cmd, const rl_upscale_inputs *in,
                                char *why, size_t size);
#endif
