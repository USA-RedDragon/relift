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

static inline uint32_t rl_orbis_gfx10_4kb_s_rows(uint32_t bytes)
{
    return bytes == 1 ? 64 : bytes <= 4 ? 32 : 16;
}

bool rl_orbis_gfx10_4kb_s_2d_offset(uint32_t bytes, uint32_t pitch_elements, uint32_t x, uint32_t y, uint64_t *offset);

/** @brief Mesa d31140da gfx10addrlib.cpp:405-433,1386-1391 and addrlib2.cpp:30.
 * Each 4 KiB metadata page covers 64 by 64 compression blocks of 256 bytes. */
static inline uint32_t rl_orbis_gfx10_color_keys(uint32_t width, uint32_t height, uint32_t bytes)
{
    if (!width || !height || width > 16384 || height > 16384 || !bytes || bytes > 16 || (bytes & (bytes - 1)))
        return 0;
    uint32_t h = rl_orbis_gfx10_tile_rows(bytes) * 4, w = 1048576 / h / bytes;
    return ((width + w - 1) / w) * ((height + h - 1) / h) * 4096;
}

/** @brief Mesa 8e87a503e gfx10addrlib.cpp HwlComputeDccInfo and GetMetaBlkSize:
 * Navi1x 16 pipes, 256-byte interleave, 1x 32bpp R_X, 4 KiB per 512x512. */
static inline uint32_t rl_orbis_gfx10_dcc_bytes(uint32_t width, uint32_t height)
{
    return rl_orbis_gfx10_color_keys(width, height, 4);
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

/** @brief Mesa d31140da gfx10SwizzlePattern.h:5859-5863, patterns 23-27.
 * Slice zero. The low byte selects eight consecutive bits from
 * X2 Y2 X3 Y4 X6 Y6 X7 Y7 X8 Y8 X9 Y9. The pipe bits are common. */
static inline unsigned rl_orbis_gfx10_color_key(unsigned x, unsigned y, unsigned pipe_xor, unsigned bytes)
{
    unsigned bits = ((x >> 2) & 1) | ((y >> 1) & 2) | ((x >> 1) & 4) | ((y >> 1) & 8) |
                    ((x >> 2) & 16) | ((y >> 1) & 32) | ((x >> 1) & 64) | (y & 128) |
                    (x & 256) | ((y << 1) & 512) | ((x << 1) & 1024) | ((y << 2) & 2048);
    unsigned low = ((bits * bytes) >> 4) & 255;
    unsigned pipe = (((x ^ y) >> 3) & 3) | (((y >> 3) ^ (x >> 4)) & 4) | (((x >> 2) ^ (y >> 3)) & 8);
    return low | (((pipe ^ pipe_xor) & 15) << 8);
}

static inline unsigned rl_orbis_gfx10_key_offset(unsigned x, unsigned y, unsigned pipe_xor)
{
    return rl_orbis_gfx10_color_key(x, y, pipe_xor, 4);
}

/** @brief Decoded thin view, not an authorization to read a T#. The owner
 * checks type, samples, selectors and controls. Separate R_X base from XOR.
 * Set mip for any nonzero base/last/max level or a tail origin. */
typedef struct rl_orbis_gfx10_view {
    uint64_t address;
    uint32_t format, width, height, mode, pipe_bank_xor;
    bool mip, array, volume, dcc, htile;
} rl_orbis_gfx10_view;

typedef struct rl_orbis_gfx10_level {
    rl_orbis_gfx10_view view;
    uint32_t bytes, pitch, rows;
    size_t slice_stride;
} rl_orbis_gfx10_level;

/** @brief Return NULL on success or a named stop. Available starts at the
 * aligned base. Pitch and slice stride are bytes; rows include tile padding.
 * The checked span is [view.address, view.address + slice_stride). */
const char *rl_orbis_gfx10_describe(const rl_orbis_gfx10_view *view, size_t available, rl_orbis_gfx10_level *level);

/** @brief Copy between disjoint buffers. Use an unchanged described level,
 * a pinned snapshot and a private destination seeded from that snapshot.
 * Stride and capacities are bytes. No padding is read from linear rows or
 * written to either destination. The caller owns pinning and publication. */
bool rl_orbis_gfx10_gather(const rl_orbis_gfx10_level *level, const uint8_t *snapshot, size_t available,
                           uint8_t *linear, size_t capacity, size_t stride);
bool rl_orbis_gfx10_scatter(const rl_orbis_gfx10_level *level, const uint8_t *linear, size_t capacity,
                            size_t stride, uint8_t *private_bytes, size_t available);

#endif
