/**
 * @file gxcopy.h
 * @brief Synchronous GX memory transfers. The sink owns MEM1 only while handling the command.
 */
#ifndef RELIFT_GC_GXCOPY_H
#define RELIFT_GC_GXCOPY_H

#include "core.h"
#include "gc.h"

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

#endif
