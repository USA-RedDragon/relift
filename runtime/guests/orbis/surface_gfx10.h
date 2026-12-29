/** @file surface_gfx10.h
 * @brief Single-sample base level, slice zero. Pitch and coordinates in
 * elements. External pipe/bank XOR in 256-byte units, not bytes.
 */
#ifndef RELIFT_ORBIS_SURFACE_GFX10_H
#define RELIFT_ORBIS_SURFACE_GFX10_H

#include <stdbool.h>
#include <stdint.h>

enum { RL_ORBIS_64KB_Z_X = 24, RL_ORBIS_64KB_R_X = 27 };

/** @brief Mesa 8e87a503e gfx10addrlib.cpp HwlComputeDccInfo and GetMetaBlkSize:
 * Navi1x 16 pipes, 256-byte interleave, 1x 32bpp R_X, 4 KiB per 512x512. */
static inline uint32_t rl_orbis_gfx10_dcc_bytes(uint32_t width, uint32_t height)
{
    if (!width || !height || width > 16384 || height > 16384)
        return 0;
    return ((width + 511) / 512) * ((height + 511) / 512) * 4096;
}

bool rl_orbis_gfx10_offset(uint32_t mode, uint32_t bytes, uint32_t pitch, uint32_t x, uint32_t y,
                            uint32_t pipe_bank_xor, uint64_t *offset);

#endif
