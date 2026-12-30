/** @file surface_gfx10.h
 * @brief Single-sample base level, slice zero. Pitch and coordinates in
 * elements. External pipe/bank XOR in 256-byte units, not bytes.
 */
#ifndef RELIFT_ORBIS_SURFACE_GFX10_H
#define RELIFT_ORBIS_SURFACE_GFX10_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { RL_ORBIS_4KB_S = 5, RL_ORBIS_64KB_Z_X = 24, RL_ORBIS_64KB_R_X = 27 };

static inline uint32_t rl_orbis_gfx10_tile_rows(uint32_t bytes)
{
    return bytes == 1 ? 256 : bytes >= 8 ? 64 : 128;
}

bool rl_orbis_gfx10_4kb_s_2d_offset(uint32_t bytes, uint32_t pitch_elements, uint32_t x, uint32_t y, uint64_t *offset);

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

/** @brief A transfer's 64 KiB swizzle. Low address bits repeat every 256
 * elements on each axis; the tile number still uses full coordinates. */
typedef struct rl_orbis_gfx10_layout {
    uint16_t x[256], y[256];
    uint32_t pitch, width, height;
} rl_orbis_gfx10_layout;

bool rl_orbis_gfx10_layout_init(rl_orbis_gfx10_layout *layout, uint32_t mode, uint32_t bytes, uint32_t pitch,
                                 uint32_t pipe_bank_xor);
bool rl_orbis_gfx10_address(const rl_orbis_gfx10_layout *layout, uint32_t x, uint32_t y, uint64_t *offset);

/** @brief One R_X RGBA8 block, starting at a tile boundary. Width and height
 * are in pixels (1..128); stride is in bytes. Padding is left untouched. */
void rl_orbis_gfx10_tile_rgba8(const rl_orbis_gfx10_layout *layout, uint8_t *tile, const uint8_t *linear,
                              size_t stride, uint32_t width, uint32_t height);
void rl_orbis_gfx10_detile_rgba8(const rl_orbis_gfx10_layout *layout, uint8_t *linear, size_t stride,
                                const uint8_t *tile, uint32_t width, uint32_t height);
void rl_orbis_gfx10_detile_64kb(const rl_orbis_gfx10_layout *layout, uint8_t *linear, size_t stride,
                                const uint8_t *tile, uint32_t width, uint32_t height, uint32_t mode, uint32_t bytes,
                                uint16_t tile_origin);
void rl_orbis_gfx10_tile_64kb(const rl_orbis_gfx10_layout *layout, uint8_t *tile, const uint8_t *linear,
                              size_t stride, uint32_t width, uint32_t height, uint32_t mode, uint32_t bytes,
                              uint16_t tile_origin);

/** @brief Mesa d31140da gfx10SwizzlePattern.h pattern 25, 16 pipes,
 * 32 bpp pipe-aligned R_X. Slice zero, byte offset in a 512x512 tile. */
static inline unsigned rl_orbis_gfx10_key_offset(unsigned x, unsigned y, unsigned pipe_xor)
{
    unsigned low = ((x >> 3) & 1) | ((y >> 3) & 2) | ((x >> 4) & 4) | ((y >> 3) & 8) |
                   ((x >> 3) & 16) | ((y >> 2) & 32) | ((x >> 2) & 64) | ((y >> 1) & 128);
    unsigned pipe = (((x ^ y) >> 3) & 3) | (((y >> 3) ^ (x >> 4)) & 4) | (((x >> 2) ^ (y >> 3)) & 8);
    return low | (((pipe ^ pipe_xor) & 15) << 8);
}

#endif
