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
    unsigned export16, endpoint16;
} rl_orbis_color_info;

static inline const rl_orbis_color_info *rl_orbis_color_desc(const rl_orbis_color *c)
{
    static const rl_orbis_color_info formats[] = {
        [RL_ORBIS_RGBA8] = { 4, 4, 128, 128, { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB,
            VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB }, true, true, 0, 0 },
        [RL_ORBIS_RGBA32F] = { 16, 16, 64, 64, { VK_FORMAT_R32G32B32A32_SFLOAT }, false, true, 0, 0 },
        [RL_ORBIS_A8] = { 1, 4, 256, 256, { VK_FORMAT_R8G8B8A8_UNORM }, false, false, 0, 0 },
        [RL_ORBIS_R8] = { 1, 1, 256, 256, { VK_FORMAT_R8_UNORM }, false, true, 0, 0 },
        [RL_ORBIS_RG8] = { 2, 2, 256, 128, { VK_FORMAT_R8G8_UNORM }, false, true, 0, 0 },
        [RL_ORBIS_R32F] = { 4, 4, 128, 128, { VK_FORMAT_R32_SFLOAT }, false, true, 0, 0 },
        [RL_ORBIS_RA32F] = { 8, 8, 128, 64, { VK_FORMAT_R32G32_SFLOAT }, false, true, 0, 0 },
        [RL_ORBIS_RG32F] = { 8, 8, 128, 64, { VK_FORMAT_R32G32_SFLOAT }, false, true, 0, 0 },
        [RL_ORBIS_RGBA16F] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_SFLOAT }, false, true, 0, 0 },
        [RL_ORBIS_RGBA16_UNORM] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_UNORM }, false, true, 0, 0 },
        [RL_ORBIS_RGBA16_SNORM] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_SNORM }, false, true, 0, 0 },
        [RL_ORBIS_RGBA16_UINT] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_UINT }, false, true, 0, 0 },
        [RL_ORBIS_RGBA16_SINT] = { 8, 8, 128, 64, { VK_FORMAT_R16G16B16A16_SINT }, false, true, 0, 0 },
        [RL_ORBIS_R16F] = { 2, 2, 256, 128, { VK_FORMAT_R16_SFLOAT }, false, false, 4, 0x3c00 },
        [RL_ORBIS_R16_UNORM] = { 2, 2, 256, 128, { VK_FORMAT_R16_UNORM }, false, false, 5, 0xffff },
        [RL_ORBIS_R16_SNORM] = { 2, 2, 256, 128, { VK_FORMAT_R16_SNORM }, false, false, 6, 0x7fff },
        [RL_ORBIS_R16_UINT] = { 2, 2, 256, 128, { VK_FORMAT_R16_UINT }, false, false, 7, 0xffff },
        [RL_ORBIS_R16_SINT] = { 2, 2, 256, 128, { VK_FORMAT_R16_SINT }, false, false, 8, 0x7fff },
        [RL_ORBIS_RG16F] = { 4, 4, 128, 128, { VK_FORMAT_R16G16_SFLOAT }, false, true, 4, 0x3c00 },
        [RL_ORBIS_RG16_UNORM] = { 4, 4, 128, 128, { VK_FORMAT_R16G16_UNORM }, false, false, 5, 0xffff },
        [RL_ORBIS_RG16_SNORM] = { 4, 4, 128, 128, { VK_FORMAT_R16G16_SNORM }, false, false, 6, 0x7fff },
        [RL_ORBIS_RG16_UINT] = { 4, 4, 128, 128, { VK_FORMAT_R16G16_UINT }, false, true, 7, 0xffff },
        [RL_ORBIS_RG16_SINT] = { 4, 4, 128, 128, { VK_FORMAT_R16G16_SINT }, false, false, 8, 0x7fff },
    };
    return &formats[c->format];
}

#endif
