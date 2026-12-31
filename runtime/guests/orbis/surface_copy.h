/** @file surface_copy.h
 * @brief Transfer kernels for validated layouts. Callers supply storage;
 * draw may stream one tile at a time or keep a prepared layout per plane. */
#ifndef RELIFT_ORBIS_SURFACE_COPY_H
#define RELIFT_ORBIS_SURFACE_COPY_H

#include "surface_gfx10.h"
#include <string.h>

/** @brief Byte width for decoded, uncompressed GFX10 texture formats.
 * This says nothing about view compatibility or driver format features. */
static inline uint32_t rl_gfx10_texel_bytes(uint32_t format)
{
    return format == 1 ? 1 : (format == 7 || format == 14) ? 2 : format == 71 ? 8 : format == 77 ? 16 : 4;
}

static inline void rl_gfx10_pad(uint32_t cols, uint32_t lines, uint32_t width, uint32_t height,
                                uint32_t *pitch, uint32_t *rows)
{
    *pitch = (cols + width - 1) & ~(width - 1);
    *rows = (lines + height - 1) & ~(height - 1);
}

/** @brief 4KB_S has no inter-tile XOR. Each address within a tile is the
 * union of disjoint column and row bits, including at a draw tail origin. */
typedef struct rl_gfx10_small {
    uint16_t x[64], y[64];
} rl_gfx10_small;

static inline bool rl_gfx10_small_init(rl_gfx10_small *s, uint32_t bytes, uint32_t width, uint32_t height)
{
    uint64_t off;
    for (uint32_t x = 0; x < width; x++) {
        if (!rl_orbis_gfx10_4kb_s_2d_offset(bytes, width, x, 0, &off))
            return false;
        s->x[x] = (uint16_t)off;
    }
    for (uint32_t y = 0; y < height; y++) {
        if (!rl_orbis_gfx10_4kb_s_2d_offset(bytes, width, 0, y, &off))
            return false;
        s->y[y] = (uint16_t)off;
    }
    return true;
}

static inline void rl_gfx10_small_copy(const rl_gfx10_small *s, uint8_t *dst, const uint8_t *src, size_t stride,
                                       uint32_t w, uint32_t h, uint32_t bytes, uint32_t ox, uint32_t oy, bool store)
{
    uint32_t run = 16 / bytes;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t row = s->y[oy + y];
        uint32_t x = 0;
        if (!(ox & (run - 1))) {
            for (; x + run <= w; x += run) {
                size_t linear = y * stride + x * bytes, tiled = row | s->x[ox + x];
                memcpy(dst + (store ? tiled : linear), src + (store ? linear : tiled), 16);
            }
        }
        for (; x < w; x++) {
            size_t linear = y * stride + x * bytes, tiled = row | s->x[ox + x];
            memcpy(dst + (store ? tiled : linear), src + (store ? linear : tiled), bytes);
        }
    }
}

static inline bool rl_gfx10_copy_64kb(const rl_orbis_gfx10_layout *l, uint32_t mode, uint32_t bytes,
                                      uint32_t width, uint32_t height, size_t span, size_t stride,
                                      uint8_t *dst, const uint8_t *src, bool store)
{
    for (uint32_t y = 0; y < height; y += l->height) {
        for (uint32_t x = 0; x < width; x += l->width) {
            uint64_t off;
            if (!rl_orbis_gfx10_address(l, x, y, &off) || off >= span)
                return false;
            uint32_t w = width - x < l->width ? width - x : l->width;
            uint32_t h = height - y < l->height ? height - y : l->height;
            size_t tile = (size_t)off & ~(size_t)65535;
            size_t at = y * stride + x * bytes;
            if (store)
                rl_orbis_gfx10_tile_64kb(l, dst + tile, src + at, stride, w, h, mode, bytes, (uint16_t)off);
            else
                rl_orbis_gfx10_detile_64kb(l, dst + at, stride, src + tile, w, h, mode, bytes, (uint16_t)off);
        }
    }
    return true;
}

#endif
