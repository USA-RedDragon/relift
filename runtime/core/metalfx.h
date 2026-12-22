/**
 * @file metalfx.h
 * @brief The Apple host's MetalFX scaler on a MoltenVK device. Private to the picture pipeline.
 */
#ifndef RELIFT_CORE_METALFX_H
#define RELIFT_CORE_METALFX_H

#include <relift/upscale.h>

#ifdef RL_HAS_METALFX
/** @brief VkExportMetalObjectCreateInfoEXT for a queue, image or event. */
typedef struct rl_metal_export {
    int32_t type;
    const void *next;
    uint32_t object;
} rl_metal_export;

#define RL_METAL_QUEUE_EXPORT ((rl_metal_export){ 1000311000, NULL, 2 })

typedef struct rl_metalfx rl_metalfx;

bool rl_metalfx_available(bool temporal, char *why, size_t size);

/** @brief A private Metal queue on the device of the Vulkan queue, or NULL when unavailable. */
rl_metalfx *rl_metalfx_new(const rl_post_device *device, bool buffers, bool temporal);
/** @brief False leaves the command buffer untouched; the caller then records its ordinary spatial pass. */
bool rl_metalfx_scale(rl_metalfx *fx, uint64_t cmd, const rl_upscale_inputs *in, uint32_t slot);
/** @brief Release one batch after its fence signals or after it is discarded. */
void rl_metalfx_retire_slot(rl_metalfx *fx, uint32_t slot);
/** @brief Release the scaler on an idle device. */
void rl_metalfx_free(rl_metalfx *fx);
#endif
#endif
