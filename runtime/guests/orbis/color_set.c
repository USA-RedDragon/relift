/** @file color_set.c
 * @brief Linear color layout validation and masked byte transfers. */
#include "color_set.h"
#include "color_format.h"

#include <string.h>

typedef struct color_layout {
    size_t row, padded, tight;
    unsigned channels, bytes;
} color_layout;

static rl_orbis_color_status layout(const rl_orbis_color *c, color_layout *l)
{
    if (!c)
        return RL_COLOR_ARGUMENT;
    const rl_orbis_attachment *a = &c->image;
    if (a->mode || a->pipe_bank_xor)
        return RL_COLOR_TILED;
    if (c->dcc_base || c->dcc_bytes)
        return RL_COLOR_COMPRESSION;
    if (c->extra_layers)
        return RL_COLOR_LAYERS;
    if (c->blend)
        return RL_COLOR_BLEND;
    if (c->write_mask > 15)
        return RL_COLOR_MASK;
    switch (c->format) {
    case RL_ORBIS_R8:
    case RL_ORBIS_R32F:
        l->channels = 1;
        break;
    case RL_ORBIS_RG8:
    case RL_ORBIS_RG16F:
        l->channels = 2;
        break;
    case RL_ORBIS_RGBA8:
    case RL_ORBIS_RGBA16F:
    case RL_ORBIS_RGBA32F:
        l->channels = 4;
        break;
    case RL_ORBIS_PACKED:
        return RL_COLOR_PACKED;
    default:
        return RL_COLOR_FORMAT;
    }
    l->bytes = rl_orbis_color_desc(c)->bytes;
    if (c->swap_rb || c->srgb || (a->bytes_per_pixel && a->bytes_per_pixel != l->bytes))
        return RL_COLOR_FORMAT;
    if (!a->width || !a->height)
        return RL_COLOR_EXTENT;
    if (a->width > SIZE_MAX / l->bytes)
        return RL_COLOR_OVERFLOW;
    l->row = (size_t)a->width * l->bytes;
    if (a->pitch < l->row)
        return RL_COLOR_PITCH;
    if (a->storage_rows < a->height)
        return RL_COLOR_ROWS;
    if (a->storage_rows > SIZE_MAX / a->pitch)
        return RL_COLOR_OVERFLOW;
    l->padded = (size_t)a->pitch * a->storage_rows;
    l->tight = l->row * a->height;
    return RL_COLOR_OK;
}

rl_orbis_color_status rl_orbis_color_set_size(const rl_orbis_color *colors, size_t count, rl_orbis_color_sizes *sizes)
{
    if (!count || count > 8)
        return RL_COLOR_COUNT;
    if (!colors || !sizes)
        return RL_COLOR_ARGUMENT;
    rl_orbis_color_sizes sum = { 0 };
    for (size_t i = 0; i < count; ++i) {
        color_layout l;
        rl_orbis_color_status status = layout(&colors[i], &l);
        if (status != RL_COLOR_OK)
            return status;
        if (l.tight > SIZE_MAX - sum.total || l.padded > (SIZE_MAX - sum.total - l.tight) / 2)
            return RL_COLOR_OVERFLOW;
        sum.padded += l.padded;
        sum.tight += l.tight;
        sum.total += 2 * l.padded + l.tight;
    }
    *sizes = sum;
    return RL_COLOR_OK;
}

rl_orbis_color_status rl_orbis_color_unpack(const rl_orbis_color *color, const uint8_t *original, size_t original_size,
                                           uint8_t *pixels, size_t pixels_size)
{
    color_layout l;
    rl_orbis_color_status status = layout(color, &l);
    if (status != RL_COLOR_OK)
        return status;
    if (!original || !pixels || original_size < l.padded || pixels_size < l.tight)
        return RL_COLOR_BUFFER;
    for (size_t y = 0; y < color->image.height; ++y)
        memcpy(pixels + y * l.row, original + y * color->image.pitch, l.row);
    return RL_COLOR_OK;
}

rl_orbis_color_status rl_orbis_color_pack(const rl_orbis_color *color, const uint8_t *original, size_t original_size,
                                         const uint8_t *pixels, size_t pixels_size, uint8_t *out, size_t out_size)
{
    color_layout l;
    rl_orbis_color_status status = layout(color, &l);
    if (status != RL_COLOR_OK)
        return status;
    if (!original || !pixels || !out || original_size < l.padded || pixels_size < l.tight || out_size < l.padded)
        return RL_COLOR_BUFFER;
    unsigned full = (1u << l.channels) - 1;
    unsigned mask = color->write_mask & full;
    size_t pitch = color->image.pitch, height = color->image.height;
    if (mask == full) {
        for (size_t y = 0; y < height; ++y) {
            memcpy(out + y * pitch, pixels + y * l.row, l.row);
            if (pitch > l.row)
                memcpy(out + y * pitch + l.row, original + y * pitch + l.row, pitch - l.row);
        }
        size_t used = pitch * height;
        if (used < l.padded)
            memcpy(out + used, original + used, l.padded - used);
        return RL_COLOR_OK;
    }
    memcpy(out, original, l.padded);
    if (!mask)
        return RL_COLOR_OK;
    unsigned unit = l.bytes / l.channels;
    for (size_t y = 0; y < height; ++y)
        for (size_t x = 0; x < l.row; x += l.bytes)
            for (unsigned k = 0; k < l.channels; ++k)
                if (mask & (1u << k)) {
                    size_t offset = x + k * unit;
                    memcpy(out + y * pitch + offset, pixels + y * l.row + offset, unit);
                }
    return RL_COLOR_OK;
}
