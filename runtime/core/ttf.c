/**
 * @file ttf.c
 * @brief The OpenType reader and rasterizer (ttf.h). Table layouts follow the
 * OpenType specification. Outlines are flattened into lines whose signed
 * area is accumulated per pixel and summed along each row, the exact-coverage
 * method of font-rs (Raph Levien, Apache-2.0 or MIT), written anew here.
 */
#include "ttf.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define COMPOSITE_DEPTH 8
#define POINTS_MAX 4096

static uint16_t u16(const rl_ttf *f, size_t o) { return o + 2 <= f->n ? (uint16_t)(f->d[o] << 8 | f->d[o + 1]) : 0; }
static int16_t s16(const rl_ttf *f, size_t o) { return (int16_t)u16(f, o); }
static uint32_t u32(const rl_ttf *f, size_t o) { return (uint32_t)u16(f, o) << 16 | u16(f, o + 2); }

static uint32_t table_extent(const rl_ttf *f, const char tag[4], size_t *extent)
{
    uint16_t count = u16(f, 4);
    for (uint32_t i = 0; i < count; i++) {
        size_t rec = 12 + (size_t)i * 16;
        if (rec + 16 > f->n)
            return 0;
        if (!memcmp(f->d + rec, tag, 4)) {
            uint32_t off = u32(f, rec + 8), len = u32(f, rec + 12);
            if (off > f->n || len > f->n - off)
                return 0;
            if (extent)
                *extent = len;
            return off;
        }
    }
    return 0;
}

static uint32_t table(const rl_ttf *f, const char tag[4]) { return table_extent(f, tag, NULL); }

/* ---- CFF (the Compact Font Format table of an OpenType font, Adobe TN 5176; charstrings, TN 5177) */

/** @brief An INDEX at o: its count, and where its offsets and data start. */
typedef struct cff_index {
    uint32_t count, offsize;
    size_t offsets, data, end;
} cff_index;

static uint32_t uoff(const rl_ttf *f, size_t o, uint32_t size)
{
    uint32_t v = 0;
    for (uint32_t i = 0; i < size; i++)
        v = v << 8 | (o + i < f->n ? f->d[o + i] : 0);
    return v;
}

static bool cff_index_at(const rl_ttf *f, size_t o, cff_index *x)
{
    memset(x, 0, sizeof *x);
    if (o + 2 > f->n)
        return false;
    x->count = u16(f, o);
    if (!x->count) {
        x->end = o + 2;
        return true;
    }
    x->offsize = o + 2 < f->n ? f->d[o + 2] : 0;
    if (x->offsize < 1 || x->offsize > 4)
        return false;
    x->offsets = o + 3;
    x->data = x->offsets + (size_t)(x->count + 1) * x->offsize - 1;
    x->end = x->data + uoff(f, x->offsets + (size_t)x->count * x->offsize, x->offsize);
    return x->end <= f->n;
}

/** @brief Item i of x: its offset and length in the font. */
static bool cff_item(const rl_ttf *f, const cff_index *x, uint32_t i, size_t *off, size_t *len)
{
    if (i >= x->count)
        return false;
    size_t a = x->data + uoff(f, x->offsets + (size_t)i * x->offsize, x->offsize);
    size_t b = x->data + uoff(f, x->offsets + (size_t)(i + 1) * x->offsize, x->offsize);
    if (b < a || b > f->n)
        return false;
    *off = a;
    *len = b - a;
    return true;
}

/** @brief The operands of one DICT operator. */
typedef struct cff_dict {
    double v[48];
    int n;
} cff_dict;

/** @brief Finds operator op (12 x as 1200 + x) in the DICT at [o, o + n) and its operands. */
static bool cff_dict_find(const rl_ttf *f, size_t o, size_t n, int op, cff_dict *out)
{
    cff_dict d = { 0 };
    size_t p = o, e = o + n;
    while (p < e && p < f->n) {
        uint8_t b = f->d[p++];
        if (b <= 21) {
            int key = b;
            if (b == 12)
                key = 1200 + (p < e ? f->d[p++] : 0);
            if (key == op) {
                *out = d;
                return true;
            }
            d.n = 0;
            continue;
        }
        double v;
        if (b == 28) {
            v = (int16_t)u16(f, p);
            p += 2;
        } else if (b == 29) {
            v = (int32_t)u32(f, p);
            p += 4;
        } else if (b == 30) {
            /* a real: nibbles until 0xf; read as text */
            char s[64];
            int k = 0;
            bool end = false;
            while (!end && p < e) {
                uint8_t q = f->d[p++];
                for (int h = 0; h < 2 && !end; h++) {
                    int nib = h ? q & 15 : q >> 4;
                    const char *t = nib <= 9 ? NULL : nib == 10 ? "." : nib == 11 ? "E" : nib == 12 ? "E-" : nib == 14 ? "-" : "";
                    if (nib == 15) {
                        end = true;
                    } else if (k < 60) {
                        if (!t)
                            s[k++] = (char)('0' + nib);
                        else
                            for (; *t && k < 60; t++)
                                s[k++] = *t;
                    }
                }
            }
            s[k] = 0;
            v = atof(s);
        } else if (b >= 32 && b <= 246) {
            v = b - 139;
        } else if (b >= 247 && b <= 250) {
            v = (b - 247) * 256 + (p < e ? f->d[p++] : 0) + 108;
        } else if (b >= 251 && b <= 254) {
            v = -(b - 251) * 256 - (p < e ? f->d[p++] : 0) - 108;
        } else {
            return false;
        }
        if (d.n < 48)
            d.v[d.n++] = v;
    }
    return false;
}

/** @brief The local Subrs INDEX of the Private DICT that the DICT at [o, o + n) names, 0 for none. */
static uint32_t cff_private_subrs(const rl_ttf *f, size_t o, size_t n)
{
    cff_dict d;
    if (!cff_dict_find(f, o, n, 18, &d) || d.n < 2)
        return 0;
    size_t psize = (size_t)d.v[0], poff = f->cff + (size_t)d.v[1];
    cff_dict s;
    if (poff + psize > f->n || !cff_dict_find(f, poff, psize, 19, &s) || s.n < 1)
        return 0;
    return (uint32_t)(poff + (size_t)s.v[0]);
}

static bool cff_init(rl_ttf *f, uint32_t cff)
{
    f->cff = cff;
    if (cff + 4 > f->n)
        return false;
    cff_index names, top, strings, gsubrs;
    if (!cff_index_at(f, cff + f->d[cff + 2], &names) || !cff_index_at(f, names.end, &top) ||
        !cff_index_at(f, top.end, &strings) || !cff_index_at(f, strings.end, &gsubrs))
        return false;
    f->gsubrs = (uint32_t)strings.end;
    size_t to, tn;
    if (!cff_item(f, &top, 0, &to, &tn))
        return false;
    cff_dict d;
    if (!cff_dict_find(f, to, tn, 17, &d) || d.n < 1)
        return false;
    f->charstrings = cff + (uint32_t)d.v[0];
    if (cff_dict_find(f, to, tn, 1236, &d) && d.n >= 1) {
        f->fdarray = cff + (uint32_t)d.v[0];
        if (!cff_dict_find(f, to, tn, 1237, &d) || d.n < 1)
            return false;
        f->fdselect = cff + (uint32_t)d.v[0];
    } else {
        f->subrs = cff_private_subrs(f, to, tn);
    }
    cff_index cs;
    return cff_index_at(f, f->charstrings, &cs) && cs.count;
}

/** @brief The local Subrs INDEX for glyph g (a CID-keyed font picks it by the glyph's Font DICT). */
static uint32_t cff_subrs_for(const rl_ttf *f, uint32_t g)
{
    if (!f->fdarray)
        return f->subrs;
    size_t s = f->fdselect;
    uint8_t fmt = s < f->n ? f->d[s] : 0;
    int fd = -1;
    if (fmt == 0) {
        fd = s + 1 + g < f->n ? f->d[s + 1 + g] : -1;
    } else if (fmt == 3) {
        uint16_t nr = u16(f, s + 1);
        for (uint32_t i = 0; i < nr; i++) {
            size_t r = s + 3 + (size_t)i * 3;
            uint16_t first = u16(f, r), next = u16(f, r + 3);
            if (g >= first && g < next) {
                fd = r + 2 < f->n ? f->d[r + 2] : -1;
                break;
            }
        }
    }
    cff_index fda;
    size_t o, n;
    if (fd < 0 || !cff_index_at(f, f->fdarray, &fda) || !cff_item(f, &fda, (uint32_t)fd, &o, &n))
        return 0;
    return cff_private_subrs(f, o, n);
}

static int32_t cff_bias(uint32_t count) { return count < 1240 ? 107 : count < 33900 ? 1131 : 32768; }

bool rl_ttf_init(rl_ttf *f, const uint8_t *data, size_t n)
{
    memset(f, 0, sizeof *f);
    f->d = data;
    f->n = n;
    if (n < 12 || (u32(f, 0) != 0x00010000u && u32(f, 0) != 0x4f54544fu))
        return false;
    uint32_t head = table(f, "head"), hhea = table(f, "hhea"), maxp = table(f, "maxp"), cmap = table(f, "cmap");
    f->hmtx = table(f, "hmtx");
    uint32_t cff = u32(f, 0) == 0x4f54544fu ? table(f, "CFF ") : 0;
    if (cff) {
        if (!cff_init(f, cff))
            return false;
    } else {
        f->glyf = table_extent(f, "glyf", &f->glyf_size);
        f->loca = table_extent(f, "loca", &f->loca_size);
        if (!f->glyf || !f->loca)
            return false;
    }
    if (!head || !hhea || !maxp || !cmap || !f->hmtx)
        return false;
    f->upem = u16(f, head + 18);
    f->loca_long = s16(f, head + 50) != 0;
    f->nglyphs = u16(f, maxp + 4);
    f->ascent = s16(f, hhea + 4);
    f->descent = s16(f, hhea + 6);
    f->nmetrics = u16(f, hhea + 34);
    uint16_t subs = u16(f, cmap + 2);
    uint32_t best = 0;
    int rank = 0;
    for (uint32_t i = 0; i < subs; i++) {
        size_t rec = cmap + 4 + (size_t)i * 8;
        uint16_t plat = u16(f, rec), enc = u16(f, rec + 2);
        uint32_t off = cmap + u32(f, rec + 4);
        uint16_t fmt = u16(f, off);
        int r = 0;
        if (fmt == 12 && (plat == 3 || plat == 0))
            r = 3;
        else if (fmt == 4 && ((plat == 3 && (enc == 1 || enc == 10)) || plat == 0))
            r = 2;
        if (r > rank) {
            rank = r;
            best = off;
            f->cmap_format = fmt;
        }
    }
    f->cmap = best;
    return f->upem && f->nglyphs && f->nmetrics && best;
}

uint32_t rl_ttf_glyph(const rl_ttf *f, uint32_t cp)
{
    size_t c = f->cmap;
    if (f->cmap_format == 12) {
        uint32_t groups = u32(f, c + 12);
        uint32_t lo = 0, hi = groups;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            size_t g = c + 16 + (size_t)mid * 12;
            uint32_t start = u32(f, g), end = u32(f, g + 4);
            if (cp < start)
                hi = mid;
            else if (cp > end)
                lo = mid + 1;
            else
                return u32(f, g + 8) + (cp - start);
        }
        return 0;
    }
    if (cp > 0xffff)
        return 0;
    uint16_t segs = u16(f, c + 6) / 2;
    size_t ends = c + 14, starts = ends + (size_t)segs * 2 + 2, deltas = starts + (size_t)segs * 2,
           ranges = deltas + (size_t)segs * 2;
    for (uint32_t i = 0; i < segs; i++) {
        if (cp > u16(f, ends + i * 2))
            continue;
        uint16_t start = u16(f, starts + i * 2);
        if (cp < start)
            return 0;
        uint16_t delta = u16(f, deltas + i * 2), range = u16(f, ranges + i * 2);
        if (!range)
            return (uint16_t)(cp + delta);
        uint16_t g = u16(f, ranges + i * 2 + range + (cp - start) * 2);
        return g ? (uint16_t)(g + delta) : 0;
    }
    return 0;
}

float rl_ttf_advance(const rl_ttf *f, uint32_t g, float px)
{
    uint32_t i = g < f->nmetrics ? g : f->nmetrics - 1u;
    return (float)u16(f, f->hmtx + (size_t)i * 4) * px / (float)f->upem;
}

void rl_ttf_metrics(const rl_ttf *f, float px, float *ascent, float *descent)
{
    *ascent = (float)f->ascent * px / (float)f->upem;
    *descent = (float)f->descent * px / (float)f->upem;
}

/** @brief The bytes of glyph g: offset and length in the font, false for none. */
static bool glyph_span(const rl_ttf *f, uint32_t g, size_t *off, size_t *len)
{
    if (g >= f->nglyphs || ((size_t)g + 2) * (f->loca_long ? 4 : 2) > f->loca_size)
        return false;
    size_t a, b;
    if (f->loca_long) {
        a = u32(f, f->loca + (size_t)g * 4);
        b = u32(f, f->loca + (size_t)g * 4 + 4);
    } else {
        a = (size_t)u16(f, f->loca + (size_t)g * 2) * 2;
        b = (size_t)u16(f, f->loca + (size_t)g * 2 + 2) * 2;
    }
    if (b < a || b > f->glyf_size)
        return false;
    *off = f->glyf + a;
    *len = b - a;
    return true;
}

/** @brief Where lines go: an accumulation buffer of w by h cells, with a transform from font units. */
typedef struct sink {
    float *acc;
    int32_t w, h;
    float m[6];
    /** @brief Only measure: bb grows to hold every point (control points included). */
    bool bounds, invalid;
    float bb[4];
} sink;

static void grow(sink *s, float x, float y)
{
    s->bb[0] = fminf(s->bb[0], x);
    s->bb[1] = fminf(s->bb[1], y);
    s->bb[2] = fmaxf(s->bb[2], x);
    s->bb[3] = fmaxf(s->bb[3], y);
}

static void acc_line(sink *s, float x0, float y0, float x1, float y1)
{
    if (y0 == y1)
        return;
    float dir = 1;
    if (y0 > y1) {
        dir = -1;
        float t = x0;
        x0 = x1;
        x1 = t;
        t = y0;
        y0 = y1;
        y1 = t;
    }
    float dxdy = (x1 - x0) / (y1 - y0);
    float x = x0;
    if (y0 < 0) {
        x -= y0 * dxdy;
        y0 = 0;
    }
    if (y0 >= s->h || y1 <= 0)
        return;
    int32_t yend = (int32_t)ceilf(fminf(y1, (float)s->h));
    for (int32_t y = (int32_t)y0; y < yend; y++) {
        float *row = s->acc + (size_t)y * (size_t)s->w;
        float dy = fminf((float)y + 1, y1) - fmaxf((float)y, y0);
        float xnext = x + dxdy * dy;
        float d = dy * dir;
        float xa = fminf(x, xnext), xb = fmaxf(x, xnext);
        xa = fmaxf(0, fminf(xa, (float)s->w - 2));
        xb = fmaxf(0, fminf(xb, (float)s->w - 2));
        float xaf = floorf(xa);
        int32_t ia = (int32_t)xaf;
        int32_t ib = (int32_t)ceilf(xb);
        if (ib <= ia + 1) {
            float xmf = 0.5f * (x + xnext) - xaf;
            xmf = fminf(fmaxf(xmf, 0), 1);
            row[ia] += d - d * xmf;
            row[ia + 1] += d * xmf;
        } else {
            float sc = 1.0f / (xb - xa);
            float x0f = xa - xaf;
            float a0 = 0.5f * sc * (1 - x0f) * (1 - x0f);
            float x1f = xb - (float)ib + 1;
            float am = 0.5f * sc * x1f * x1f;
            row[ia] += d * a0;
            if (ib == ia + 2) {
                row[ia + 1] += d * (1 - a0 - am);
            } else {
                float a1 = sc * (1.5f - x0f);
                row[ia + 1] += d * (a1 - a0);
                for (int32_t xi = ia + 2; xi < ib - 1; xi++)
                    row[xi] += d * sc;
                float a2 = a1 + (float)(ib - ia - 3) * sc;
                row[ib - 1] += d * (1 - a2 - am);
            }
            row[ib] += d * am;
        }
        x = xnext;
    }
}

static void map(sink *s, float x, float y, float *ox, float *oy)
{
    *ox = s->m[0] * x + s->m[2] * y + s->m[4];
    *oy = s->m[1] * x + s->m[3] * y + s->m[5];
    if (!isfinite(*ox) || !isfinite(*oy)) {
        s->invalid = true;
    } else if (!s->bounds) {
        float ex = 8 * FLT_EPSILON * (fabsf(s->m[4]) + s->w);
        float ey = 8 * FLT_EPSILON * (fabsf(s->m[5]) + s->h);
        if (*ox < -ex || *ox > s->w - 2 + ex || *oy < -ey || *oy > s->h + ey)
            s->invalid = true;
    }
}

static void line(sink *s, float x0, float y0, float x1, float y1)
{
    float a, b, c, d;
    map(s, x0, y0, &a, &b);
    map(s, x1, y1, &c, &d);
    if (s->invalid)
        return;
    if (s->bounds) {
        grow(s, a, b);
        grow(s, c, d);
        return;
    }
    acc_line(s, a, b, c, d);
}

static void quad(sink *s, float x0, float y0, float cx, float cy, float x1, float y1)
{
    float a, b, c, d, e, g;
    map(s, x0, y0, &a, &b);
    map(s, cx, cy, &c, &d);
    map(s, x1, y1, &e, &g);
    if (s->invalid)
        return;
    float ddx = a - 2 * c + e, ddy = b - 2 * d + g;
    int n = 1 + (int)sqrtf(sqrtf(ddx * ddx + ddy * ddy) * 3);
    if (n > 16)
        n = 16;
    float px = a, py = b;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        float qx = u * u * a + 2 * u * t * c + t * t * e, qy = u * u * b + 2 * u * t * d + t * t * g;
        acc_line(s, px, py, qx, qy);
        px = qx;
        py = qy;
    }
}

/** @brief Draws the contours of a simple glyph at off. */
static bool simple(const rl_ttf *f, size_t off, size_t end, int16_t ncont, sink *s)
{
    size_t ends = off + 10;
    if ((size_t)ncont * 2 + 2 > end - ends)
        return false;
    uint32_t npts = 1u + u16(f, ends + (size_t)(ncont - 1) * 2);
    if (npts > POINTS_MAX)
        return false;
    size_t p = ends + (size_t)ncont * 2;
    if (u16(f, p) > end - p - 2)
        return false;
    p += 2 + u16(f, p);
    uint8_t *fl = malloc(npts);
    float *xs = malloc(npts * sizeof *xs), *ys = malloc(npts * sizeof *ys);
    bool ok = fl && xs && ys;
    for (uint32_t i = 0; ok && i < npts;) {
        if (p >= end) {
            ok = false;
            break;
        }
        uint8_t v = f->d[p++];
        uint32_t rep = 1;
        if (v & 8) {
            if (p == end) {
                ok = false;
                break;
            }
            rep += f->d[p++];
        }
        if (rep > npts - i) {
            ok = false;
            break;
        }
        while (rep--)
            fl[i++] = v;
    }
    for (unsigned axis = 0; axis < 2 && ok; axis++) {
        int32_t at = 0;
        float *coords = axis ? ys : xs;
        for (uint32_t i = 0; i < npts; i++) {
            bool small = fl[i] & (2u << axis), same = fl[i] & (16u << axis);
            size_t count = small ? 1 : same ? 0 : 2;
            if (count > end - p) {
                ok = false;
                break;
            }
            if (small)
                at += same ? f->d[p] : -f->d[p];
            else if (!same)
                at += s16(f, p);
            p += count;
            if (at < s16(f, off + 2 + axis * 2) || at > s16(f, off + 6 + axis * 2)) {
                ok = false;
                break;
            }
            coords[i] = (float)at;
        }
    }
    uint32_t first = 0;
    for (int32_t c = 0; ok && c < ncont; c++) {
        uint32_t last = u16(f, ends + (size_t)c * 2);
        if (last < first || last >= npts) {
            ok = false;
            break;
        }
        uint32_t n = last - first + 1;
        uint32_t k0 = first;
        while (k0 <= last && !(fl[k0] & 1))
            k0++;
        float sx, sy;
        if (k0 > last) {
            sx = (xs[first] + xs[first + (n > 1)]) / 2;
            sy = (ys[first] + ys[first + (n > 1)]) / 2;
            k0 = first;
        } else {
            sx = xs[k0];
            sy = ys[k0];
        }
        float cx = sx, cy = sy, qx = 0, qy = 0;
        bool have_q = false;
        for (uint32_t j = 1; j <= n; j++) {
            uint32_t k = first + (k0 - first + j) % n;
            float x = xs[k], y = ys[k];
            if (fl[k] & 1) {
                if (have_q)
                    quad(s, cx, cy, qx, qy, x, y);
                else
                    line(s, cx, cy, x, y);
                cx = x;
                cy = y;
                have_q = false;
            } else if (have_q) {
                float mx = (qx + x) / 2, my = (qy + y) / 2;
                quad(s, cx, cy, qx, qy, mx, my);
                cx = mx;
                cy = my;
                qx = x;
                qy = y;
            } else {
                qx = x;
                qy = y;
                have_q = true;
            }
        }
        if (have_q)
            quad(s, cx, cy, qx, qy, sx, sy);
        else if (cx != sx || cy != sy)
            line(s, cx, cy, sx, sy);
        first = last + 1;
    }
    free(fl);
    free(xs);
    free(ys);
    return ok;
}

static bool outline(const rl_ttf *f, uint32_t g, sink *s, int depth)
{
    size_t off, len;
    if (!glyph_span(f, g, &off, &len) || (len && len < 10))
        return false;
    if (!len)
        return true;
    size_t end = off + len;
    int16_t ncont = s16(f, off);
    if (ncont >= 0)
        return ncont == 0 || simple(f, off, end, ncont, s);
    if (depth >= COMPOSITE_DEPTH)
        return false;
    size_t p = off + 10;
    for (;;) {
        if (end - p < 4)
            return false;
        uint16_t flags = u16(f, p), sub = u16(f, p + 2);
        size_t transform = flags & 8 ? 2 : flags & 0x40 ? 4 : flags & 0x80 ? 8 : 0;
        if (end - p < (flags & 1 ? 8u : 6u) + transform)
            return false;
        p += 4;
        float dx, dy;
        if (flags & 1) {
            dx = (float)s16(f, p);
            dy = (float)s16(f, p + 2);
            p += 4;
        } else {
            dx = (float)(int8_t)(p < f->n ? f->d[p] : 0);
            dy = (float)(int8_t)(p + 1 < f->n ? f->d[p + 1] : 0);
            p += 2;
        }
        if (!(flags & 2))
            dx = dy = 0;
        float a = 1, b = 0, c = 0, d = 1;
        if (flags & 8) {
            a = d = (float)s16(f, p) / 16384.0f;
            p += 2;
        } else if (flags & 0x40) {
            a = (float)s16(f, p) / 16384.0f;
            d = (float)s16(f, p + 2) / 16384.0f;
            p += 4;
        } else if (flags & 0x80) {
            a = (float)s16(f, p) / 16384.0f;
            b = (float)s16(f, p + 2) / 16384.0f;
            c = (float)s16(f, p + 4) / 16384.0f;
            d = (float)s16(f, p + 6) / 16384.0f;
            p += 8;
        }
        sink child = *s;
        const float *m = s->m;
        child.m[0] = m[0] * a + m[2] * b;
        child.m[1] = m[1] * a + m[3] * b;
        child.m[2] = m[0] * c + m[2] * d;
        child.m[3] = m[1] * c + m[3] * d;
        child.m[4] = m[0] * dx + m[2] * dy + m[4];
        child.m[5] = m[1] * dx + m[3] * dy + m[5];
        if (!outline(f, sub, &child, depth + 1) || child.invalid)
            return false;
        if (!(flags & 0x20))
            return !(flags & 0x100) || (end - p >= 2 && u16(f, p) <= end - p - 2);
    }
}

static void cubic(sink *s, float x0, float y0, float c1x, float c1y, float c2x, float c2y, float x1, float y1)
{
    float a, b, c, d, e, g, h, i;
    map(s, x0, y0, &a, &b);
    map(s, c1x, c1y, &c, &d);
    map(s, c2x, c2y, &e, &g);
    map(s, x1, y1, &h, &i);
    if (s->invalid)
        return;
    if (s->bounds) {
        grow(s, a, b);
        grow(s, c, d);
        grow(s, e, g);
        grow(s, h, i);
        return;
    }
    float d1x = a - 2 * c + e, d1y = b - 2 * d + g, d2x = c - 2 * e + h, d2y = d - 2 * g + i;
    float dd = fmaxf(sqrtf(d1x * d1x + d1y * d1y), sqrtf(d2x * d2x + d2y * d2y));
    int n = 1 + (int)sqrtf(dd * 4.5f);
    if (n > 24)
        n = 24;
    float px = a, py = b;
    for (int k = 1; k <= n; k++) {
        float t = (float)k / (float)n, u = 1 - t;
        float w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
        float qx = w0 * a + w1 * c + w2 * e + w3 * h, qy = w0 * b + w1 * d + w2 * g + w3 * i;
        acc_line(s, px, py, qx, qy);
        px = qx;
        py = qy;
    }
}

/** @brief The state of a Type 2 charstring run. */
typedef struct cs_run {
    const rl_ttf *f;
    sink *s;
    cff_index gsubrs, subrs;
    float st[48];
    int n;
    int nstems;
    bool width_done, open;
    float x, y, sx, sy;
    int depth;
} cs_run;

static void cs_close(cs_run *r)
{
    if (r->open && (r->x != r->sx || r->y != r->sy))
        line(r->s, r->x, r->y, r->sx, r->sy);
    r->open = false;
}

static void cs_move(cs_run *r, float dx, float dy)
{
    cs_close(r);
    r->x += dx;
    r->y += dy;
    r->sx = r->x;
    r->sy = r->y;
    r->open = true;
}

static void cs_line(cs_run *r, float dx, float dy)
{
    line(r->s, r->x, r->y, r->x + dx, r->y + dy);
    r->x += dx;
    r->y += dy;
}

static void cs_curve(cs_run *r, float a, float b, float c, float d, float e, float g)
{
    float x1 = r->x + a, y1 = r->y + b, x2 = x1 + c, y2 = y1 + d, x3 = x2 + e, y3 = y2 + g;
    cubic(r->s, r->x, r->y, x1, y1, x2, y2, x3, y3);
    r->x = x3;
    r->y = y3;
}

/** @brief The width operand, present when the first stack-clearing operator has one argument too many. */
static void cs_width(cs_run *r, bool odd_means_width)
{
    if (!r->width_done && odd_means_width && r->n > 0) {
        memmove(r->st, r->st + 1, (size_t)(r->n - 1) * sizeof r->st[0]);
        r->n--;
    }
    r->width_done = true;
}

/** @brief Runs the charstring at [p, e); 1 at endchar, 0 at return, -1 on an error. */
static int cs_exec(cs_run *r, size_t p, size_t e)
{
    const rl_ttf *f = r->f;
    if (++r->depth > 10)
        return -1;
    while (p < e) {
        uint8_t b = f->d[p++];
        if (b >= 32 || b == 28) {
            float v;
            if (b == 28) {
                v = (float)(int16_t)u16(f, p);
                p += 2;
            } else if (b <= 246) {
                v = (float)(b - 139);
            } else if (b <= 250) {
                v = (float)((b - 247) * 256 + (p < e ? f->d[p++] : 0) + 108);
            } else if (b <= 254) {
                v = (float)(-(b - 251) * 256 - (p < e ? f->d[p++] : 0) - 108);
            } else {
                v = (float)(int32_t)u32(f, p) / 65536.0f;
                p += 4;
            }
            if (r->n < 48)
                r->st[r->n++] = v;
            continue;
        }
        float *a = r->st;
        int n = r->n;
        switch (b) {
        case 1: /* hstem */
        case 3: /* vstem */
        case 18: /* hstemhm */
        case 23: /* vstemhm */
            cs_width(r, n % 2);
            r->nstems += r->n / 2;
            r->n = 0;
            break;
        case 19: /* hintmask */
        case 20: /* cntrmask */
            cs_width(r, n % 2);
            r->nstems += r->n / 2;
            r->n = 0;
            p += (size_t)(r->nstems + 7) / 8;
            break;
        case 21: /* rmoveto */
            cs_width(r, n > 2);
            cs_move(r, r->st[r->n - 2 >= 0 ? r->n - 2 : 0], r->n >= 2 ? r->st[r->n - 1] : 0);
            r->n = 0;
            break;
        case 22: /* hmoveto */
            cs_width(r, n > 1);
            cs_move(r, r->n ? r->st[r->n - 1] : 0, 0);
            r->n = 0;
            break;
        case 4: /* vmoveto */
            cs_width(r, n > 1);
            cs_move(r, 0, r->n ? r->st[r->n - 1] : 0);
            r->n = 0;
            break;
        case 5: /* rlineto */
            for (int i = 0; i + 1 < n; i += 2)
                cs_line(r, a[i], a[i + 1]);
            r->n = 0;
            break;
        case 6: /* hlineto */
        case 7: /* vlineto */
            for (int i = 0; i < n; i++) {
                bool h = (i % 2 == 0) == (b == 6);
                cs_line(r, h ? a[i] : 0, h ? 0 : a[i]);
            }
            r->n = 0;
            break;
        case 8: /* rrcurveto */
            for (int i = 0; i + 5 < n; i += 6)
                cs_curve(r, a[i], a[i + 1], a[i + 2], a[i + 3], a[i + 4], a[i + 5]);
            r->n = 0;
            break;
        case 24: { /* rcurveline */
            int i = 0;
            for (; i + 5 < n - 2; i += 6)
                cs_curve(r, a[i], a[i + 1], a[i + 2], a[i + 3], a[i + 4], a[i + 5]);
            if (i + 1 < n)
                cs_line(r, a[i], a[i + 1]);
            r->n = 0;
            break;
        }
        case 25: { /* rlinecurve */
            int i = 0;
            for (; i + 1 < n - 6; i += 2)
                cs_line(r, a[i], a[i + 1]);
            if (i + 5 < n)
                cs_curve(r, a[i], a[i + 1], a[i + 2], a[i + 3], a[i + 4], a[i + 5]);
            r->n = 0;
            break;
        }
        case 26: { /* vvcurveto */
            int i = 0;
            float dx1 = 0;
            if (n % 4 == 1)
                dx1 = a[i++];
            for (; i + 3 < n; i += 4, dx1 = 0)
                cs_curve(r, dx1, a[i], a[i + 1], a[i + 2], 0, a[i + 3]);
            r->n = 0;
            break;
        }
        case 27: { /* hhcurveto */
            int i = 0;
            float dy1 = 0;
            if (n % 4 == 1)
                dy1 = a[i++];
            for (; i + 3 < n; i += 4, dy1 = 0)
                cs_curve(r, a[i], dy1, a[i + 1], a[i + 2], a[i + 3], 0);
            r->n = 0;
            break;
        }
        case 30: /* vhcurveto */
        case 31: { /* hvcurveto */
            bool h = b == 31;
            for (int i = 0; i + 3 < n; i += 4, h = !h) {
                float last = n - i == 5 ? a[i + 4] : 0;
                if (h)
                    cs_curve(r, a[i], 0, a[i + 1], a[i + 2], last, a[i + 3]);
                else
                    cs_curve(r, 0, a[i], a[i + 1], a[i + 2], a[i + 3], last);
            }
            r->n = 0;
            break;
        }
        case 10: /* callsubr */
        case 29: { /* callgsubr */
            if (!r->n)
                return -1;
            const cff_index *x = b == 10 ? &r->subrs : &r->gsubrs;
            int32_t i = (int32_t)r->st[--r->n] + cff_bias(x->count);
            size_t so, sn;
            if (i < 0 || !cff_item(f, x, (uint32_t)i, &so, &sn))
                return -1;
            int rc = cs_exec(r, so, so + sn);
            if (rc)
                return rc;
            break;
        }
        case 11: /* return */
            r->depth--;
            return 0;
        case 14: /* endchar */
            cs_width(r, n == 1 || n == 5);
            cs_close(r);
            return 1;
        case 12: {
            uint8_t op = p < e ? f->d[p++] : 0;
            float *v = a;
            if (op == 35 && n >= 12) { /* flex */
                cs_curve(r, v[0], v[1], v[2], v[3], v[4], v[5]);
                cs_curve(r, v[6], v[7], v[8], v[9], v[10], v[11]);
            } else if (op == 34 && n >= 7) { /* hflex */
                float y0 = r->y;
                cs_curve(r, v[0], 0, v[1], v[2], v[3], 0);
                cs_curve(r, v[4], 0, v[5], y0 - r->y, v[6], 0);
            } else if (op == 36 && n >= 9) { /* hflex1 */
                float y0 = r->y;
                cs_curve(r, v[0], v[1], v[2], v[3], v[4], 0);
                cs_curve(r, v[5], 0, v[6], v[7], v[8], y0 - r->y - v[7]);
            } else if (op == 37 && n >= 11) { /* flex1 */
                /* the last point goes back to the start on the axis the curves moved least along */
                float dx = v[0] + v[2] + v[4] + v[6] + v[8], dy = v[1] + v[3] + v[5] + v[7] + v[9];
                bool hz = fabsf(dx) > fabsf(dy);
                cs_curve(r, v[0], v[1], v[2], v[3], v[4], v[5]);
                cs_curve(r, v[6], v[7], v[8], v[9], hz ? v[10] : -dx, hz ? -dy : v[10]);
            }
            r->n = 0;
            break;
        }
        default:
            r->n = 0;
            break;
        }
    }
    r->depth--;
    return 0;
}

static bool cff_outline(const rl_ttf *f, uint32_t g, sink *s)
{
    cs_run r;
    memset(&r, 0, sizeof r);
    r.f = f;
    r.s = s;
    cff_index cs;
    size_t o, n;
    if (!cff_index_at(f, f->charstrings, &cs) || !cff_item(f, &cs, g, &o, &n) ||
        !cff_index_at(f, f->gsubrs, &r.gsubrs))
        return false;
    uint32_t subrs = cff_subrs_for(f, g);
    if (subrs && !cff_index_at(f, subrs, &r.subrs))
        return false;
    int rc = cs_exec(&r, o, o + n);
    cs_close(&r);
    return rc >= 0;
}

bool rl_ttf_render(const rl_ttf *f, uint32_t g, float px, float dx, rl_ttf_bitmap *out)
{
    memset(out, 0, sizeof *out);
    float k = px / (float)f->upem;
    float x0, y0, x1, y1;
    if (f->cff) {
        sink b = { 0 };
        b.bounds = true;
        b.bb[0] = b.bb[1] = 1e30f;
        b.bb[2] = b.bb[3] = -1e30f;
        b.m[0] = b.m[3] = 1;
        if (g >= f->nglyphs || !cff_outline(f, g, &b) || b.invalid || b.bb[0] > b.bb[2])
            return false;
        x0 = b.bb[0] * k + dx;
        y0 = b.bb[1] * k;
        x1 = b.bb[2] * k + dx;
        y1 = b.bb[3] * k;
    } else {
        size_t off, len;
        if (!glyph_span(f, g, &off, &len) || len < 10)
            return false;
        x0 = (float)s16(f, off + 2) * k + dx;
        y0 = (float)s16(f, off + 4) * k;
        x1 = (float)s16(f, off + 6) * k + dx;
        y1 = (float)s16(f, off + 8) * k;
    }
    if (!(x0 >= -1e9f && x0 <= x1 && x1 <= 1e9f && y0 >= -1e9f && y0 <= y1 && y1 <= 1e9f))
        return false;
    int32_t left = (int32_t)floorf(x0), right = (int32_t)ceilf(x1) + 1;
    int32_t top = (int32_t)floorf(-y1), bottom = (int32_t)ceilf(-y0) + 1;
    if (right - left > 4096 || bottom - top > 4096 || right <= left || bottom <= top)
        return false;
    sink s = { 0 };
    s.w = right - left + 2;
    s.h = bottom - top;
    s.acc = calloc((size_t)s.w * (size_t)s.h + 1, sizeof *s.acc);
    if (!s.acc)
        return false;
    s.m[0] = k;
    s.m[3] = -k;
    s.m[4] = dx - (float)left;
    s.m[5] = -(float)top;
    bool ok = f->cff ? cff_outline(f, g, &s) : outline(f, g, &s, 0);
    uint32_t w = (uint32_t)(right - left), h = (uint32_t)s.h;
    uint8_t *bm = ok && !s.invalid ? malloc((size_t)w * h) : NULL;
    if (bm) {
        for (uint32_t y = 0; y < h; y++) {
            float sum = 0;
            const float *row = s.acc + (size_t)y * (size_t)s.w;
            for (uint32_t x = 0; x < w; x++) {
                sum += row[x];
                float a = fabsf(sum);
                bm[(size_t)y * w + x] = (uint8_t)(a >= 1 ? 255 : a * 255 + 0.5f);
            }
        }
    }
    free(s.acc);
    if (!bm)
        return false;
    out->px = bm;
    out->x = left;
    out->y = top;
    out->w = w;
    out->h = h;
    return true;
}
