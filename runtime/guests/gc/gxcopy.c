/**
 * @file gxcopy.c
 * @brief Convert pre-clear EFB words to guest bytes. Layouts and truncation checked against Dolphin SW's
 * TextureEncoder; the seven vertical coefficients address three rows at single-sample resolution.
 */
#include "gxcopy.h"
#include "gxvk.h"

#include <math.h>

static void sample(const gx_source *s, unsigned x, int y, uint8_t rgba[4])
{
    if (x >= s->width)
        x = s->width - 1;
    y += (int)s->top;
    int rows = (int)(s->top + s->height + s->bottom);
    if (y < 0)
        y = 0;
    if (y >= rows)
        y = rows - 1;
    uint32_t word;
    memcpy(&word, s->words + 4 * (s->width * (unsigned)y + x), 4);
    gx_efb_rgba(word, s->copy->pixel_format, rgba);
}

static void filtered(const gx_source *s, unsigned x, int y, uint8_t rgba[4])
{
    const rlfl_copy *c = s->copy;
    sample(s, x, y, rgba);
    if (!c->filter[0] && c->filter[1] == 64 && !c->filter[2] && !c->gamma)
        return;
    uint8_t above[4], below[4];
    sample(s, x, y - 1, above);
    sample(s, x, y + 1, below);
    for (unsigned k = 0; k < 3; k++) {
        unsigned sum = c->filter[0] * above[k] + c->filter[1] * rgba[k] + c->filter[2] * below[k];
        unsigned value = (sum >> 6) & 511;
        if (value > 255)
            value = 255;
        if (c->gamma)
            value = (unsigned)(255.0f * powf((float)value / 255.0f, 1.0f / (c->gamma == 1 ? 1.7f : 2.2f)));
        rgba[k] = (uint8_t)value;
    }
}

static void texel(const gx_source *s, unsigned x, unsigned y, uint8_t p[4])
{
    if (!s->copy->half_scale) {
        filtered(s, x, (int)y, p);
    } else {
        unsigned sum[4] = { 0 };
        for (unsigned i = 0; i < 4; i++) {
            filtered(s, 2 * x + i % 2, (int)(2 * y + i / 2), p);
            for (unsigned k = 0; k < 4; k++)
                sum[k] += p[k];
        }
        for (unsigned k = 0; k < 4; k++)
            p[k] = (uint8_t)(sum[k] >> 2);
    }
    if (s->copy->intensity)
        p[0] = (uint8_t)(16 + ((66 * p[0] + 129 * p[1] + 25 * p[2]) >> 8));
}

static void pack(uint8_t *tile, unsigned i, unsigned format, const uint8_t p[4])
{
    unsigned r = p[0], g = p[1], b = p[2], a = p[3], word;
    switch (format) {
    case 0:
        if (i & 1)
            tile[i / 2] |= (uint8_t)(r >> 4);
        else
            tile[i / 2] = (uint8_t)(r & 0xf0);
        return;
    case 1:
    case 8: tile[i] = p[0]; return;
    case 2: tile[i] = (uint8_t)((a & 0xf0) | (r >> 4)); return;
    case 6:
        tile[32 + 2 * i] = p[1];
        tile[33 + 2 * i] = p[2];
        /* fall through */
    case 3: word = a << 8 | r; break;
    case 4: word = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3; break;
    case 5:
        word = a >= 224 ? 0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3
                        : (a >> 5) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4;
        break;
    case 7: tile[i] = p[3]; return;
    case 9: tile[i] = p[1]; return;
    case 10: tile[i] = p[2]; return;
    case 11: word = g << 8 | r; break;
    default: word = b << 8 | g; break;
    }
    tile[2 * i] = (uint8_t)(word >> 8);
    tile[2 * i + 1] = (uint8_t)word;
}

void gx_texture_copy(gx_memory mem, const gx_source *s)
{
    const rlfl_copy *c = s->copy;
    unsigned fmt = c->format;
    if (fmt > 12)
        return;
    unsigned tw = fmt < 3 || (fmt >= 7 && fmt <= 10) ? 8 : 4;
    unsigned th = fmt == 0 ? 8 : 4, bytes = fmt == 6 ? 64 : 32;
    unsigned factor = c->half_scale ? 2 : 1;
    unsigned cols = (s->width - 1) / (tw * factor) + 1;
    unsigned rows = (s->height - 1) / (th * factor) + 1;
    uint8_t row[RL_GXVK_EFB_W * 16];
    for (unsigned y = 0; y < rows; y++) {
        for (unsigned x = 0; x < cols; x++) {
            for (unsigned i = 0; i < tw * th; i++) {
                uint8_t p[4];
                texel(s, x * tw + i % tw, y * th + i / tw, p);
                pack(row + bytes * x, i, fmt, p);
            }
        }
        if (!gx_store(mem, c->dest + (uint64_t)c->stride * y, row, cols * bytes))
            break;
    }
}
