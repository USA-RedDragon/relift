/**
 * @file gpu_draw.c
 * @brief The GPU's software renderer (ps1.h): whole GP0 commands drawn into
 * the 1024x512 VRAM of 15-bit pixels. Polygons (flat, Gouraud, textured,
 * triangles and quads as two triangles), rectangles, lines and polylines,
 * the VRAM fill, the CPU-to-VRAM, VRAM-to-CPU and VRAM-to-VRAM transfers,
 * 4-bit, 8-bit and 15-bit textures through the texture window, modulation,
 * the four semi-transparency modes, dithering, the drawing area, the
 * drawing offset and the mask bit.
 *
 * Facts: psx-spx "GPU Render Polygon Commands", "GPU Render Line
 * Commands", "GPU Render Rectangle Commands", "GPU Rendering Attributes",
 * "GPU Memory Transfer Commands", "GPU Other Commands" and "GPU (MISC)"
 * (dithering, semi-transparency, modulation).
 *
 * inferred: psx-spx gives the rules but not the arithmetic of rasterizing.
 * Here a pixel (x, y) belongs to a triangle when it is inside its three
 * edges, with pixels on a right or bottom edge left out (psx-spx: polygons
 * exclude their lower-right coordinates); a color or texture coordinate
 * is a plane through the triangle's three values in 1/4096ths, its steps
 * per pixel truncated toward zero, started at the first vertex sent with
 * half a unit added, and rounded down at the pixel (this reproduces every
 * pixel of the ps1-tests gpu/triangle reference image, where exact
 * interpolation rounded to nearest misses 310); a vertex is its 11-bit coordinate plus the drawing offset,
 * sign-extended to 11 bits again; lines step one pixel at a time along
 * their longer axis with the other coordinate rounded to nearest. The
 * ps1-tests GPU reference images are the check on these choices (see the
 * tests).
 */
#include "ps1_int.h"

#include <string.h>

/** @brief psx-spx's 4x4 dither offsets. */
/* coverage: ps1/modes draw.dither */
static const int8_t DITHER[4][4] = {{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};

static int32_t sx11(int32_t v) { return (int32_t)((uint32_t)v << 21) >> 21; }

/** @brief The drawing state a primitive draws with. */
typedef struct draw {
    rl_ps1 *m;
    uint16_t *vram;
    int32_t x1, y1, x2, y2;
    uint32_t page_x, page_y, depth, abr;
    bool dither;
    uint32_t win_mx, win_my, win_ox, win_oy;
    uint32_t clut_x, clut_y;
    bool set_mask, check_mask;
    bool textured, raw, semi, gouraud;
} draw;

static void env(rl_ps1 *m, draw *d, uint32_t cmd)
{
    const ps1_gpu *g = &m->gpu;
    d->m = m;
    d->vram = m->vram;
    d->x1 = (int32_t)(g->env[1] & 0x3FFu);
    d->y1 = (int32_t)((g->env[1] >> 10) & 0x1FFu);
    d->x2 = (int32_t)(g->env[2] & 0x3FFu);
    d->y2 = (int32_t)((g->env[2] >> 10) & 0x1FFu);
    uint32_t tp = g->stat;
    d->page_x = (tp & 0xFu) * 64u;
    d->page_y = ((tp >> 4) & 1u) * 256u;
    d->abr = (tp >> 5) & 3u;
    d->depth = (tp >> 7) & 3u;
    d->dither = (tp >> 9) & 1u;
    uint32_t w = g->env[0];
    /* coverage: ps1/modes draw.texwin */
    d->win_mx = (w & 0x1Fu) * 8u;
    d->win_my = ((w >> 5) & 0x1Fu) * 8u;
    d->win_ox = ((w >> 10) & 0x1Fu) * 8u;
    d->win_oy = ((w >> 15) & 0x1Fu) * 8u;
    d->set_mask = (tp >> 11) & 1u;
    /* coverage: ps1/modes draw.mask */
    d->check_mask = (tp >> 12) & 1u;
    d->textured = (cmd >> 26) & 1u;
    d->raw = (cmd >> 24) & 1u;
    d->semi = (cmd >> 25) & 1u;
    d->gouraud = (cmd >> 28) & 1u;
}

/** @brief A texture page word (a textured polygon's) applied to d. */
static void page(draw *d, uint32_t tp)
{
    d->page_x = (tp & 0xFu) * 64u;
    d->page_y = ((tp >> 4) & 1u) * 256u;
    d->abr = (tp >> 5) & 3u;
    d->depth = (tp >> 7) & 3u;
}

static void clut(draw *d, uint32_t c)
{
    d->clut_x = (c & 0x3Fu) * 16u;
    d->clut_y = (c >> 6) & 0x1FFu;
}

/* coverage: ps1/modes disp.vram */
static uint16_t *at(uint16_t *vram, uint32_t x, uint32_t y) { return &vram[(y & 511u) * 1024u + (x & 1023u)]; }

/** @brief The texel at (u, v) through the texture window, 0 for transparent. */
static uint16_t texel(const draw *d, uint32_t u, uint32_t v)
{
    u &= 0xFFu;
    v &= 0xFFu;
    u = (u & ~d->win_mx) | (d->win_ox & d->win_mx);
    v = (v & ~d->win_my) | (d->win_oy & d->win_my);
    uint32_t y = d->page_y + v;
    switch (d->depth) {
    /* coverage: ps1/modes draw.tex4 */
    case 0: {
        uint16_t w = *at(d->vram, d->page_x + u / 4u, y);
        uint32_t i = (w >> ((u & 3u) * 4u)) & 0xFu;
        return *at(d->vram, d->clut_x + i, d->clut_y);
    }
    /* coverage: ps1/modes draw.tex8 */
    case 1: {
        uint16_t w = *at(d->vram, d->page_x + u / 2u, y);
        uint32_t i = (w >> ((u & 1u) * 8u)) & 0xFFu;
        return *at(d->vram, d->clut_x + i, d->clut_y);
    }
    default:
        /* coverage: ps1/modes draw.tex15 */
        return *at(d->vram, d->page_x + u, y);
    }
}

/**
 * @brief Writes one pixel: r, g, b are 8-bit (untextured or after
 * modulation, up to 255); texel is the texture's 15-bit value with its bit
 * 15 when textured. Dithering, semi-transparency and the mask bit as
 * psx-spx gives them.
 */
static void plot(const draw *d, int32_t x, int32_t y, int32_t r, int32_t g, int32_t b, bool dith, bool semi, uint32_t mask15)
{
    if (x < d->x1 || x > d->x2 || y < d->y1 || y > d->y2)
        return;
    uint16_t *p = at(d->vram, (uint32_t)x, (uint32_t)y);
    if (d->check_mask && (*p & 0x8000u))
        return;
    if (dith) {
        int32_t o = DITHER[y & 3][x & 3];
        r += o;
        g += o;
        b += o;
    }
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    int32_t fr = r >> 3, fg = g >> 3, fb = b >> 3;
    if (semi) {
        int32_t br = *p & 31, bg = (*p >> 5) & 31, bb = (*p >> 10) & 31;
        switch (d->abr) {
        case 0:
            /* coverage: ps1/modes draw.semi0 */
            fr = (br + fr) >> 1;
            fg = (bg + fg) >> 1;
            fb = (bb + fb) >> 1;
            break;
        case 1:
            /* coverage: ps1/modes draw.semi1 */
            fr = br + fr;
            fg = bg + fg;
            fb = bb + fb;
            break;
        case 2:
            /* coverage: ps1/modes draw.semi2 */
            fr = br - fr;
            fg = bg - fg;
            fb = bb - fb;
            break;
        default:
            /* coverage: ps1/modes draw.semi3 */
            fr = br + (fr >> 2);
            fg = bg + (fg >> 2);
            fb = bb + (fb >> 2);
            break;
        }
        fr = fr < 0 ? 0 : fr > 31 ? 31 : fr;
        fg = fg < 0 ? 0 : fg > 31 ? 31 : fg;
        fb = fb < 0 ? 0 : fb > 31 ? 31 : fb;
    }
    *p = (uint16_t)(fr | fg << 5 | fb << 10 | ((d->set_mask ? 0x8000u : 0u) | mask15));
}

/** @brief A pixel of a primitive with color (r, g, b) and, when textured, texture coordinates (u, v). */
static void shade(const draw *d, int32_t x, int32_t y, int32_t r, int32_t g, int32_t b, uint32_t u, uint32_t v, bool poly_dither)
{
    if (x < d->x1 || x > d->x2 || y < d->y1 || y > d->y2)
        return;
    d->m->gpu.drawn++;
    if (!d->textured) {
        plot(d, x, y, r, g, b, poly_dither && d->dither, d->semi, 0);
        return;
    }
    uint16_t t = texel(d, u, v);
    if (t == 0)
        return;
    int32_t tr = t & 31, tg = (t >> 5) & 31, tb = (t >> 10) & 31;
    bool semi = d->semi && (t & 0x8000u);
    if (d->raw) {
        plot(d, x, y, tr << 3, tg << 3, tb << 3, false, semi, t & 0x8000u);
        return;
    }
    plot(d, x, y, (tr * r) >> 4, (tg * g) >> 4, (tb * b) >> 4, poly_dither && d->dither, semi, t & 0x8000u);
}

/** @brief A vertex: position and its attributes. */
typedef struct vtx {
    int32_t x, y;
    int32_t r, g, b;
    int32_t u, v;
} vtx;

static int64_t edge(const vtx *a, const vtx *b, int32_t x, int32_t y)
{
    return (int64_t)(b->x - a->x) * (y - a->y) - (int64_t)(b->y - a->y) * (x - a->x);
}

/** @brief Whether edge a-b is a top or left edge of a triangle wound so its area is positive: pixels on it are drawn. */
static bool top_left(const vtx *a, const vtx *b)
{
    int32_t dy = b->y - a->y, dx = b->x - a->x;
    return dy < 0 || (dy == 0 && dx > 0);
}

/** @brief An attribute's plane over a triangle: its value at the first vertex and its steps per pixel in x and y, in 1/4096ths. */
typedef struct plane {
    int64_t base;
    int64_t dx;
    int64_t dy;
} plane;

static int64_t trunc_div(int64_t n, int64_t d) { return n / d; }

/** @brief The plane of the attribute with values f0, f1, f2 at vertices a, b, c (in the order they were sent). */
static plane make_plane(const vtx *a, const vtx *b, const vtx *c, int32_t f0, int32_t f1, int32_t f2)
{
    int64_t area = (int64_t)(b->x - a->x) * (c->y - a->y) - (int64_t)(b->y - a->y) * (c->x - a->x);
    int64_t nx = (int64_t)(f1 - f0) * (c->y - a->y) - (int64_t)(f2 - f0) * (b->y - a->y);
    int64_t ny = (int64_t)(f2 - f0) * (b->x - a->x) - (int64_t)(f1 - f0) * (c->x - a->x);
    plane p = {((int64_t)f0 << 12) + (1 << 11), trunc_div(nx * 4096, area), trunc_div(ny * 4096, area)};
    return p;
}

/** @brief The attribute at pixel (x, y) of a triangle whose first vertex is a, rounded down. */
static int32_t at_plane(const plane *p, const vtx *a, int32_t x, int32_t y)
{
    int64_t v = p->base + p->dx * (x - a->x) + p->dy * (y - a->y);
    int64_t q = v / 4096;
    if (v % 4096 != 0 && v < 0)
        q--;
    return (int32_t)q;
}

static void triangle(const draw *d, vtx a, vtx b, vtx c)
{
    int32_t minx = a.x, maxx = a.x, miny = a.y, maxy = a.y;
    const vtx *vs[3] = {&a, &b, &c};
    for (int i = 1; i < 3; i++) {
        if (vs[i]->x < minx)
            minx = vs[i]->x;
        if (vs[i]->x > maxx)
            maxx = vs[i]->x;
        if (vs[i]->y < miny)
            miny = vs[i]->y;
        if (vs[i]->y > maxy)
            maxy = vs[i]->y;
    }
    if (maxx - minx >= 1024 || maxy - miny >= 512)
        return;
    int64_t area = edge(&a, &b, c.x, c.y);
    if (area == 0)
        return;
    const vtx first = a;
    plane pr = make_plane(&a, &b, &c, a.r, b.r, c.r), pg = make_plane(&a, &b, &c, a.g, b.g, c.g), pb = make_plane(&a, &b, &c, a.b, b.b, c.b);
    plane pu = make_plane(&a, &b, &c, a.u, b.u, c.u), pv = make_plane(&a, &b, &c, a.v, b.v, c.v);
    if (area < 0) {
        vtx t = b;
        b = c;
        c = t;
        area = -area;
    }
    bool tl0 = top_left(&b, &c), tl1 = top_left(&c, &a), tl2 = top_left(&a, &b);
    if (minx < d->x1)
        minx = d->x1;
    if (miny < d->y1)
        miny = d->y1;
    if (maxx > d->x2 + 1)
        maxx = d->x2 + 1;
    if (maxy > d->y2 + 1)
        maxy = d->y2 + 1;
    bool dith = d->gouraud || (d->textured && !d->raw);
    for (int32_t y = miny; y < maxy; y++) {
        for (int32_t x = minx; x < maxx; x++) {
            int64_t w0 = edge(&b, &c, x, y), w1 = edge(&c, &a, x, y), w2 = edge(&a, &b, x, y);
            if (w0 < 0 || w1 < 0 || w2 < 0)
                continue;
            if ((w0 == 0 && !tl0) || (w1 == 0 && !tl1) || (w2 == 0 && !tl2))
                continue;
            int32_t r = a.r, g = a.g, bl = a.b;
            if (d->gouraud) {
                r = at_plane(&pr, &first, x, y);
                g = at_plane(&pg, &first, x, y);
                bl = at_plane(&pb, &first, x, y);
            }
            uint32_t u = 0, v = 0;
            if (d->textured) {
                u = (uint32_t)at_plane(&pu, &first, x, y);
                v = (uint32_t)at_plane(&pv, &first, x, y);
            }
            shade(d, x, y, r, g, bl, u, v, dith);
        }
    }
}

static void color(vtx *v, uint32_t w)
{
    v->r = (int32_t)(w & 0xFFu);
    v->g = (int32_t)((w >> 8) & 0xFFu);
    v->b = (int32_t)((w >> 16) & 0xFFu);
}

static void pos(const rl_ps1 *m, vtx *v, uint32_t w)
{
    int32_t ox = sx11((int32_t)(m->gpu.env[3] & 0x7FFu));
    int32_t oy = sx11((int32_t)((m->gpu.env[3] >> 11) & 0x7FFu));
    v->x = sx11(sx11((int32_t)(w & 0x7FFu)) + ox);
    v->y = sx11(sx11((int32_t)((w >> 16) & 0x7FFu)) + oy);
}

static void polygon(rl_ps1 *m, const uint32_t *w)
{
    draw d;
    env(m, &d, w[0]);
    uint32_t nv = (w[0] >> 27) & 1u ? 4u : 3u;
    vtx v[4];
    uint32_t i = 1;
    for (uint32_t k = 0; k < nv; k++) {
        if (k == 0)
            color(&v[k], w[0]);
        else if (d.gouraud)
            color(&v[k], w[i++]);
        else
            v[k].r = v[0].r, v[k].g = v[0].g, v[k].b = v[0].b;
        pos(m, &v[k], w[i++]);
        v[k].u = v[k].v = 0;
        if (d.textured) {
            uint32_t uv = w[i++];
            v[k].u = (int32_t)(uv & 0xFFu);
            v[k].v = (int32_t)((uv >> 8) & 0xFFu);
            if (k == 0)
                clut(&d, uv >> 16);
            if (k == 1)
                page(&d, uv >> 16);
        }
    }
    triangle(&d, v[0], v[1], v[2]);
    if (nv == 4)
        triangle(&d, v[1], v[2], v[3]);
}

/** @brief A rectangle at x, y of w by h: textured from (u, v) stepping +1 (or -1 with the flip bits), never dithered. */
static void rect(rl_ps1 *m, const uint32_t *w)
{
    draw d;
    env(m, &d, w[0]);
    uint32_t i = 1;
    vtx v;
    pos(m, &v, w[i++]);
    color(&v, w[0]);
    uint32_t u0 = 0, v0 = 0;
    if (d.textured) {
        uint32_t uv = w[i++];
        u0 = uv & 0xFFu;
        v0 = (uv >> 8) & 0xFFu;
        clut(&d, uv >> 16);
    }
    int32_t ww, hh;
    switch ((w[0] >> 27) & 3u) {
    case 1:
        ww = hh = 1;
        break;
    case 2:
        ww = hh = 8;
        break;
    case 3:
        ww = hh = 16;
        break;
    default:
        ww = (int32_t)(w[i] & 0x3FFu);
        hh = (int32_t)((w[i] >> 16) & 0x1FFu);
        break;
    }
    /* coverage: ps1/modes draw.flip */
    bool fx = m->gpu.flip & 1u, fy = (m->gpu.flip >> 1) & 1u;
    for (int32_t y = 0; y < hh; y++)
        for (int32_t x = 0; x < ww; x++) {
            uint32_t u = fx ? u0 - (uint32_t)x : u0 + (uint32_t)x;
            uint32_t vv = fy ? v0 - (uint32_t)y : v0 + (uint32_t)y;
            shade(&d, v.x + x, v.y + y, v.r, v.g, v.b, u, vv, false);
        }
}

/** @brief num / n rounded to nearest, halves up (n > 0). */
static int32_t rdiv(int64_t num, int32_t n)
{
    int64_t t = 2 * num + n;
    int64_t q = t / (2 * (int64_t)n);
    if (t % (2 * (int64_t)n) != 0 && t < 0)
        q--;
    return (int32_t)q;
}

/** @brief A line from a to b, both ends drawn; colors interpolated along the longer axis. */
static void line(const draw *d, vtx a, vtx b)
{
    int32_t dx = b.x - a.x, dy = b.y - a.y;
    int32_t adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    if (adx >= 1024 || ady >= 512)
        return;
    int32_t n = adx > ady ? adx : ady;
    if (n == 0) {
        shade(d, a.x, a.y, a.r, a.g, a.b, 0, 0, true);
        return;
    }
    for (int32_t k = 0; k <= n; k++) {
        int32_t x = a.x + rdiv((int64_t)dx * k, n);
        int32_t y = a.y + rdiv((int64_t)dy * k, n);
        int32_t r = a.r, g = a.g, bl = a.b;
        if (d->gouraud) {
            r = a.r + (int32_t)((int64_t)(b.r - a.r) * k / n);
            g = a.g + (int32_t)((int64_t)(b.g - a.g) * k / n);
            bl = a.b + (int32_t)((int64_t)(b.b - a.b) * k / n);
        }
        shade(d, x, y, r, g, bl, 0, 0, true);
    }
}

static void lines(rl_ps1 *m, const uint32_t *w, uint32_t n)
{
    draw d;
    env(m, &d, w[0]);
    d.textured = false;
    bool poly = (w[0] >> 27) & 1u;
    uint32_t step = d.gouraud ? 2u : 1u;
    vtx prev;
    color(&prev, w[0]);
    pos(m, &prev, w[1]);
    uint32_t i = 2;
    while (i < n) {
        if (poly && (w[i] & 0xF000F000u) == 0x50005000u)
            break;
        vtx cur = prev;
        if (d.gouraud)
            color(&cur, w[i]);
        if (i + step - 1 >= n)
            break;
        pos(m, &cur, w[i + step - 1]);
        line(&d, prev, cur);
        prev = cur;
        i += step;
        if (!poly)
            break;
    }
}

/** @brief GP0(02h): fill with the 24-bit color made 15-bit, ignoring the drawing area, the offset and the mask; the masking and rounding psx-spx gives. */
static void fill(rl_ps1 *m, const uint32_t *w)
{
    uint32_t x = w[1] & 0x3F0u, y = (w[1] >> 16) & 0x1FFu;
    uint32_t ww = ((w[2] & 0x3FFu) + 0xFu) & ~0xFu, hh = (w[2] >> 16) & 0x1FFu;
    uint16_t c = (uint16_t)(((w[0] >> 3) & 0x1Fu) | ((w[0] >> 11) & 0x1Fu) << 5 | ((w[0] >> 19) & 0x1Fu) << 10);
    for (uint32_t j = 0; j < hh; j++)
        for (uint32_t i = 0; i < ww; i++)
            *at(m->vram, x + i, y + j) = c;
}

/** @brief GP0(80h): VRAM to VRAM, halfword by halfword in row order, with the mask bit. */
static void copy(rl_ps1 *m, const uint32_t *w)
{
    uint32_t sx = w[1] & 0x3FFu, sy = (w[1] >> 16) & 0x1FFu;
    uint32_t dx = w[2] & 0x3FFu, dy = (w[2] >> 16) & 0x1FFu;
    uint32_t ww = ((w[3] - 1u) & 0x3FFu) + 1u, hh = (((w[3] >> 16) - 1u) & 0x1FFu) + 1u;
    bool set = (m->gpu.stat >> 11) & 1u, chk = (m->gpu.stat >> 12) & 1u;
    for (uint32_t j = 0; j < hh; j++)
        for (uint32_t i = 0; i < ww; i++) {
            uint16_t v = *at(m->vram, sx + i, sy + j);
            uint16_t *p = at(m->vram, dx + i, dy + j);
            if (chk && (*p & 0x8000u))
                continue;
            *p = (uint16_t)(v | (set ? 0x8000u : 0u));
        }
}

/**
 * @brief GPU cycles per 1024 pixels by primitive (in CPU cycles), from the
 * ps1-tests gpu/bandwidth hardware log: 400 draws of 320x240 timed in
 * hblanks (NTSC, 2172 CPU cycles each: psx-spx's 3413 video cycles at
 * 11/7 the CPU clock).
 *
 * inferred: the log measures throughput of whole-screen draws only; the
 * rate is taken as per pixel inside the drawing area (the log's 1/4 and
 * 1/2 off-screen quads cost what their visible pixels do, within 1% and
 * 3%), with no per-primitive or per-line setup cost. Gouraud polygons and
 * lines, which the log does not measure, take the flat polygon rates;
 * 4-bit and 8-bit textures the 15-bit rate; textured and semi-transparent
 * together the textured rate (the log's two agree).
 */
enum {
    COST_FILL = 88,
    COST_RECT = 550,
    COST_RECT_SEMI = 829,
    COST_RECT_TEX = 1096,
    COST_POLY = 559,
    COST_POLY_SEMI = 843,
    COST_POLY_TEX = 2891,
    COST_COPY = 1385,
    COST_UPLOAD = 883,
    COST_DOWNLOAD = 1142,
};

void ps1_gpu_busy(rl_ps1 *m, uint64_t pixels, uint32_t per1024)
{
    ps1_gpu *g = &m->gpu;
    uint64_t now = ps1_now(m);
    if (g->busy_until < now)
        g->busy_until = now;
    g->busy_until += (pixels * per1024 + 1023u) / 1024u;
}

void ps1_gpu_draw(rl_ps1 *m, const uint32_t *w, uint32_t n)
{
    uint32_t op = w[0] >> 24;
    bool tex = (op >> 2) & 1u, semi = (op >> 1) & 1u;
    m->gpu.drawn = 0;
    switch (op >> 5) {
    case 1:
        /* coverage: ps1/modes gp0.20-22 gp0.24-27 gp0.28-2A gp0.2C-2F gp0.30-32 gp0.34-37 gp0.38-3A */
        /* coverage: ps1/modes gp0.3C-3F */
        polygon(m, w);
        ps1_gpu_busy(m, m->gpu.drawn, tex ? COST_POLY_TEX : semi ? COST_POLY_SEMI : COST_POLY);
        return;
    case 2:
        /* coverage: ps1/modes gp0.40-42 gp0.50-52 */
        lines(m, w, n);
        ps1_gpu_busy(m, m->gpu.drawn, semi ? COST_POLY_SEMI : COST_POLY);
        return;
    case 3:
        /* coverage: ps1/modes gp0.60-62 gp0.64-67 gp0.68-6A gp0.6C-6F gp0.70-72 gp0.74-77 gp0.78-7A */
        /* coverage: ps1/modes gp0.7C-7F */
        rect(m, w);
        ps1_gpu_busy(m, m->gpu.drawn, tex ? COST_RECT_TEX : semi ? COST_RECT_SEMI : COST_RECT);
        return;
    case 4: {
        /* coverage: ps1/modes gp0.80-9F */
        copy(m, w);
        uint64_t ww = ((w[3] - 1u) & 0x3FFu) + 1u, hh = (((w[3] >> 16) - 1u) & 0x1FFu) + 1u;
        ps1_gpu_busy(m, ww * hh, COST_COPY);
        return;
    }
    default:
        break;
    }
    if (op == 0x02) {
        /* coverage: ps1/modes gp0.02 */
        fill(m, w);
        uint64_t ww = ((w[2] & 0x3FFu) + 0xFu) & ~0xFu, hh = (w[2] >> 16) & 0x1FFu;
        ps1_gpu_busy(m, ww * hh, COST_FILL);
    }
}

void ps1_gpu_upload_begin(rl_ps1 *m, const uint32_t *w)
{
    ps1_gpu *g = &m->gpu;
    g->xfer_x = w[1] & 0x3FFu;
    g->xfer_y = (w[1] >> 16) & 0x1FFu;
    g->xfer_w = ((w[2] - 1u) & 0x3FFu) + 1u;
    g->xfer_h = (((w[2] >> 16) - 1u) & 0x1FFu) + 1u;
    g->xfer_i = 0;
}

/** @brief One halfword of the transfer in progress into VRAM, with the mask bit. */
static void upload_half(rl_ps1 *m, uint16_t v)
{
    ps1_gpu *g = &m->gpu;
    if (g->xfer_i >= g->xfer_w * g->xfer_h)
        return;
    uint32_t x = g->xfer_x + g->xfer_i % g->xfer_w, y = g->xfer_y + g->xfer_i / g->xfer_w;
    g->xfer_i++;
    uint16_t *p = at(m->vram, x, y);
    if (((g->stat >> 12) & 1u) && (*p & 0x8000u))
        return;
    *p = (uint16_t)(v | (((g->stat >> 11) & 1u) ? 0x8000u : 0u));
}

void ps1_gpu_upload(rl_ps1 *m, uint32_t word)
{
    upload_half(m, (uint16_t)word);
    upload_half(m, (uint16_t)(word >> 16));
    ps1_gpu_busy(m, 2, COST_UPLOAD);
}

uint32_t ps1_gpu_download(rl_ps1 *m)
{
    ps1_gpu *g = &m->gpu;
    uint32_t r = 0;
    for (uint32_t k = 0; k < 2; k++) {
        uint32_t i = g->xfer_i++;
        uint32_t x = g->xfer_x + i % g->xfer_w, y = g->xfer_y + i / g->xfer_w;
        r |= (uint32_t)*at(m->vram, x, y) << (16u * k);
    }
    ps1_gpu_busy(m, 2, COST_DOWNLOAD);
    return r;
}

bool rl_ps1_display(const rl_ps1 *m, uint8_t *rgb, uint32_t *w, uint32_t *h)
{
    const ps1_gpu *g = &m->gpu;
    static const uint32_t hres[4] = {256, 320, 512, 640};
    uint32_t width = ((g->stat >> 16) & 1u) ? 368u : hres[(g->stat >> 17) & 3u];
    uint32_t height = ((g->stat >> 19) & 1u) && ((g->stat >> 22) & 1u) ? 480u : 240u;
    *w = width;
    *h = height;
    if (!rgb)
        return true;
    if (g->stat & (1u << 23)) {
        memset(rgb, 0, (size_t)width * height * 3u);
        return false;
    }
    /* coverage: ps1/modes disp.depth15 disp.depth24 */
    bool depth24 = (g->stat >> 21) & 1u;
    /* GP1(06h)/GP1(07h) at present (psx-spx "GP1(06h) - Horizontal Display range", "GP1(07h) - Vertical Display range"):
     * the picture is (x2 - x1) / cycles_per_pix pixels (rounded to a multiple of 4) by y2 - y1 lines (twice that in 480i),
     * placed at (x1 - 260h) / cycles_per_pix, y1 - 16 of the nominal frame, which is black elsewhere. A range never
     * written leaves the corresponding full extent visible. */
    uint32_t x0 = 0, x_end = width, y0 = 0, y_end = height;
    int32_t offx = 0, offy = 0;
    if (g->hrange_written) {
        uint32_t div = ps1_video_dot_div(m), x1 = g->hrange & 0xFFFu, x2 = g->hrange >> 12 & 0xFFFu;
        int32_t off = ((int32_t)x1 - 0x260) / (int32_t)div;
        offx = off;
        uint32_t pw = x2 > x1 ? (((x2 - x1) / div) + 2u) & ~3u : 0u;
        x0 = off > 0 ? (uint32_t)off : 0;
        x_end = (off + (int32_t)pw) > 0 ? (uint32_t)(off + (int32_t)pw) : 0;
        if (x_end > width)
            x_end = width;
    }
    if (g->vrange_written) {
        uint32_t y1 = g->vrange & 0x3FFu, y2 = g->vrange >> 10 & 0x3FFu, mul = height == 480u ? 2u : 1u;
        int32_t off = ((int32_t)y1 - 16) * (int32_t)mul;
        offy = off;
        int32_t end = off + (int32_t)((y2 > y1 ? y2 - y1 : 0u) * mul);
        y0 = off > 0 ? (uint32_t)off : 0;
        y_end = end > 0 ? (uint32_t)end : 0;
        if (y_end > height)
            y_end = height;
    }
    for (uint32_t y = 0; y < height; y++) {
        uint32_t vy = g->disp_y + (uint32_t)((int32_t)y - offy);
        for (uint32_t x = 0; x < width; x++) {
            uint8_t *o = rgb + ((size_t)y * width + x) * 3u;
            if (y < y0 || y >= y_end || x < x0 || x >= x_end) {
                o[0] = o[1] = o[2] = 0;
                continue;
            }
            uint32_t sx = (uint32_t)((int32_t)x - offx);
            if (depth24) {
                uint32_t bx = (g->disp_x * 2u + sx * 3u);
                for (uint32_t k = 0; k < 3; k++) {
                    uint32_t b = bx + k;
                    uint16_t hw = *at((uint16_t *)m->vram, b / 2u, vy);
                    o[k] = (uint8_t)(b & 1u ? hw >> 8 : hw);
                }
                continue;
            }
            /* coverage: ps1/modes disp.hres256 disp.hres320 disp.hres512 disp.hres640 disp.hres368 */
            /* coverage: ps1/modes disp.vres240 disp.vres480 */
            uint16_t c = *at((uint16_t *)m->vram, g->disp_x + sx, vy);
            uint32_t r = c & 31u, gg = (c >> 5) & 31u, b = (c >> 10) & 31u;
            o[0] = (uint8_t)(r << 3 | r >> 2);
            o[1] = (uint8_t)(gg << 3 | gg >> 2);
            o[2] = (uint8_t)(b << 3 | b >> 2);
        }
    }
    return true;
}

const uint16_t *rl_ps1_vram(const rl_ps1 *m)
{
    return m->vram;
}