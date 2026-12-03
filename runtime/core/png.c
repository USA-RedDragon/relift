/**
 * @file png.c
 * @brief The debug PNG writer (png.h): 8-bit RGB or RGBA, stored deflate blocks, the zlib Adler-32 and the PNG CRC-32.
 */
#include "png.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc_table[256];

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}

static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
    c ^= 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++)
        c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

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
    uint32_t c = crc(crc(0, h + 4, 4), data, n);
    uint8_t t[4];
    be32(t, c);
    return fwrite(h, 1, 8, f) == 8 && (!n || fwrite(data, 1, n, f) == n) && fwrite(t, 1, 4, f) == 4;
}

/**
 * @brief Writes the picture as a PNG of colour type 6 (RGBA, alpha) or 2 (RGB); each row's bytes come from fill.
 */
static bool write_png(const char *path, uint32_t w, uint32_t h, bool alpha,
                      void (*fill)(uint8_t *line, uint32_t y, const void *ctx), const void *ctx)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, crc_init);
    size_t ch = alpha ? 4 : 3;
    size_t row = 1 + (size_t)w * ch, raw = row * h;
    size_t blocks = raw / 65535 + 1;
    size_t zn = 2 + raw + blocks * 5 + 4;
    if (!w || !h || zn > UINT32_MAX)
        return false;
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
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite("\x89PNG\r\n\x1a\n", 1, 8, f) == 8 && chunk(f, "IHDR", ihdr, 13) &&
              chunk(f, "IDAT", z, (uint32_t)at) && chunk(f, "IEND", NULL, 0);
    if (f && fclose(f) != 0)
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

bool rl_png_write_rgb(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool bgra)
{
    pic p = { w, px, stride, bgra, false };
    return write_png(path, w, h, false, fill_rgb, &p);
}

bool rl_png_write_rgba(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool premultiplied)
{
    pic p = { w, px, stride, false, premultiplied };
    return write_png(path, w, h, true, fill_rgba, &p);
}
