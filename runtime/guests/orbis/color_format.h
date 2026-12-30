/** @file color_format.h
 * @brief Single-sample CB storage, R_X tile dimensions and Vulkan attachment views. */
#ifndef RELIFT_ORBIS_COLOR_FORMAT_H
#define RELIFT_ORBIS_COLOR_FORMAT_H

#include "pm4.h"
#include "vkg_types.h"

typedef struct rl_orbis_color_info {
    unsigned bytes, host_bytes, tile_width, tile_height;
    VkFormat view[4];
    bool dcc, sample;
} rl_orbis_color_info;

static inline const rl_orbis_color_info *rl_orbis_color_desc(const rl_orbis_color *c)
{
    static const rl_orbis_color_info formats[] = {
        [RL_ORBIS_RGBA8] = { 4, 4, 128, 128, { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB,
            VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB }, true, true },
        [RL_ORBIS_RGBA32F] = { 16, 16, 64, 64, { VK_FORMAT_R32G32B32A32_SFLOAT }, false, true },
        [RL_ORBIS_A8] = { 1, 4, 256, 256, { VK_FORMAT_R8G8B8A8_UNORM }, false, false },
        [RL_ORBIS_R8] = { 1, 1, 256, 256, { VK_FORMAT_R8_UNORM }, false, true },
        [RL_ORBIS_RG8] = { 2, 2, 256, 128, { VK_FORMAT_R8G8_UNORM }, false, true },
        [RL_ORBIS_RG16F] = { 4, 4, 128, 128, { VK_FORMAT_R16G16_SFLOAT }, false, true },
        [RL_ORBIS_RG16_UINT] = { 4, 4, 128, 128, { VK_FORMAT_R16G16_UINT }, false, true },
        [RL_ORBIS_R32F] = { 4, 4, 128, 128, { VK_FORMAT_R32_SFLOAT }, false, true },
        [RL_ORBIS_RA32F] = { 8, 8, 128, 64, { VK_FORMAT_R32G32_SFLOAT }, false, true },
        [RL_ORBIS_RG32F] = { 8, 8, 128, 64, { VK_FORMAT_R32G32_SFLOAT }, false, true },
        [RL_ORBIS_RGBA16F] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_SFLOAT }, false, true },
        [RL_ORBIS_RGBA16_UNORM] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_UNORM }, false, true },
        [RL_ORBIS_RGBA16_SNORM] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_SNORM }, false, true },
        [RL_ORBIS_RGBA16_UINT] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_UINT }, false, true },
        [RL_ORBIS_RGBA16_SINT] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_SINT }, false, true },
    };
    return &formats[c->format];
}

#endif
