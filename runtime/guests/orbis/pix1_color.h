/** @file pix1_color.h
 * @brief Exact CB_COLOR0_INFO profiles, independent of the packed FP16 export. */
#ifndef RL_ORBIS_PIX1_COLOR_H
#define RL_ORBIS_PIX1_COLOR_H

#include "color_format.h"

static inline uint32_t pix1_color_info(const rl_orbis_color *c)
{
    static const uint32_t info[] = {
        [RL_ORBIS_RGBA8] = 0x8028,
        [RL_ORBIS_RGBA16F] = (7 << 8) | (12 << 2),
    };
    unsigned index = c->format;
    return index < sizeof info / sizeof *info ? info[index] : 0;
}

static inline const char *pix1_linear_color(const rl_orbis_color *c)
{
    if (!pix1_color_info(c))
        return "PIX1 backing format";
    const rl_orbis_attachment *a = &c->image;
    if (a->mode || a->pipe_bank_xor)
        return "PIX1 tiled target";
    if (c->dcc_base || c->dcc_bytes)
        return "PIX1 compressed target";
    if (c->write_mask != 15 || c->swap_rb || c->srgb || c->blend || c->extra_layers ||
        a->bytes_per_pixel != rl_orbis_color_desc(c)->bytes)
        return c->format == RL_ORBIS_RGBA8 ? "PIX1 linear RGBA8" : "PIX1 linear RGBA16F";
    return NULL;
}

static inline bool pix1_color_extent(const rl_orbis_attachment *a)
{
    return a->width && a->width <= 16384 && a->height && a->height <= 16384 &&
           a->pitch == ((a->bytes_per_pixel * a->width + 255) & ~255u) && a->storage_rows == a->height;
}

#endif
