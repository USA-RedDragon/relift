/** @file color_set.h
 * @brief Caller-owned, disjoint byte buffers for one draw's linear color images.
 * The attachment supplies byte pitch and storage rows, never an address to follow.
 * A zero bytes_per_pixel uses the format size. Bit zero enables R, then G, B, A. */
#ifndef RELIFT_ORBIS_COLOR_SET_H
#define RELIFT_ORBIS_COLOR_SET_H

#include "pm4.h"

typedef enum rl_orbis_color_status {
    RL_COLOR_OK, RL_COLOR_ARGUMENT, RL_COLOR_COUNT, RL_COLOR_FORMAT, RL_COLOR_PACKED,
    RL_COLOR_TILED, RL_COLOR_COMPRESSION, RL_COLOR_LAYERS, RL_COLOR_BLEND, RL_COLOR_MASK,
    RL_COLOR_EXTENT, RL_COLOR_PITCH, RL_COLOR_ROWS, RL_COLOR_OVERFLOW, RL_COLOR_BUFFER
} rl_orbis_color_status;

/** @brief Byte sums for one to eight images. Total includes both padded buffers and one tight buffer. */
typedef struct rl_orbis_color_sizes {
    size_t padded, tight, total;
} rl_orbis_color_sizes;

rl_orbis_color_status rl_orbis_color_set_size(const rl_orbis_color *colors, size_t count, rl_orbis_color_sizes *sizes);
rl_orbis_color_status rl_orbis_color_unpack(const rl_orbis_color *color, const uint8_t *original, size_t original_size,
                                           uint8_t *pixels, size_t pixels_size);
rl_orbis_color_status rl_orbis_color_pack(const rl_orbis_color *color, const uint8_t *original, size_t original_size,
                                         const uint8_t *pixels, size_t pixels_size, uint8_t *out, size_t out_size);

#endif
