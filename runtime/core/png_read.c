/**
 * @file png_read.c
 * @brief The PNG reader (png.h): zlib's inflate (stored, fixed and dynamic Huffman blocks) and PNG's filters, for 8-bit
 * greyscale, grey with alpha, RGB, RGBA and palette pictures, not interlaced.
 */
#include "png.h"

#include <stdlib.h>
#include <string.h>

typedef struct bits {
    const uint8_t *p, *end;
    uint32_t buf;
    int n;
    bool bad;
} bits;

static uint32_t take(bits *b, int n)
{
    while (b->n < n) {
        if (b->p >= b->end) {
            b->bad = true;
            return 0;
        }
        b->buf |= (uint32_t)*b->p++ << b->n;
        b->n += 8;
    }
    uint32_t v = b->buf & ((1u << n) - 1);
    b->buf >>= n;
    b->n -= n;
    return v;
}

/** @brief A canonical Huffman code: how many codes of each length, and the symbols in code order. */
typedef struct huff {
    uint16_t count[16];
    uint16_t sym[320];
} huff;

static bool build(huff *h, const uint8_t *len, int n)
{
    uint16_t off[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++)
        h->count[len[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (int l = 1; l < 16; l++) {
        left = left * 2 - h->count[l];
        if (left < 0)
            return false;
    }
    off[1] = 0;
    for (int l = 1; l < 15; l++)
        off[l + 1] = (uint16_t)(off[l] + h->count[l]);
    for (int i = 0; i < n; i++)
        if (len[i])
            h->sym[off[len[i]]++] = (uint16_t)i;
    return true;
}

static int decode(bits *b, const huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= (int)take(b, 1);
        int count = h->count[l];
        if (code - count < first)
            return h->sym[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
        if (b->bad)
            return -1;
    }
    return -1;
}

typedef struct out {
    uint8_t *p;
    size_t n, cap;
} out;

static bool put(out *o, uint8_t v)
{
    if (o->n == o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 65536;
        uint8_t *p = realloc(o->p, cap);
        if (!p)
            return false;
        o->p = p;
        o->cap = cap;
    }
    o->p[o->n++] = v;
    return true;
}

static const uint16_t len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                       33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                       6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static bool codes(bits *b, out *o, const huff *lit, const huff *dist)
{
    for (;;) {
        int s = decode(b, lit);
        if (s < 0)
            return false;
        if (s < 256) {
            if (!put(o, (uint8_t)s))
                return false;
        } else if (s == 256) {
            return true;
        } else {
            s -= 257;
            if (s >= 29)
                return false;
            size_t len = len_base[s] + take(b, len_extra[s]);
            int d = decode(b, dist);
            if (d < 0 || d >= 30)
                return false;
            size_t back = dist_base[d] + take(b, dist_extra[d]);
            if (b->bad || back > o->n)
                return false;
            for (size_t i = 0; i < len; i++)
                if (!put(o, o->p[o->n - back]))
                    return false;
        }
    }
}

/** @brief Inflates a zlib stream; the bytes (malloc'd) and their count, or NULL. */
static uint8_t *inflate_zlib(const uint8_t *data, size_t n, size_t *size)
{
    if (n < 2 || (data[0] & 0x0F) != 8 || ((data[0] << 8) | data[1]) % 31)
        return NULL;
    bits b = {data + 2, data + n, 0, 0, false};
    out o = {NULL, 0, 0};
    int last = 0;
    while (!last) {
        last = (int)take(&b, 1);
        uint32_t type = take(&b, 2);
        bool ok = !b.bad;
        if (ok && type == 0) {
            b.buf = 0;
            b.n = 0;
            if (b.end - b.p < 4)
                ok = false;
            else {
                uint32_t len = (uint32_t)(b.p[0] | b.p[1] << 8), nlen = (uint32_t)(b.p[2] | b.p[3] << 8);
                b.p += 4;
                ok = (len ^ 0xFFFF) == nlen && (size_t)(b.end - b.p) >= len;
                for (uint32_t i = 0; ok && i < len; i++)
                    ok = put(&o, *b.p++);
            }
        } else if (ok && type == 1) {
            huff lit, dist;
            uint8_t l[288];
            for (int i = 0; i < 288; i++)
                l[i] = (uint8_t)(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
            build(&lit, l, 288);
            for (int i = 0; i < 30; i++)
                l[i] = 5;
            build(&dist, l, 30);
            ok = codes(&b, &o, &lit, &dist);
        } else if (ok && type == 2) {
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            int nlit = (int)take(&b, 5) + 257, ndist = (int)take(&b, 5) + 1, nlen = (int)take(&b, 4) + 4;
            uint8_t l[320] = {0};
            for (int i = 0; i < nlen; i++)
                l[order[i]] = (uint8_t)take(&b, 3);
            huff lens, lit, dist;
            ok = !b.bad && build(&lens, l, 19);
            memset(l, 0, sizeof l);
            for (int i = 0; ok && i < nlit + ndist;) {
                int s = decode(&b, &lens);
                if (s < 0) {
                    ok = false;
                } else if (s < 16) {
                    l[i++] = (uint8_t)s;
                } else {
                    int rep = s == 16 ? 3 + (int)take(&b, 2) : s == 17 ? 3 + (int)take(&b, 3) : 11 + (int)take(&b, 7);
                    uint8_t v = s == 16 && i > 0 ? l[i - 1] : 0;
                    if (s == 16 && i == 0)
                        ok = false;
                    for (int k = 0; ok && k < rep; k++)
                        ok = i < nlit + ndist ? (l[i++] = v, true) : false;
                }
            }
            ok = ok && build(&lit, l, nlit) && build(&dist, l + nlit, ndist) && codes(&b, &o, &lit, &dist);
        } else {
            ok = false;
        }
        if (!ok || b.bad) {
            free(o.p);
            return NULL;
        }
    }
    *size = o.n;
    return o.p;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint8_t paeth(uint8_t a, uint8_t b, uint8_t c)
{
    int p = (int)a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

uint8_t *rl_png_read_rgba(const uint8_t *data, size_t n, uint32_t *w, uint32_t *h)
{
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (!data || n < 8 || memcmp(data, sig, 8))
        return NULL;
    uint32_t width = 0, height = 0;
    int depth = 0, colour = -1, interlace = 0;
    uint8_t pal[256][4];
    memset(pal, 255, sizeof pal);
    out idat = {NULL, 0, 0};
    bool ok = true;
    for (size_t at = 8; ok && at + 12 <= n;) {
        uint32_t len = rd32(data + at);
        const uint8_t *type = data + at + 4, *body = data + at + 8;
        if (len > n - at - 12)
            break;
        if (!memcmp(type, "IHDR", 4) && len >= 13) {
            width = rd32(body);
            height = rd32(body + 4);
            depth = body[8];
            colour = body[9];
            interlace = body[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            for (uint32_t i = 0; i < len / 3 && i < 256; i++)
                memcpy(pal[i], body + i * 3, 3);
        } else if (!memcmp(type, "tRNS", 4) && colour == 3) {
            for (uint32_t i = 0; i < len && i < 256; i++)
                pal[i][3] = body[i];
        } else if (!memcmp(type, "IDAT", 4)) {
            for (uint32_t i = 0; ok && i < len; i++)
                ok = put(&idat, body[i]);
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        at += 12 + (size_t)len;
    }
    int channels = colour == 0 ? 1 : colour == 2 ? 3 : colour == 3 ? 1 : colour == 4 ? 2 : colour == 6 ? 4 : 0;
    if (!ok || !channels || depth != 8 || interlace || !width || !height || width > 16384 || height > 16384) {
        free(idat.p);
        return NULL;
    }
    size_t raw_n = 0, stride = (size_t)width * (size_t)channels;
    uint8_t *raw = inflate_zlib(idat.p, idat.n, &raw_n);
    free(idat.p);
    uint8_t *px = raw && raw_n >= (stride + 1) * height ? malloc((size_t)width * height * 4) : NULL;
    uint8_t *line = px ? calloc(2, stride) : NULL;
    if (!line) {
        free(raw);
        free(px);
        return NULL;
    }
    uint8_t *prev = line, *cur = line + stride;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *src = raw + (size_t)y * (stride + 1);
        int filter = src[0];
        for (size_t i = 0; i < stride; i++) {
            uint8_t a = i >= (size_t)channels ? cur[i - (size_t)channels] : 0, b = prev[i],
                    c = i >= (size_t)channels ? prev[i - (size_t)channels] : 0, x = src[1 + i];
            cur[i] = (uint8_t)(filter == 1   ? x + a
                               : filter == 2 ? x + b
                               : filter == 3 ? x + ((a + b) >> 1)
                               : filter == 4 ? x + paeth(a, b, c)
                                             : x);
        }
        uint8_t *d = px + (size_t)y * width * 4;
        for (uint32_t x = 0; x < width; x++, d += 4) {
            const uint8_t *s = cur + (size_t)x * (size_t)channels;
            if (colour == 3)
                memcpy(d, pal[s[0]], 4);
            else if (channels <= 2)
                d[0] = d[1] = d[2] = s[0], d[3] = channels == 2 ? s[1] : 255;
            else
                d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = channels == 4 ? s[3] : 255;
        }
        uint8_t *t = prev;
        prev = cur;
        cur = t;
    }
    free(line);
    free(raw);
    *w = width;
    *h = height;
    return px;
}
