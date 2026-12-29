/**
 * @file png.c
 * @brief The debug PNG writer (png.h): 8-bit RGB or RGBA, stored deflate blocks, the zlib Adler-32 and the PNG CRC-32.
 */
#include "png.h"
#include "core.h"
#include "crc32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool chunk(FILE *f, const char type[4], const uint8_t *data, uint32_t n)
{
    uint8_t h[8];
    be32(h, n);
    memcpy(h + 4, type, 4);
    uint32_t c = rl_crc32(rl_crc32(0, h + 4, 4), data, n);
    uint8_t t[4];
    be32(t, c);
    return fwrite(h, 1, 8, f) == 8 && (!n || fwrite(data, 1, n, f) == n) && fwrite(t, 1, 4, f) == 4;
}

/**
 * @brief Writes the picture as a PNG of colour type 6 (RGBA, alpha) or 2 (RGB); each row's bytes come from fill.
 */
static bool write_png(const char *path, uint32_t w, uint32_t h, bool alpha, uint32_t density_x, uint32_t density_y,
                      void (*fill)(uint8_t *line, uint32_t y, const void *ctx), const void *ctx, bool publish)
{
    size_t ch = alpha ? 4 : 3;
    if (!w || !h || w > (UINT32_MAX - 1u) / ch)
        return false;
    size_t row = 1 + (size_t)w * ch;
    if (h > UINT32_MAX / row)
        return false;
    size_t raw = row * h;
    size_t overhead = 6 + ((raw - 1) / 65535 + 1) * 5;
    if (raw > UINT32_MAX - overhead)
        return false;
    size_t zn = raw + overhead;
    uint8_t *z = malloc(zn);
    uint8_t *line = malloc(row);
    if (!z || !line) {
        free(z);
        free(line);
        return false;
    }
    size_t at = 0, left = raw, in_block = 0;
    uint32_t s1 = 1, s2 = 0;
    z[at++] = 0x78;
    z[at++] = 0x01;
    for (uint32_t y = 0; y < h; y++) {
        line[0] = 0;
        fill(line + 1, y, ctx);
        for (size_t i = 0; i < row; i++) {
            if (!in_block) {
                size_t len = left < 65535 ? left : 65535;
                z[at++] = left <= 65535 ? 1 : 0;
                z[at++] = (uint8_t)len;
                z[at++] = (uint8_t)(len >> 8);
                z[at++] = (uint8_t)~len;
                z[at++] = (uint8_t)(~len >> 8);
                in_block = len;
            }
            z[at++] = line[i];
            s1 = (s1 + line[i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
            in_block--;
            left--;
        }
    }
    free(line);
    be32(z + at, (s2 << 16) | s1);
    at += 4;
    uint8_t ihdr[13];
    be32(ihdr, w);
    be32(ihdr + 4, h);
    ihdr[8] = 8;
    ihdr[9] = alpha ? 6 : 2;
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    uint8_t phys[9] = {0};
    be32(phys, density_x);
    be32(phys + 4, density_y);
    rl_file_save save;
    FILE *f = publish ? rl_file_save_begin(&save, path, NULL) : fopen(path, "wb");
    bool ok = f && fwrite("\x89PNG\r\n\x1a\n", 1, 8, f) == 8 && chunk(f, "IHDR", ihdr, 13) &&
              (!density_x || !density_y || density_x == density_y || chunk(f, "pHYs", phys, sizeof phys)) &&
              chunk(f, "IDAT", z, (uint32_t)at) && chunk(f, "IEND", NULL, 0);
    if (publish)
        ok = rl_file_save_end_visible(&save, ok) == RL_FILE_SAVE_COMMITTED;
    else if (f && fclose(f) != 0)
        ok = false;
    free(z);
    return ok;
}

typedef struct pic {
    uint32_t w;
    const uint8_t *px;
    size_t stride;
    bool bgra, premultiplied;
} pic;

static void fill_rgb(uint8_t *line, uint32_t y, const void *ctx)
{
    const pic *p = ctx;
    const uint8_t *src = p->px + (size_t)y * p->stride;
    for (uint32_t x = 0; x < p->w; x++) {
        line[x * 3] = src[x * 4 + (p->bgra ? 2 : 0)];
        line[x * 3 + 1] = src[x * 4 + 1];
        line[x * 3 + 2] = src[x * 4 + (p->bgra ? 0 : 2)];
    }
}

static void fill_rgb24(uint8_t *line, uint32_t y, const void *ctx)
{
    const pic *p = ctx;
    memcpy(line, p->px + (size_t)y * p->stride, (size_t)p->w * 3);
}

static void fill_rgba(uint8_t *line, uint32_t y, const void *ctx)
{
    const pic *p = ctx;
    const uint8_t *src = p->px + (size_t)y * p->stride;
    for (uint32_t x = 0; x < p->w; x++) {
        uint32_t a = src[x * 4 + 3];
        for (int k = 0; k < 3; k++) {
            uint32_t c = src[x * 4 + k];
            if (p->premultiplied)
                c = a ? (c * 255 + a / 2) / a : 0;
            line[x * 4 + k] = (uint8_t)(c > 255 ? 255 : c);
        }
        line[x * 4 + 3] = (uint8_t)a;
    }
}

static bool fits_pixels(uint32_t w, uint32_t h, size_t stride, size_t channels)
{
    if (!w || !h || w > stride / channels)
        return false;
    size_t row = (size_t)w * channels;
    return h - 1 <= (SIZE_MAX - row) / stride;
}

bool rl_png_write_rgb(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool bgra)
{
    return rl_png_write_rgb_aspect(path, w, h, px, stride, bgra, 0, 0);
}

bool rl_png_write_rgb_aspect(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride,
                             bool bgra, uint32_t density_x, uint32_t density_y)
{
    if (!px || !fits_pixels(w, h, stride, 4))
        return false;
    pic p = { w, px, stride, bgra, false };
    return write_png(path, w, h, false, density_x, density_y, fill_rgb, &p, false);
}

bool rl_png_write_rgb_visible(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool bgra)
{
    if (!px || !fits_pixels(w, h, stride, 4))
        return false;
    pic p = { w, px, stride, bgra, false };
    return write_png(path, w, h, false, 0, 0, fill_rgb, &p, true);
}

bool rl_png_write_rgb24(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride)
{
    if (!px || !fits_pixels(w, h, stride, 3))
        return false;
    pic p = { w, px, stride, false, false };
    return write_png(path, w, h, false, 0, 0, fill_rgb24, &p, false);
}

bool rl_png_write_rgba(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool premultiplied)
{
    if (!px || !fits_pixels(w, h, stride, 4))
        return false;
    pic p = { w, px, stride, false, premultiplied };
    return write_png(path, w, h, true, 0, 0, fill_rgba, &p, false);
}
