/**
 * @file gxcopy.h
 * @brief Synchronous GX memory transfers. The sink owns MEM1 only while handling the command.
 */
#ifndef RELIFT_GC_GXCOPY_H
#define RELIFT_GC_GXCOPY_H

#include "core.h"
#include "gc.h"
#include "rlfl.h"

#include <stdlib.h>
#include <string.h>

/* All rows of one transfer have the same width and stride. Keep only the
 * bytes actually produced, not guest padding or the full address span. */
typedef struct gx_rows {
    uint8_t *data;
    size_t width, used, capacity;
    bool failed;
} gx_rows;

typedef struct gx_memory {
    uint8_t *bytes;
    size_t size;
    rl_wstamp *stamps;
    uint8_t *mem2; /* Wii MEM2 at physical RL_GC_MEM2_PHYS, written synchronously (no stamps); NULL on a GameCube. */
    size_t mem2_size;
    gx_rows *stage;
} gx_memory;

/** @brief The bytes of physical range [addr, addr + n) in MEM1 or MEM2, or NULL when it is in neither. */
static inline uint8_t *gx_ram(gx_memory mem, uint64_t addr, size_t n)
{
    if (mem.bytes && addr <= mem.size && n <= mem.size - addr)
        return mem.bytes + addr;
    if (mem.mem2 && addr >= RL_GC_MEM2_PHYS && addr - RL_GC_MEM2_PHYS <= mem.mem2_size &&
        n <= mem.mem2_size - (addr - RL_GC_MEM2_PHYS))
        return mem.mem2 + (addr - RL_GC_MEM2_PHYS);
    return NULL;
}

/** @brief Store a complete tile row or scanline, excluding any stride padding. */
static inline bool gx_store(gx_memory mem, uint64_t addr, const uint8_t *src, size_t n)
{
    uint8_t *dst = gx_ram(mem, addr, n);
    if (!dst)
        return false;
    if (mem.stage) {
        gx_rows *s = mem.stage;
        if (n > s->capacity - s->used) {
            size_t cap = (s->used + n) * 2;
            uint8_t *data = realloc(s->data, cap);
            if (!data) {
                s->failed = true;
                return false;
            }
            s->data = data;
            s->capacity = cap;
        }
        memcpy(s->data + s->used, src, n);
        s->width = n;
        s->used += n;
        return true;
    }
    memcpy(dst, src, n);
    if (mem.stamps && dst == mem.bytes + addr)
        rl_wstamp_wrote(mem.stamps, RL_GC_MEM1_CACHED + addr, n);
    return true;
}

/** @brief Tightly packed EFB words; top and bottom count extra rows for unclamped taps. */
typedef struct gx_source {
    const uint8_t *words;
    uint32_t width, height, top, bottom;
    const rlfl_copy *copy;
} gx_source;

/** @brief The EFB colour word w of pixel format fmt as R, G, B, A (Dolphin's
 * software renderer, the oracle: SWEfbInterface.cpp:147-172): RGBA6_Z24 (1)
 * widens six bits by (v << 2) | (v >> 4); RGB565 and RGB8 have opaque alpha.
 */
static inline void gx_efb_rgba(uint32_t w, uint32_t fmt, uint8_t *out)
{
    if (fmt == 1) {
        for (int k = 0; k < 4; k++) {
            uint32_t v = (w >> (18 - 6 * k)) & 63;
            out[k] = (uint8_t)(v << 2 | v >> 4);
        }
    } else if (fmt == 2) {
        uint32_t r = (w >> 11) & 31, g = (w >> 5) & 63, b = w & 31;
        out[0] = (uint8_t)(r << 3 | r >> 2);
        out[1] = (uint8_t)(g << 2 | g >> 4);
        out[2] = (uint8_t)(b << 3 | b >> 2);
        out[3] = 255;
    } else {
        out[0] = (uint8_t)(w >> 16);
        out[1] = (uint8_t)(w >> 8);
        out[2] = (uint8_t)w;
        out[3] = 255;
    }
}

void gx_filter_row(const gx_source *src, unsigned y, uint8_t (*rgba)[4]);
void gx_texture_copy(gx_memory mem, const gx_source *src);
void gx_display_copy(gx_memory mem, const gx_source *src);
void gx_scanline(const uint8_t *src, uint8_t *out, unsigned width);

#endif