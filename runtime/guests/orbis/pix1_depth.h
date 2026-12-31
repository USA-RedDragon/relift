/** @file pix1_depth.h
 * @brief Isolated linear Z, late ALWAYS test and unconditional write enable. */
#ifndef RL_ORBIS_PIX1_DEPTH_H
#define RL_ORBIS_PIX1_DEPTH_H

#include "pix1_color.h"

static inline const char *pix1_depth_shape(const rl_orbis_depth *z, const rl_orbis_attachment *color)
{
    const rl_orbis_attachment *a = &z->image;
    if (z->stencil_test || z->stencil_write || z->stencil.address || z->stencil.pitch)
        return "PIX1 depth stencil";
    if (z->htile.address || z->htile.pitch || z->htile_zs || z->htile_tc)
        return "PIX1 depth metadata";
    if (a->mode || a->pipe_bank_xor)
        return "PIX1 tiled depth";
    if (!z->test || !z->write)
        return "PIX1 depth write";
    if (z->compare != 7 || z->bounds)
        return "PIX1 depth compare";
    if (z->extra_layers || z->zrange_precision || !a->address || (a->address & 255) ||
        a->bytes_per_pixel != 4 || !pix1_color_extent(a) || a->width != color->width || a->height != color->height ||
        a->address > (UINT64_C(1) << 48) - (uint64_t)a->pitch * a->height)
        return "PIX1 depth extent";
    return NULL;
}

#endif
