/**
 * @file gxcopy.h
 * @brief Synchronous GX memory transfers. The sink owns MEM1 only while handling the command.
 */
#ifndef RELIFT_GC_GXCOPY_H
#define RELIFT_GC_GXCOPY_H

#include "core.h"
#include "gc.h"
#include "rlfl.h"

#include <string.h>

typedef struct gx_memory {
    uint8_t *bytes;
    size_t size;
    rl_wstamp *stamps;
} gx_memory;

/** @brief Store a complete tile row or scanline, excluding any stride padding. */
static inline bool gx_store(gx_memory mem, uint64_t addr, const uint8_t *src, size_t n)
{
    if (!mem.bytes || addr > mem.size || n > mem.size - addr)
        return false;
    memcpy(mem.bytes + addr, src, n);
    if (mem.stamps)
        rl_wstamp_wrote(mem.stamps, RL_GC_MEM1_CACHED + addr, n);
    return true;
}

/** @brief Tightly packed EFB words; top and bottom count extra rows for unclamped taps. */
typedef struct gx_source {
    const uint8_t *words;
    uint32_t width, height, top, bottom;
    const rlfl_copy *copy;
} gx_source;

void gx_efb_rgba(uint32_t word, uint32_t fmt, uint8_t *out);
void gx_texture_copy(gx_memory mem, const gx_source *src);
void gx_display_copy(gx_memory mem, const gx_source *src);
void gx_scanline(const uint8_t *src, uint8_t *out, unsigned width);

#endif
