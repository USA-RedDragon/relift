#ifndef RELIFT_ORBIS_DRAW_SAMPLER_H
#define RELIFT_ORBIS_DRAW_SAMPLER_H

#include "draw.h"
#include "vkg_types.h"

static inline VkSamplerCreateInfo draw_sampler_info(const rl_orbis_texture *sample)
{
    /** @brief Mesa radv_sampler.c radv_tex_wrap: SQ_TEX_WRAP, MIRROR and CLAMP_LAST_TEXEL. */
    static const VkSamplerAddressMode modes[] = { VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        [6] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER };
    return (VkSamplerCreateInfo){ .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = sample->mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = sample->min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = sample->mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .minLod = sample->min_lod, .maxLod = sample->max_lod,
        .compareEnable = sample->depth_compare, .compareOp = (VkCompareOp)sample->depth_compare_op,
        .anisotropyEnable = sample->anisotropy > 1, .maxAnisotropy = sample->anisotropy,
        .borderColor = sample->transparent_border ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK :
                       sample->white_border ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .addressModeU = modes[sample->clamp_x], .addressModeV = modes[sample->clamp_y],
        .addressModeW = sample->volume ? modes[sample->clamp_z] : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
}

#endif
