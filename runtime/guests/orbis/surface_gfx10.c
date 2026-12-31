/** @file surface_gfx10.c
 * @brief AMD addrlib GFX10 Navi1x 16 pipes, 256-byte interleave.
 * gfx10SwizzlePattern.h, R_X 1xaa PATINFO[20..24], Z_X [20..22].
 * See LICENSE-addrlib for provenance and permission.
 */
#include "surface_copy.h"
#include <string.h>

static uint32_t bit(uint32_t value, unsigned input, unsigned output)
{
    return ((value >> input) & 1) << output;
}

/** @brief AMD AddrLib 4K_S PATINFO and NIBBLE01/2, verified against Mesa
 * 3b9f4532754a and PAL c5e800072a32. Coordinates are per slice in elements. */
bool rl_orbis_gfx10_4kb_s_2d_offset(uint32_t bytes, uint32_t pitch_elements, uint32_t x, uint32_t y, uint64_t *offset)
{
    if (!offset || x >= pitch_elements || (!bytes || bytes > 16 || (bytes & (bytes - 1))))
        return false;
    uint32_t height = rl_orbis_gfx10_4kb_s_rows(bytes), width = 4096 / height / bytes;
    if (pitch_elements % width)
        return false;
    uint64_t tile = (uint64_t)(y / height) * (pitch_elements / width) + x / width;
    if (tile > UINT64_MAX / 4096)
        return false;
    uint32_t low = bytes == 2 ? ((x & 7) << 1) | ((y & 7) << 4) | bit(x, 3, 7) | bit(y, 3, 8) |
                                bit(x, 4, 9) | bit(y, 4, 10) | bit(x, 5, 11) :
                                ((y & 3) << 4) | ((x & 3) << 6) | bit(y, 2, 8) | bit(x, 2, 9) |
                                bit(y, 3, 10) | bit(x, 3, 11);
    if (bytes == 1)
        low = (x & 15) | ((y & 31) << 4) | bit(x, 4, 9) | bit(y, 5, 10) | bit(x, 5, 11);
    else if (bytes == 4)
        low = ((x & 3) << 2) | ((y & 7) << 4) | bit(x, 2, 7) | bit(y, 3, 8) |
              bit(x, 3, 9) | bit(y, 4, 10) | bit(x, 4, 11);
    else if (bytes == 8)
        low = bit(x, 0, 3) | ((y & 3) << 4) | bit(x, 1, 6) | bit(x, 2, 7) |
              bit(y, 2, 8) | bit(x, 3, 9) | bit(y, 3, 10) | bit(x, 4, 11);
    *offset = (tile << 12) | low;
    return true;
}

bool rl_orbis_gfx10_offset(uint32_t mode, uint32_t bytes, uint32_t pitch, uint32_t x, uint32_t y,
                            uint32_t pipe_bank_xor, uint64_t *offset)
{
    if (!offset || x >= pitch || (pipe_bank_xor & ~0xCFu) ||
        !((mode == RL_ORBIS_64KB_R_X && (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8 || bytes == 16)) ||
          (mode == RL_ORBIS_64KB_Z_X && (bytes == 1 || bytes == 2 || bytes == 4))))
        return false;
    uint32_t height = rl_orbis_gfx10_tile_rows(bytes), width = 65536 / height / bytes;
    if (pitch % width)
        return false;
    uint64_t tile = (uint64_t)(y / height) * (pitch / width) + x / width;
    if (tile > (UINT64_MAX >> 16))
        return false;
    uint32_t low = (x & 3) << 2 | (y & 7) << 4 | bit(x, 2, 7);
    if (mode == RL_ORBIS_64KB_R_X && bytes == 2)
        low = ((x & 7) << 1) | ((y & 7) << 4) | bit(x, 3, 7);
    if (mode == RL_ORBIS_64KB_Z_X) {
        low = bit(x, 0, 2) | bit(y, 0, 3) | bit(x, 1, 4) | bit(y, 1, 5) | bit(x, 2, 6) | bit(y, 2, 7);
        if (bytes == 2)
            low = (low >> 1) | bit(x, 3, 7);
    }
    uint32_t pipes = bit(x ^ y, 3, 8) | bit(x ^ y, 4, 9) | bit(y ^ (x >> 1), 5, 10) | bit(x ^ (y >> 1), 5, 11);
    uint32_t high = bytes == 2 ? bit(y, 4, 12) | bit(x, 6, 13) | bit(y, 6, 14) | bit(x, 7, 15)
                               : bit(y, 3, 12) | bit(x, 4, 13) | bit(y, 6, 14) | bit(x, 6, 15);
    if (bytes == 1) {
        if (mode == RL_ORBIS_64KB_R_X)
            low = (x & 7) | bit(y, 1, 3) | bit(y, 0, 4) | bit(y, 2, 5);
        else
            low >>= 2;
        low |= bit(x, 3, 6) | bit(y, 4, 7);
        high = bit(y, 6, 12) | bit(x, 6, 13) | bit(y, 7, 14) | bit(x, 7, 15);
    } else if (bytes == 8) {
        low = bit(x, 0, 3) | bit(y, 0, 4) | bit(x, 1, 5) | bit(x, 2, 6) | bit(y, 1, 7);
        high = bit(y, 2, 12) | bit(x, 3, 13) | bit(y, 4, 14) | bit(x, 6, 15);
    } else if (bytes == 16) {
        low = bit(x, 0, 4) | bit(y, 0, 5) | bit(x, 1, 6) | bit(y, 1, 7);
        high = bit(y, 2, 12) | bit(x, 2, 13) | bit(y, 3, 14) | bit(x, 4, 15);
    }
    *offset = (tile << 16) | ((high | pipes | low) ^ (pipe_bank_xor << 8));
    return true;
}

/** @brief The low-address pattern is linear over XOR. Keep the external XOR
 * in the row table so the inner loop only combines two axis contributions. */
bool rl_orbis_gfx10_layout_init(rl_orbis_gfx10_layout *layout, uint32_t mode, uint32_t bytes, uint32_t pitch,
                                 uint32_t pipe_bank_xor)
{
    uint64_t offset;
    if (!rl_orbis_gfx10_offset(mode, bytes, pitch, 0, 0, pipe_bank_xor, &offset))
        return false;
    layout->pitch = pitch;
    layout->height = rl_orbis_gfx10_tile_rows(bytes);
    layout->width = 65536 / layout->height / bytes;
    for (uint32_t i = 0; i < 256; i++) {
        rl_orbis_gfx10_offset(mode, bytes, 256, i, 0, 0, &offset);
        layout->x[i] = (uint16_t)offset;
        rl_orbis_gfx10_offset(mode, bytes, 256, 0, i, pipe_bank_xor, &offset);
        layout->y[i] = (uint16_t)offset;
    }
    return true;
}

bool rl_orbis_gfx10_address(const rl_orbis_gfx10_layout *layout, uint32_t x, uint32_t y, uint64_t *offset)
{
    if (!offset || x >= layout->pitch)
        return false;
    uint64_t tile = (uint64_t)(y / layout->height) * (layout->pitch / layout->width) + x / layout->width;
    if (tile > (UINT64_MAX >> 16))
        return false;
    *offset = (tile << 16) | (layout->x[x & 255] ^ layout->y[y & 255]);
    return true;
}

static inline void rgba8_block(const rl_orbis_gfx10_layout *layout, uint8_t *restrict dst, const uint8_t *restrict src,
                               size_t stride, uint32_t width, uint32_t height, bool store)
{
    for (uint32_t y = 0; y < height; y++) {
        uint32_t row = layout->y[y];
        uint32_t x = 0;
        for (; x + 4 <= width; x += 4) {
            size_t linear = y * stride + x * 4, tiled = row ^ layout->x[x];
            memcpy(dst + (store ? tiled : linear), src + (store ? linear : tiled), 16);
        }
        if (x < width) {
            size_t linear = y * stride + x * 4, tiled = row ^ layout->x[x];
            memcpy(dst + (store ? tiled : linear), src + (store ? linear : tiled), (width - x) * 4);
        }
    }
}

void rl_orbis_gfx10_tile_rgba8(const rl_orbis_gfx10_layout *layout, uint8_t *tile, const uint8_t *linear,
                              size_t stride, uint32_t width, uint32_t height)
{
    rgba8_block(layout, tile, linear, stride, width, height, true);
}

void rl_orbis_gfx10_detile_rgba8(const rl_orbis_gfx10_layout *layout, uint8_t *linear, size_t stride,
                                const uint8_t *tile, uint32_t width, uint32_t height)
{
    rgba8_block(layout, linear, tile, stride, width, height, false);
}

static inline void copy_runs(const rl_orbis_gfx10_layout *layout, uint8_t *restrict dst, const uint8_t *restrict src,
                             size_t stride, uint32_t width, uint32_t height, uint32_t bytes, uint32_t run,
                             uint16_t tile_bias, bool store)
{
    uint32_t full = width & ~(run - 1);
    for (uint32_t y = 0; y < height; y++) {
        uint32_t row = layout->y[y] ^ tile_bias;
        for (uint32_t x = 0; x < full; x += run) {
            size_t linear = y * stride + x * bytes, tiled = row ^ layout->x[x];
            memcpy(dst + (store ? tiled : linear), src + (store ? linear : tiled), run * bytes);
        }
        if (full < width) {
            size_t linear = y * stride + full * bytes, tiled = row ^ layout->x[full];
            memcpy(dst + (store ? tiled : linear), src + (store ? linear : tiled), (width - full) * bytes);
        }
    }
}

static inline void copy_tile(const rl_orbis_gfx10_layout *layout, uint8_t *dst, const uint8_t *src, size_t stride,
                             uint32_t width, uint32_t height, uint32_t mode, uint32_t bytes, uint16_t tile_origin,
                             bool store)
{
    uint16_t tile_bias = tile_origin ^ layout->y[0];
    if (mode == RL_ORBIS_64KB_R_X && bytes == 4)
        copy_runs(layout, dst, src, stride, width, height, 4, 4, tile_bias, store);
    else if (bytes == 16)
        copy_runs(layout, dst, src, stride, width, height, 16, 1, tile_bias, store);
    else if (bytes == 8)
        copy_runs(layout, dst, src, stride, width, height, 8, 2, tile_bias, store);
    else if (bytes == 4)
        copy_runs(layout, dst, src, stride, width, height, 4, 2, tile_bias, store);
    else if (bytes == 2)
        copy_runs(layout, dst, src, stride, width, height, 2, 2, tile_bias, store);
    else if (mode == RL_ORBIS_64KB_R_X)
        copy_runs(layout, dst, src, stride, width, height, 1, 8, tile_bias, store);
    else
        copy_runs(layout, dst, src, stride, width, height, 1, 2, tile_bias, store);
}

void rl_orbis_gfx10_detile_64kb(const rl_orbis_gfx10_layout *layout, uint8_t *linear, size_t stride,
                                const uint8_t *tile, uint32_t width, uint32_t height, uint32_t mode, uint32_t bytes,
                                uint16_t tile_origin)
{
    copy_tile(layout, linear, tile, stride, width, height, mode, bytes, tile_origin, false);
}

void rl_orbis_gfx10_tile_64kb(const rl_orbis_gfx10_layout *layout, uint8_t *tile, const uint8_t *linear,
                              size_t stride, uint32_t width, uint32_t height, uint32_t mode, uint32_t bytes,
                              uint16_t tile_origin)
{
    copy_tile(layout, tile, linear, stride, width, height, mode, bytes, tile_origin, true);
}

const char *rl_orbis_gfx10_describe(const rl_orbis_gfx10_view *v, size_t available, rl_orbis_gfx10_level *level)
{
    if (!v || !level)
        return "image_arguments";
    if (v->mip)
        return "image_mip_tail";
    if (v->array)
        return "image_array";
    if (v->volume)
        return "image_3d";
    if (v->dcc)
        return "image_dcc";
    if (v->htile)
        return "image_htile";
    if (!v->width || !v->height || v->width > 16384 || v->height > 16384)
        return "image_extent";
    bool small = v->mode == RL_ORBIS_4KB_S;
    if (!small && v->mode != RL_ORBIS_64KB_R_X)
        return "image_swizzle";
    if (small ? v->pipe_bank_xor : (v->pipe_bank_xor & ~0xCFu))
        return "image_xor";
    switch (v->format) {
    case 1: case 7: case 14: case 20: case 22: case 56: case 71: case 77: case 130:
        break;
    default:
        return "image_format";
    }
    uint32_t bytes = rl_gfx10_texel_bytes(v->format);
    uint32_t tile = small ? 4096 : 65536;
    if (!v->address || v->address % tile)
        return "image_alignment";
    uint32_t th = small ? rl_orbis_gfx10_4kb_s_rows(bytes) : rl_orbis_gfx10_tile_rows(bytes);
    uint32_t pitch, rows;
    rl_gfx10_pad(v->width, v->height, tile / th / bytes, th, &pitch, &rows);
    uint64_t size = (uint64_t)pitch * bytes * rows;
    if (size > available || v->address > (UINT64_C(1) << 48) - size)
        return "image_span";
    *level = (rl_orbis_gfx10_level){ *v, bytes, pitch * bytes, rows, (size_t)size };
    return NULL;
}

static bool copy_level(const rl_orbis_gfx10_level *level, size_t available, size_t capacity, size_t stride,
                       uint8_t *dst, const uint8_t *src, bool store)
{
    rl_orbis_gfx10_level checked;
    if (!level || !dst || !src || rl_orbis_gfx10_describe(&level->view, available, &checked) ||
        checked.bytes != level->bytes || checked.pitch != level->pitch || checked.rows != level->rows ||
        checked.slice_stride != level->slice_stride)
        return false;
    const rl_orbis_gfx10_view *v = &checked.view;
    uint32_t bytes = checked.bytes, pitch = checked.pitch / bytes;
    size_t row = v->width * bytes;
    if (stride < row || capacity < row || v->height - 1 > (capacity - row) / stride)
        return false;
    if (v->mode == RL_ORBIS_64KB_R_X) {
        rl_orbis_gfx10_layout layout;
        if (!rl_orbis_gfx10_layout_init(&layout, v->mode, bytes, pitch, v->pipe_bank_xor))
            return false;
        return rl_gfx10_copy_64kb(&layout, v->mode, bytes, v->width, v->height, checked.slice_stride,
                                  stride, dst, src, store);
    }
    rl_gfx10_small s;
    uint32_t th = rl_orbis_gfx10_4kb_s_rows(bytes), tw = 4096 / th / bytes;
    if (!rl_gfx10_small_init(&s, bytes, tw, th))
        return false;
    for (uint32_t y = 0; y < v->height; y += th) {
        for (uint32_t x = 0; x < v->width; x += tw) {
            uint32_t w = v->width - x < tw ? v->width - x : tw;
            uint32_t h = v->height - y < th ? v->height - y : th;
            size_t tile = ((size_t)(y / th) * (pitch / tw) + x / tw) * 4096;
            size_t at = y * stride + x * bytes;
            rl_gfx10_small_copy(&s, dst + (store ? tile : at), src + (store ? at : tile), stride,
                                w, h, bytes, 0, 0, store);
        }
    }
    return true;
}

bool rl_orbis_gfx10_gather(const rl_orbis_gfx10_level *level, const uint8_t *snapshot, size_t available,
                           uint8_t *linear, size_t capacity, size_t stride)
{
    return copy_level(level, available, capacity, stride, linear, snapshot, false);
}

bool rl_orbis_gfx10_scatter(const rl_orbis_gfx10_level *level, const uint8_t *linear, size_t capacity,
                            size_t stride, uint8_t *private_bytes, size_t available)
{
    return copy_level(level, available, capacity, stride, private_bytes, linear, true);
}
