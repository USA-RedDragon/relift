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

/** @brief Mesa d31140da gfx103.json:150-174, ac_formats.c:452-542,566-625,
 * ac_shader_util.c:879-896 and radv_meta_clear.c:1420-1495. Include the
 * component swap in INFO; write masks remain in shader component order. */
typedef struct rl_orbis_packed_color {
    unsigned info, spi, channels, main_bits, extra_bits;
    rl_orbis_color_info storage;
} rl_orbis_packed_color;

static const rl_orbis_packed_color rl_orbis_packed_views[] = {
    { 0x00104, 4, 1, 0x00000000, 0x0000007f,
      { 1, 1, 256, 256, { VK_FORMAT_R8_SNORM }, false, false, 0, 0 } },
    { 0x70404, 7, 1, 0x00000000, 0x000000ff,
      { 1, 1, 256, 256, { VK_FORMAT_R8_UINT }, false, false, 0, 0 } },
    { 0x70504, 8, 1, 0x00000000, 0x0000007f,
      { 1, 1, 256, 256, { VK_FORMAT_R8_SINT }, false, false, 0, 0 } },
    { 0x00604, 4, 1, 0x00000000, 0x000000ff,
      { 1, 1, 256, 256, { VK_FORMAT_R8_SRGB }, false, false, 0, 0 } },
    { 0x0010c, 4, 2, 0x0000007f, 0x00007f00,
      { 2, 2, 256, 128, { VK_FORMAT_R8G8_SNORM }, false, false, 0, 0 } },
    { 0x7040c, 7, 2, 0x000000ff, 0x0000ff00,
      { 2, 2, 256, 128, { VK_FORMAT_R8G8_UINT }, false, false, 0, 0 } },
    { 0x7050c, 8, 2, 0x0000007f, 0x00007f00,
      { 2, 2, 256, 128, { VK_FORMAT_R8G8_SINT }, false, false, 0, 0 } },
    { 0x0060c, 4, 2, 0x000000ff, 0x0000ff00,
      { 2, 2, 256, 128, { VK_FORMAT_R8G8_SRGB }, false, false, 0, 0 } },
    { 0x00128, 4, 4, 0x007f7f7f, 0x7f000000,
      { 4, 4, 128, 128, { VK_FORMAT_R8G8B8A8_SNORM }, false, false, 0, 0 } },
    { 0x70428, 7, 4, 0x00ffffff, 0xff000000,
      { 4, 4, 128, 128, { VK_FORMAT_R8G8B8A8_UINT }, false, false, 0, 0 } },
    { 0x70528, 8, 4, 0x007f7f7f, 0x7f000000,
      { 4, 4, 128, 128, { VK_FORMAT_R8G8B8A8_SINT }, false, false, 0, 0 } },
    { 0x00928, 4, 4, 0x007f7f7f, 0x7f000000,
      { 4, 4, 128, 128, { VK_FORMAT_B8G8R8A8_SNORM }, false, false, 0, 0 } },
    { 0x70c28, 7, 4, 0x00ffffff, 0xff000000,
      { 4, 4, 128, 128, { VK_FORMAT_B8G8R8A8_UINT }, false, false, 0, 0 } },
    { 0x70d28, 8, 4, 0x007f7f7f, 0x7f000000,
      { 4, 4, 128, 128, { VK_FORMAT_B8G8R8A8_SINT }, false, false, 0, 0 } },
    { 0x00024, 4, 4, 0x3fffffff, 0xc0000000,
      { 4, 4, 128, 128, { VK_FORMAT_A2B10G10R10_UNORM_PACK32 }, false, false, 0, 0 } },
    { 0x70424, 7, 4, 0x3fffffff, 0xc0000000,
      { 4, 4, 128, 128, { VK_FORMAT_A2B10G10R10_UINT_PACK32 }, false, false, 0, 0 } },
    { 0x00824, 4, 4, 0x3fffffff, 0xc0000000,
      { 4, 4, 128, 128, { VK_FORMAT_A2R10G10B10_UNORM_PACK32 }, false, false, 0, 0 } },
    { 0x70c24, 7, 4, 0x3fffffff, 0xc0000000,
      { 4, 4, 128, 128, { VK_FORMAT_A2R10G10B10_UINT_PACK32 }, false, false, 0, 0 } },
    { 0x00718, 4, 3, 0x781e03c0, 0x00000000,
      { 4, 4, 128, 128, { VK_FORMAT_B10G11R11_UFLOAT_PACK32 }, false, false, 0, 0 } },
    { 0x00760, 4, 3, 0x00000000, 0x00000000,
      { 4, 4, 128, 128, { VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 }, false, false, 0, 0 } },
    { 0x00040, 4, 3, 0x0000ffff, 0x00000000,
      { 2, 2, 256, 128, { VK_FORMAT_B5G6R5_UNORM_PACK16 }, false, false, 0, 0 } },
    { 0x01040, 4, 3, 0x0000ffff, 0x00000000,
      { 2, 2, 256, 128, { VK_FORMAT_R5G6B5_UNORM_PACK16 }, false, false, 0, 0 } },
    { 0x00844, 4, 4, 0x00007fff, 0x00008000,
      { 2, 2, 256, 128, { VK_FORMAT_A1R5G5B5_UNORM_PACK16 }, false, false, 0, 0 } },
    { 0x01048, 4, 4, 0x0000fffe, 0x00000001,
      { 2, 2, 256, 128, { VK_FORMAT_R5G5B5A1_UNORM_PACK16 }, false, false, 0, 0 } },
    { 0x01848, 4, 4, 0x0000fffe, 0x00000001,
      { 2, 2, 256, 128, { VK_FORMAT_B5G5R5A1_UNORM_PACK16 }, false, false, 0, 0 } },
    { 0x0104c, 4, 4, 0x0000fff0, 0x0000000f,
      { 2, 2, 256, 128, { VK_FORMAT_R4G4B4A4_UNORM_PACK16 }, false, false, 0, 0 } },
    { 0x0184c, 4, 4, 0x0000fff0, 0x0000000f,
      { 2, 2, 256, 128, { VK_FORMAT_B4G4R4A4_UNORM_PACK16 }, false, false, 0, 0 } },
};

static inline unsigned rl_orbis_packed_index(unsigned info)
{
    for (unsigned i = 0; i < sizeof rl_orbis_packed_views / sizeof *rl_orbis_packed_views; i++)
        if (rl_orbis_packed_views[i].info == info)
            return i;
    return UINT32_MAX;
}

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
    return c->format == RL_ORBIS_PACKED ? &rl_orbis_packed_views[c->packed_index].storage : &formats[c->format];
}

#endif
