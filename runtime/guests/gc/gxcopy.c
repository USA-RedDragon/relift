/**
 * @file gxcopy.c
 * @brief Convert pre-clear EFB words to guest bytes. Layouts and truncation checked against Dolphin SW's
 * TextureEncoder; the seven vertical coefficients address three rows at single-sample resolution.
 */
#include "gxcopy.h"
#include "gxvk.h"

#include <math.h>

/* Clamp once per scanline. A partial texture tile may extend beyond the
 * source; the final texel and scanline repeat into the padding. */
static const uint8_t *source_row(const gx_source *s, int y)
{
    y += (int)s->top;
    int rows = (int)(s->top + s->height + s->bottom);
    if (y < 0)
        y = 0;
    if (y >= rows)
        y = rows - 1;
    return s->words + 4 * s->width * (unsigned)y;
}

static inline void unpack(const uint8_t *row, unsigned x, unsigned fmt, uint8_t rgba[4])
{
    uint32_t word;
    memcpy(&word, row + 4 * x, 4);
    gx_efb_rgba(word, fmt, rgba);
}

/* Dispatch on the EFB layout outside the loop so the compiler can
 * vectorize the three taps without per-pixel format branches. Only
 * bits 6..14 of the sum survive, including when the taps overflow. */
static inline __attribute__((always_inline)) void
filtered(const uint8_t *top, const uint8_t *mid, const uint8_t *bot, unsigned width, unsigned fmt,
         const uint32_t *filter, uint8_t (*restrict out)[4])
{
    const uint16_t a = (uint16_t)filter[0], b = (uint16_t)filter[1], c = (uint16_t)filter[2];
    for (unsigned x = 0; x < width; x++) {
        uint8_t above[4], center[4], below[4];
        unpack(mid, x, fmt, center);
        unpack(top, x, fmt, above);
        unpack(bot, x, fmt, below);
        for (unsigned k = 0; k < 3; k++) {
            uint16_t sum = (uint16_t)(a * above[k] + b * center[k] + c * below[k]);
            unsigned v = (sum >> 6) & 511;
            out[x][k] = (uint8_t)(v > 255 ? 255 : v);
        }
        out[x][3] = center[3];
    }
}

void gx_filter_row(const gx_source *s, unsigned y, uint8_t (*restrict out)[4])
{
    const rlfl_copy *c = s->copy;
    const uint8_t *mid = source_row(s, (int)y);
    const uint8_t *top = source_row(s, (int)y - 1);
    const uint8_t *bot = source_row(s, (int)y + 1);
    unsigned fmt = c->pixel_format;
    if (!c->filter[0] && c->filter[1] == 64 && !c->filter[2]) {
        for (unsigned x = 0; x < s->width; x++)
            unpack(mid, x, fmt, out[x]);
    } else {
        if (fmt == 1)
            filtered(top, mid, bot, s->width, 1, c->filter, out);
        else if (fmt == 2)
            filtered(top, mid, bot, s->width, 2, c->filter, out);
        else
            filtered(top, mid, bot, s->width, 0, c->filter, out);
    }
    if (c->gamma) {
        float power = 1.0f / (c->gamma == 1 ? 1.7f : 2.2f);
        for (unsigned x = 0; x < s->width; x++)
            for (unsigned k = 0; k < 3; k++)
                out[x][k] = (uint8_t)(255.0f * powf((float)out[x][k] / 255.0f, power));
    }
}

/** @brief BT.601 in the copy engine's signed 8-bit chroma domain. */
typedef struct yuv {
    int y, u, v;
} yuv;

static yuv convert(const uint8_t p[4])
{
    int r = p[0], g = p[1], b = p[2];
    return (yuv){ 16 + ((66 * r + 129 * g + 25 * b + 128) >> 8),
                  (-38 * r - 74 * g + 112 * b + 128) >> 8,
                  (112 * r - 94 * g - 18 * b + 128) >> 8 };
}

void gx_display_copy(gx_memory mem, const gx_source *s)
{
    const rlfl_copy *c = s->copy;
    if (!c->y_scale || !c->stride)
        return;
    unsigned num = c->invert ? 256 : c->y_scale, den = c->invert ? c->y_scale : 256;
    unsigned height = 1 + (s->height - 1) * num / den;
    unsigned step = c->field & 2 ? 2 : 1;
    uint8_t row[RL_GXVK_EFB_W * 2];
    uint8_t pixels[RL_GXVK_EFB_W][4];
    unsigned last = UINT32_MAX;
    for (unsigned line = step == 2 ? c->field & 1 : 0; line < height; line += step) {
        unsigned y = line * den / num;
        if (y != last) {
            gx_filter_row(s, y, pixels);
            yuv prev = convert(pixels[0]);
            for (unsigned x = 0; x < s->width; x += 2) {
                yuv a = convert(pixels[x]), b = convert(pixels[x + 1 < s->width ? x + 1 : x]);
                /* Chroma is co-sited at the even pixel (Dolphin SW EncodeXFB). */
                row[2 * x] = (uint8_t)a.y;
                row[2 * x + 1] = (uint8_t)(128 + ((prev.u + 2 * a.u + b.u) >> 2));
                row[2 * x + 2] = (uint8_t)b.y;
                row[2 * x + 3] = (uint8_t)(128 + ((prev.v + 2 * a.v + b.v) >> 2));
                prev = b;
            }
            last = y;
        }
        if (!gx_store(mem, c->dest + (uint64_t)c->stride * (line / step), row, 2 * s->width))
            break;
    }
}

static int64_t round_binary32_q25(int64_t value)
{
    uint64_t magnitude = (uint64_t)(value < 0 ? -value : value);
    if (magnitude < (UINT64_C(1) << 24))
        return value;
    unsigned shift = (unsigned)(64 - __builtin_clzll(magnitude)) - 24;
    uint64_t step = UINT64_C(1) << shift;
    uint64_t bias = step / 2 - 1 + ((magnitude >> shift) & 1);
    int64_t rounded = (int64_t)((magnitude + bias) & ~(step - 1));
    return value < 0 ? -rounded : rounded;
}

static uint8_t q25_channel(int64_t sum)
{
    int64_t rounded = round_binary32_q25(sum);
    if (rounded <= 0)
        return 0;
    int64_t value = rounded >> 25;
    return value > 255 ? 255 : (uint8_t)value;
}

static void xfb_pair(const uint8_t src[4], uint8_t *out, unsigned first, unsigned pixels)
{
    int u = (int)src[1] - 128, v = (int)src[3] - 128;
    int chroma[] = {1596 * v, -392 * u - 813 * v, 2017 * u};
    for (unsigned x = first; x < first + pixels; ++x, out += 4) {
        int luma = (int)src[2 * x] - 16;
        int y = 1164 * luma;
        int rgb[] = {y + chroma[0], y + chroma[1], y + chroma[2]};
        bool boundary = false;
        for (unsigned i = 0; i < 3; ++i) {
            out[i] = rgb[i] < 0 ? 0 : rgb[i] >= 255000 ? 255 : (uint8_t)(rgb[i] / 1000);
            boundary |= rgb[i] >= 1000 && rgb[i] <= 255000 && rgb[i] % 1000 == 0;
        }
        if (boundary) {
            int64_t exact_luma = round_binary32_q25(INT64_C(39057360) * luma);
            int64_t red = round_binary32_q25(INT64_C(53552872) * v);
            int64_t green_u = round_binary32_q25(INT64_C(13153337) * u);
            int64_t green_v = round_binary32_q25(INT64_C(27279754) * v);
            int64_t blue = round_binary32_q25(INT64_C(67679288) * u);
            out[0] = q25_channel(exact_luma + red);
            out[1] = q25_channel(round_binary32_q25(exact_luma - green_u) - green_v);
            out[2] = q25_channel(exact_luma + blue);
        }
        out[3] = 255;
    }
}

void gx_scanline(const uint8_t *src, uint8_t *out, unsigned width)
{
    uintptr_t a = (uintptr_t)src, b = (uintptr_t)out;
    if (b >= a ? (b - a) / 4 < width / 2 + width % 2 : (a - b) / 4 < width) {
        for (unsigned x = 0; x < width; ++x, out += 4)
            xfb_pair(src + (size_t)(x / 2) * 4, out, x % 2, 1);
        return;
    }
    for (; width >= 2; width -= 2, src += 4, out += 8)
        xfb_pair(src, out, 0, 2);
    if (width)
        xfb_pair(src, out, 0, 1);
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

/* Leave sixteen bits per channel: three taps with a total weight <= 64 cannot
 * carry from blue into red. The shifted copies replicate each six-bit channel's top bits. */
static inline uint32_t rgba6_rb(uint32_t word)
{
    uint32_t rb = (word & 0xfc0000u) | ((word >> 4) & 0xfcu);
    return rb | ((rb >> 6) & 0x30003u);
}

static inline uint32_t rgba6_g(uint32_t word)
{
    return ((word >> 10) & 0xfcu) | ((word >> 16) & 3u);
}

/* Full, unscaled tiles: filter straight into the two-byte destination.
 * With a tap sum <= 64 no channel can overflow the 8-bit output. Keep
 * the source and destination formats constant within each tile loop. */
static inline void filtered_tiles(uint8_t *out, const gx_source *s, unsigned y, bool rgb565)
{
    const uint8_t *top = source_row(s, (int)y - 1);
    const uint8_t *mid = source_row(s, (int)y);
    const uint8_t *bot = source_row(s, (int)y + 1);
    const uint32_t f0 = s->copy->filter[0], f1 = s->copy->filter[1], f2 = s->copy->filter[2];
    for (unsigned x = 0; x < s->width; x += 4) {
        uint8_t *tile = out + 8 * x;
        for (unsigned i = 0; i < 4; i++) {
            unsigned at = 4 * (x + i);
            if (rgb565) {
                uint32_t a, b, c;
                memcpy(&a, top + at, 4);
                memcpy(&b, mid + at, 4);
                memcpy(&c, bot + at, 4);
                uint32_t rb = rgba6_rb(a) * f0 + rgba6_rb(b) * f1 + rgba6_rb(c) * f2;
                uint32_t g = rgba6_g(a) * f0 + rgba6_g(b) * f1 + rgba6_g(c) * f2;
                /* The filter drops six low bits, then RGB565 drops three/two/three. */
                uint32_t word = ((rb >> 14) & 0xf800u) | ((g >> 3) & 0x7e0u) | ((rb >> 9) & 31u);
                tile[2 * i] = (uint8_t)(word >> 8);
                tile[2 * i + 1] = (uint8_t)word;
            } else {
                uint8_t a[4], b[4], c[4];
                unpack(top, x + i, 3, a);
                unpack(mid, x + i, 3, b);
                unpack(bot, x + i, 3, c);
                tile[2 * i] = (uint8_t)((a[1] * f0 + b[1] * f1 + c[1] * f2) >> 6);
                tile[2 * i + 1] = (uint8_t)((a[0] * f0 + b[0] * f1 + c[0] * f2) >> 6);
            }
        }
    }
}

static void texture_generic(gx_memory mem, const gx_source *s)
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
    uint8_t a[RL_GXVK_EFB_W][4], b[RL_GXVK_EFB_W][4];
    for (unsigned y = 0; y < rows; y++) {
        for (unsigned line = 0; line < th; line++) {
            unsigned sy = (y * th + line) * factor;
            gx_filter_row(s, sy, a);
            if (c->half_scale)
                gx_filter_row(s, sy + 1, b);
            for (unsigned x = 0; x < cols * tw; x++) {
                unsigned left = x * factor < s->width ? x * factor : s->width - 1;
                uint8_t p[4];
                if (c->half_scale) {
                    unsigned right = left + 1 < s->width ? left + 1 : left;
                    for (unsigned k = 0; k < 4; k++)
                        p[k] = (uint8_t)((a[left][k] + a[right][k] + b[left][k] + b[right][k]) >> 2);
                } else {
                    memcpy(p, a[left], 4);
                }
                if (c->intensity)
                    p[0] = (uint8_t)(16 + ((66 * p[0] + 129 * p[1] + 25 * p[2]) >> 8));
                pack(row + bytes * (x / tw), line * tw + x % tw, fmt, p);
            }
        }
        if (!gx_store(mem, c->dest + (uint64_t)c->stride * y, row, cols * bytes))
            break;
    }
}
/* Identity filter and complete tile columns: average each 2x2 box
 * directly into its destination, dropping unused channels for Z8. */
static inline __attribute__((always_inline)) void half_tiles(gx_memory mem, const gx_source *s, bool z8)
{
    const rlfl_copy *c = s->copy;
    unsigned tw = z8 ? 8 : 4;
    uint8_t row[RL_GXVK_EFB_W * 4];
    for (unsigned y = 0; y < s->height; y += 8) {
        for (unsigned line = 0; line < 4; line++) {
            const uint8_t *top = source_row(s, (int)(y + line * 2));
            const uint8_t *bot = source_row(s, (int)(y + line * 2 + 1));
            uint8_t *out = row + line * 8;
            for (unsigned x = 0; x < s->width; x += 2 * tw, out += 32) {
                for (unsigned i = 0; i < tw; i++) {
                    unsigned col = x + 2 * i;
                    uint8_t a[4], b[4], d[4], e[4];
                    unpack(top, col, 0, a);
                    unpack(top, col + 1, 0, b);
                    unpack(bot, col, 0, d);
                    unpack(bot, col + 1, 0, e);
                    unsigned r = a[0] + b[0] + d[0] + e[0];
                    if (z8) {
                        out[i] = (uint8_t)(r >> 2);
                    } else {
                        unsigned green = a[1] + b[1] + d[1] + e[1];
                        unsigned blue = a[2] + b[2] + d[2] + e[2];
                        out[2 * i] = (uint8_t)(((r >> 2) & 0xf8) | (green >> 7));
                        out[2 * i + 1] = (uint8_t)(((green & 0x70) << 1) | (blue >> 5));
                    }
                }
            }
        }
        if (!gx_store(mem, c->dest + (uint64_t)c->stride * (y / 8), row, s->width * (z8 ? 2 : 4)))
            break;
    }
}

void gx_texture_copy(gx_memory mem, const gx_source *s)
{
    const rlfl_copy *c = s->copy;
    if (c->half_scale && !c->gamma && !c->intensity && !c->filter[0] && c->filter[1] == 64 && !c->filter[2]) {
        if (c->format == 1 && c->pixel_format == 3 && !(s->width & 15)) {
            half_tiles(mem, s, true);
            return;
        }
        if (c->format == 4 && c->pixel_format == 0 && !(s->width & 7)) {
            half_tiles(mem, s, false);
            return;
        }
    }
    bool rgb565 = c->format == 4 && c->pixel_format == 1;
    bool z16 = c->format == 11 && c->pixel_format == 3;
    if (!c->half_scale && !c->gamma && !c->intensity && !(s->width & 3) && (rgb565 || z16) &&
        (uint64_t)c->filter[0] + c->filter[1] + c->filter[2] <= 64) {
        uint8_t row[RL_GXVK_EFB_W * 8];
        for (unsigned y = 0; y < s->height; y += 4) {
            for (unsigned line = 0; line < 4; line++)
                filtered_tiles(row + line * 8, s, y + line, rgb565);
            if (!gx_store(mem, c->dest + (uint64_t)c->stride * (y / 4), row, s->width * 8))
                break;
        }
        return;
    }
    texture_generic(mem, s);
}
