/**
 * @file test_svgr.c
 * @brief The SVG rasterizer (svgr.h): every controller picture against a rsvg-convert rendering (assets/controllers/ref, made
 * by gen.py) within a small tolerance, and the features the pictures use on small drawings with known pixels: fills and
 * rules, strokes and their ends, gradients, clip paths, the style sheet, themes, text, highlights, the fit, and
 * damaged input.
 */
#include "runner.h"

#include <relift/padart.h>
#include <relift/svgr.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct bits {
    const uint8_t *p;
    size_t n, at;
    uint32_t buf;
    int have;
} bits;

static uint32_t take(bits *b, int n)
{
    while (b->have < n) {
        uint32_t byte = b->at < b->n ? b->p[b->at++] : 0;
        b->buf |= byte << b->have;
        b->have += 8;
    }
    uint32_t v = b->buf & ((1u << n) - 1);
    b->buf >>= n;
    b->have -= n;
    return v;
}

typedef struct huff {
    uint16_t count[16], symbol[288];
} huff;

static void huff_build(huff *h, const uint8_t *len, int n)
{
    memset(h, 0, sizeof *h);
    for (int i = 0; i < n; i++)
        h->count[len[i]]++;
    h->count[0] = 0;
    uint16_t offs[16] = { 0 };
    for (int i = 1; i < 16; i++)
        offs[i] = (uint16_t)(offs[i - 1] + h->count[i - 1]);
    for (int i = 0; i < n; i++)
        if (len[i])
            h->symbol[offs[len[i]]++] = (uint16_t)i;
}

static int huff_read(bits *b, const huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= (int)take(b, 1);
        int count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static bool inflate_raw(const uint8_t *src, size_t n, uint8_t *out, size_t cap, size_t *got)
{
    static const uint16_t lbase[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t lext[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t dbase[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t dext[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    bits b = { src, n, 0, 0, 0 };
    size_t o = 0;
    for (;;) {
        uint32_t last = take(&b, 1), type = take(&b, 2);
        if (type == 0) {
            b.buf = 0;
            b.have = 0;
            if (b.at + 4 > b.n)
                return false;
            uint32_t len = b.p[b.at] | (uint32_t)b.p[b.at + 1] << 8;
            b.at += 4;
            if (b.at + len > b.n || o + len > cap)
                return false;
            memcpy(out + o, b.p + b.at, len);
            b.at += len;
            o += len;
        } else if (type == 1 || type == 2) {
            huff lit, dist;
            uint8_t lens[320];
            if (type == 1) {
                for (int i = 0; i < 288; i++)
                    lens[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                huff_build(&lit, lens, 288);
                for (int i = 0; i < 30; i++)
                    lens[i] = 5;
                huff_build(&dist, lens, 30);
            } else {
                static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                int nlen = (int)take(&b, 5) + 257, ndist = (int)take(&b, 5) + 1, ncode = (int)take(&b, 4) + 4;
                memset(lens, 0, sizeof lens);
                for (int i = 0; i < ncode; i++)
                    lens[order[i]] = (uint8_t)take(&b, 3);
                huff cl;
                huff_build(&cl, lens, 19);
                uint8_t all[320] = { 0 };
                int i = 0;
                while (i < nlen + ndist) {
                    int sym = huff_read(&b, &cl);
                    if (sym < 0)
                        return false;
                    if (sym < 16)
                        all[i++] = (uint8_t)sym;
                    else {
                        int rep = sym == 16 ? 3 + (int)take(&b, 2) : sym == 17 ? 3 + (int)take(&b, 3) : 11 + (int)take(&b, 7);
                        uint8_t v = sym == 16 && i ? all[i - 1] : 0;
                        while (rep-- && i < nlen + ndist)
                            all[i++] = v;
                    }
                }
                huff_build(&lit, all, nlen);
                huff_build(&dist, all + nlen, ndist);
            }
            for (;;) {
                int sym = huff_read(&b, &lit);
                if (sym < 0)
                    return false;
                if (sym < 256) {
                    if (o >= cap)
                        return false;
                    out[o++] = (uint8_t)sym;
                } else if (sym == 256)
                    break;
                else {
                    sym -= 257;
                    if (sym >= 29)
                        return false;
                    size_t len = lbase[sym] + take(&b, lext[sym]);
                    int ds = huff_read(&b, &dist);
                    if (ds < 0 || ds >= 30)
                        return false;
                    size_t d = dbase[ds] + take(&b, dext[ds]);
                    if (d > o || o + len > cap)
                        return false;
                    for (size_t k = 0; k < len; k++, o++)
                        out[o] = out[o - d];
                }
            }
        } else
            return false;
        if (last)
            break;
    }
    *got = o;
    return true;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/** @brief Reads an 8-bit RGB PNG into RGB bytes (malloc'd); NULL on any problem. */
static uint8_t *read_png(const char *path, uint32_t *w, uint32_t *h)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *file = malloc((size_t)n);
    uint8_t *idat = malloc((size_t)n);
    if (!file || !idat || fread(file, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(file);
        free(idat);
        return NULL;
    }
    fclose(f);
    size_t ni = 0, at = 8;
    uint32_t pw = 0, ph = 0;
    while (at + 12 <= (size_t)n) {
        uint32_t len = be32(file + at);
        const uint8_t *t = file + at + 4;
        if (!memcmp(t, "IHDR", 4)) {
            pw = be32(t + 4);
            ph = be32(t + 8);
            if (t[12] != 8 || t[13] != 2 || t[16] != 0) {
                free(file);
                free(idat);
                return NULL;
            }
        } else if (!memcmp(t, "IDAT", 4)) {
            memcpy(idat + ni, t + 4, len);
            ni += len;
        }
        at += 12 + len;
    }
    size_t stride = (size_t)pw * 3, raw_cap = (stride + 1) * ph, got = 0;
    uint8_t *raw = malloc(raw_cap), *px = malloc(stride * ph);
    bool ok = raw && px && ni > 6 && inflate_raw(idat + 2, ni - 2, raw, raw_cap, &got) && got == raw_cap;
    for (uint32_t y = 0; ok && y < ph; y++) {
        uint8_t ft = raw[y * (stride + 1)];
        const uint8_t *src = raw + y * (stride + 1) + 1;
        uint8_t *dst = px + y * stride, *up = y ? dst - stride : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= 3 ? dst[x - 3] : 0, b = up ? up[x] : 0, c = x >= 3 && up ? up[x - 3] : 0, v = src[x];
            switch (ft) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: {
                int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                break;
            }
            default: break;
            }
            dst[x] = (uint8_t)v;
        }
    }
    free(file);
    free(idat);
    free(raw);
    if (!ok) {
        free(px);
        return NULL;
    }
    *w = pw;
    *h = ph;
    return px;
}

typedef struct img {
    uint8_t *px;
    uint32_t w, h;
} img;

static img img_new(uint32_t w, uint32_t h, uint32_t rgb)
{
    img i = { malloc((size_t)w * h * 4), w, h };
    for (size_t k = 0; i.px && k < (size_t)w * h; k++) {
        i.px[k * 4] = (uint8_t)(rgb >> 16);
        i.px[k * 4 + 1] = (uint8_t)(rgb >> 8);
        i.px[k * 4 + 2] = (uint8_t)rgb;
        i.px[k * 4 + 3] = 255;
    }
    return i;
}

static const uint8_t *at(const img *i, uint32_t x, uint32_t y) { return i->px + ((size_t)y * i->w + x) * 4; }

static bool near_rgb(const uint8_t *p, uint32_t rgb, int tol)
{
    return abs(p[0] - (int)((rgb >> 16) & 255)) <= tol && abs(p[1] - (int)((rgb >> 8) & 255)) <= tol &&
           abs(p[2] - (int)(rgb & 255)) <= tol;
}

static bool draw(const char *svg, img *i, const rl_svgr_opts *extra)
{
    rl_svgr_opts o = extra ? *extra : (rl_svgr_opts){ 0 };
    o.px = i->px;
    o.w = i->w;
    o.h = i->h;
    return rl_svgr_render(svg, strlen(svg), &o);
}

static bool path_of(char *out, size_t n, const char *name)
{
    const char *file = __FILE__, *slash = strrchr(file, '/');
    int dirn = slash ? (int)(slash - file) : 0;
    return snprintf(out, n, "%.*s%s../../assets/controllers/ref/%s.png", dirn, file, slash ? "/" : "", name) < (int)n;
}

TEST(svgr_draws_every_controller_picture_like_rsvg_convert)
{
    for (unsigned m = 0; m < RL_PAD_MODEL_COUNT; m++) {
        char path[512];
        CHECK(path_of(path, sizeof path, rl_pad_model_name(m)));
        uint32_t rw, rh;
        uint8_t *ref = read_png(path, &rw, &rh);
        if (!ref) {
            fprintf(stderr, "no reference %s\n", path);
            CHECK(ref != NULL);
        }
        size_t len;
        const char *svg = rl_pad_picture(m, &len);
        float vx, vy, vw, vh;
        CHECK(rl_svgr_view_box(svg, len, &vx, &vy, &vw, &vh));
        img i = img_new(rw, rh, 0x808080);
        rl_svgr_opts o = { .scale = (float)rw / vw };
        CHECK(draw(svg, &i, &o));
        double sum = 0;
        size_t big = 0;
        int worst = 0;
        for (size_t k = 0; k < (size_t)rw * rh; k++) {
            int d = 0;
            for (int c = 0; c < 3; c++) {
                int e = abs((int)i.px[k * 4 + (size_t)c] - (int)ref[k * 3 + (size_t)c]);
                sum += e;
                d = e > d ? e : d;
            }
            big += d > 16;
            worst = d > worst ? d : worst;
        }
        double mean = sum / (double)((size_t)rw * rh * 3), frac = (double)big / (double)((size_t)rw * rh);
        if (mean > 0.4 || frac > 0.0005 || worst > 64)
            fprintf(stderr, "%s: mean %.3f, over 16: %.4f%%, worst %d\n", rl_pad_model_name(m), mean, frac * 100, worst);
        CHECK(mean <= 0.4);
        CHECK(frac <= 0.0005);
        CHECK(worst <= 64);
        free(ref);
        free(i.px);
    }
}

#define SVG(body) "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 100'>" body "</svg>"

TEST(svgr_fills_shapes_with_both_rules_and_leaves_the_rest_alone)
{
    img i = img_new(100, 100, 0x000000);
    CHECK(draw(SVG("<rect x='10' y='10' width='30' height='30' fill='#ff0000'/>"
                   "<circle cx='70' cy='25' r='15' fill='#00ff00'/>"
                   "<path d='M10 60H50V90H10ZM20 70H40V80H20Z' fill='#0000ff' fill-rule='evenodd'/>"
                   "<path d='M60 60H90V90H60ZM70 70H80V80H70Z' fill='#ffffff'/>"),
               &i, NULL));
    CHECK(near_rgb(at(&i, 25, 25), 0xff0000, 1));
    CHECK(near_rgb(at(&i, 70, 25), 0x00ff00, 1));
    CHECK(near_rgb(at(&i, 70, 8), 0x000000, 1));
    CHECK(near_rgb(at(&i, 15, 75), 0x0000ff, 1));
    CHECK(near_rgb(at(&i, 30, 75), 0x000000, 1));
    CHECK(near_rgb(at(&i, 65, 75), 0xffffff, 1));
    CHECK(near_rgb(at(&i, 75, 75), 0xffffff, 1));
    CHECK(near_rgb(at(&i, 55, 5), 0x000000, 1));
    free(i.px);
}

TEST(svgr_edges_are_antialiased_with_exact_coverage)
{
    img i = img_new(10, 10, 0x000000);
    rl_svgr_opts o = { .scale = 1 };
    CHECK(draw("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 10 10'><rect x='2.5' y='2' width='5' height='6' fill='#ffffff'/></svg>", &i, &o));
    CHECK(abs(at(&i, 2, 4)[0] - 128) <= 3);
    CHECK(abs(at(&i, 7, 4)[0] - 128) <= 3);
    CHECK_EQ(at(&i, 4, 4)[0], 255);
    CHECK_EQ(at(&i, 1, 4)[0], 0);
    free(i.px);
}

TEST(svgr_strokes_have_butt_square_and_round_ends)
{
    const char *tmpl = "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 100'><path d='M30 50H70' stroke='#ffffff' stroke-width='20' fill='none' stroke-linecap='%s'/></svg>";
    uint32_t px_end[3];
    const char *caps[3] = { "butt", "square", "round" };
    for (int k = 0; k < 3; k++) {
        char svg[300];
        snprintf(svg, sizeof svg, tmpl, caps[k]);
        img i = img_new(100, 100, 0);
        CHECK(draw(svg, &i, NULL));
        CHECK(near_rgb(at(&i, 50, 45), 0xffffff, 1));
        CHECK(near_rgb(at(&i, 50, 35), 0x000000, 1));
        px_end[k] = at(&i, 26, 50)[0];
        if (k == 2) {
            CHECK(at(&i, 22, 50)[0] > 200);
            CHECK(at(&i, 23, 41)[0] < 40);
        }
        free(i.px);
    }
    CHECK(px_end[0] == 0);
    CHECK(px_end[1] == 255);
    CHECK(px_end[2] == 255);
}

TEST(svgr_strokes_join_corners_round_miter_and_bevel)
{
    const char *tmpl = "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 100'><path d='M20 80V40H60' stroke='#ffffff' stroke-width='16' fill='none' stroke-linejoin='%s'/></svg>";
    uint8_t corner[3], inner[3];
    const char *joins[3] = { "miter", "round", "bevel" };
    for (int k = 0; k < 3; k++) {
        char svg[300];
        snprintf(svg, sizeof svg, tmpl, joins[k]);
        img i = img_new(100, 100, 0);
        CHECK(draw(svg, &i, NULL));
        corner[k] = at(&i, 13, 33)[0];
        inner[k] = at(&i, 15, 35)[0];
        CHECK(at(&i, 20, 60)[0] > 250);
        free(i.px);
    }
    CHECK(corner[0] > 240 && inner[0] > 240);
    CHECK(corner[1] < 10 && inner[1] > 240);
    CHECK(corner[2] < 10 && inner[2] < 10);
}

TEST(svgr_paints_linear_gradients_in_both_units_and_stop_opacity)
{
    img i = img_new(100, 100, 0x000000);
    CHECK(draw(SVG("<defs><linearGradient id='g' x1='0' y1='0' x2='1' y2='0'><stop offset='0' stop-color='#ff0000'/>"
                   "<stop offset='1' stop-color='#0000ff'/></linearGradient>"
                   "<linearGradient id='u' gradientUnits='userSpaceOnUse' x1='0' y1='0' x2='0' y2='100'>"
                   "<stop offset='0' stop-color='#ffffff' stop-opacity='1'/><stop offset='1' stop-color='#ffffff' stop-opacity='0'/></linearGradient></defs>"
                   "<rect x='0' y='0' width='100' height='40' fill='url(#g)'/>"
                   "<rect x='0' y='50' width='100' height='50' fill='url(#u)'/>"),
               &i, NULL));
    CHECK(at(&i, 2, 20)[0] > 240 && at(&i, 2, 20)[2] < 15);
    CHECK(at(&i, 97, 20)[2] > 240 && at(&i, 97, 20)[0] < 15);
    CHECK(abs(at(&i, 50, 20)[0] - 128) < 8 && abs(at(&i, 50, 20)[2] - 128) < 8);
    CHECK(abs(at(&i, 50, 52)[0] - 122) < 8);
    CHECK(at(&i, 50, 97)[0] < 25);
    free(i.px);
}

TEST(svgr_clips_to_a_clip_path_and_to_a_group_clip)
{
    img i = img_new(100, 100, 0x000000);
    CHECK(draw(SVG("<defs><clipPath id='c'><circle cx='30' cy='30' r='20'/></clipPath>"
                   "<clipPath id='d'><rect x='50' y='50' width='30' height='30'/></clipPath></defs>"
                   "<rect x='0' y='0' width='100' height='100' fill='#ff0000' clip-path='url(#c)'/>"
                   "<g clip-path='url(#d)'><rect x='0' y='0' width='100' height='100' fill='#00ff00'/></g>"),
               &i, NULL));
    CHECK(near_rgb(at(&i, 30, 30), 0xff0000, 1));
    CHECK(near_rgb(at(&i, 5, 5), 0x000000, 1));
    CHECK(near_rgb(at(&i, 40, 40), 0xff0000, 1));
    CHECK(near_rgb(at(&i, 65, 65), 0x00ff00, 1));
    CHECK(near_rgb(at(&i, 85, 85), 0x000000, 1));
    free(i.px);
}

TEST(svgr_reads_the_style_sheet_inheritance_var_fallbacks_and_inline_style)
{
    img i = img_new(100, 100, 0x000000);
    CHECK(draw("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 100 100' class='a b'>"
               "<style>.a{color:var(--x,#00ff00)} .a .m{fill:currentColor} .a .m.n{fill:var(--y,#ff8000)} .z{opacity:0}"
               " .a, .q{stroke:none}</style>"
               "<g><rect class='m' x='0' y='0' width='30' height='30'/>"
               "<rect class='m n' x='40' y='0' width='30' height='30'/>"
               "<rect class='m z' x='0' y='40' width='30' height='30'/>"
               "<rect class='m' x='40' y='40' width='30' height='30' style='fill:#0000ff'/>"
               "<rect class='m' x='0' y='80' width='30' height='20' fill='#ff00ff'/></g></svg>",
               &i, NULL));
    CHECK(near_rgb(at(&i, 15, 15), 0x00ff00, 1));
    CHECK(near_rgb(at(&i, 55, 15), 0xff8000, 1));
    CHECK(near_rgb(at(&i, 15, 55), 0x000000, 1));
    CHECK(near_rgb(at(&i, 55, 55), 0x0000ff, 1));
    CHECK(near_rgb(at(&i, 15, 90), 0x00ff00, 1));
    free(i.px);
}

TEST(svgr_applies_transforms_and_the_fit_of_the_view_box)
{
    img i = img_new(200, 100, 0x000000);
    CHECK(draw("<svg xmlns='http://www.w3.org/2000/svg' viewBox='10 20 50 50'><g transform='translate(10 20) scale(2)'>"
               "<rect x='0' y='0' width='10' height='10' fill='#ffffff'/></g></svg>",
               &i, NULL));
    CHECK(near_rgb(at(&i, 55, 5), 0xffffff, 1));
    CHECK(near_rgb(at(&i, 85, 35), 0xffffff, 1));
    CHECK(near_rgb(at(&i, 95, 35), 0x000000, 1));
    CHECK(near_rgb(at(&i, 45, 5), 0x000000, 1));
    img j = img_new(100, 100, 0);
    rl_svgr_opts o = { .ox = 30, .oy = 10, .scale = 2 };
    CHECK(draw("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 10 10'><rect width='10' height='10' fill='#fff'/></svg>", &j, &o));
    CHECK(near_rgb(at(&j, 31, 11), 0xffffff, 1));
    CHECK(near_rgb(at(&j, 49, 29), 0xffffff, 1));
    CHECK(near_rgb(at(&j, 51, 15), 0x000000, 1));
    CHECK(near_rgb(at(&j, 29, 15), 0x000000, 1));
    free(i.px);
    free(j.px);
}

TEST(svgr_flattens_arcs_and_curves_into_the_right_shapes)
{
    img i = img_new(100, 100, 0);
    CHECK(draw(SVG("<path d='M20 50A30 30 0 1 1 80 50A30 30 0 1 1 20 50Z' fill='#fff'/>"), &i, NULL));
    CHECK(near_rgb(at(&i, 50, 50), 0xffffff, 1));
    CHECK(near_rgb(at(&i, 50, 22), 0xffffff, 2));
    CHECK(near_rgb(at(&i, 50, 15), 0x000000, 2));
    CHECK(near_rgb(at(&i, 25, 25), 0x000000, 2));
    img j = img_new(100, 100, 0);
    CHECK(draw(SVG("<path d='M10 90C10 10 90 10 90 90Z m0 0 q0 0 0 0' fill='#fff'/>"), &j, NULL));
    CHECK(near_rgb(at(&j, 50, 80), 0xffffff, 1));
    CHECK(near_rgb(at(&j, 50, 10), 0x000000, 1));
    CHECK(near_rgb(at(&j, 12, 30), 0x000000, 1));
    free(i.px);
    free(j.px);
}

typedef struct tlog {
    int n;
    char first[32];
    int anchor;
    float px;
    uint32_t rgb;
    bool bold;
} tlog;

static void on_text(void *u, float x, float cy, float px, int anchor, const char *s, uint32_t rgb, float alpha, bool bold)
{
    tlog *t = u;
    (void)x;
    (void)cy;
    (void)alpha;
    if (!t->n++) {
        snprintf(t->first, sizeof t->first, "%s", s);
        t->anchor = anchor;
        t->px = px;
        t->rgb = rgb;
        t->bold = bold;
    }
}

TEST(svgr_hands_text_to_the_callback_and_skips_it_without_one)
{
    size_t len;
    const char *svg = rl_pad_picture(RL_PAD_KBM, &len);
    img i = img_new(400, 120, 0);
    tlog t = { 0 };
    rl_svgr_opts o = { .text = on_text, .user = &t };
    CHECK(draw(svg, &i, &o));
    CHECK(t.n >= 100);
    CHECK(!strcmp(t.first, "Esc"));
    CHECK_EQ(t.anchor, RL_SVGR_TEXT_MIDDLE);
    CHECK(t.px > 1 && t.px < 40);
    CHECK(t.bold);
    img j = img_new(400, 120, 0);
    CHECK(draw(svg, &j, NULL));
    free(i.px);
    free(j.px);
}

TEST(svgr_highlights_one_control_and_leaves_the_rest_of_the_picture_alone)
{
    size_t len;
    const char *svg = rl_pad_picture(RL_PAD_XBOXONE, &len);
    float vx, vy, vw, vh;
    CHECK(rl_svgr_view_box(svg, len, &vx, &vy, &vw, &vh));
    uint32_t w = 480, h = (uint32_t)ceilf(480 * vh / vw);
    img base = img_new(w, h, 0x202020), hl = img_new(w, h, 0x202020);
    rl_svgr_opts o = { .scale = (float)w / vw };
    CHECK(draw(svg, &base, &o));
    memcpy(hl.px, base.px, (size_t)w * h * 4);
    rl_svgr_opts t = o;
    t.only = "ctl-a";
    t.tint_rgb = 0x4a8cf0;
    t.tint_alpha = 0.4f;
    t.tint_stroke = 1.2f;
    CHECK(draw(svg, &hl, &t));
    const rl_pad_control *a = rl_pad_control_find(RL_PAD_XBOXONE, "a");
    CHECK(a && a->has_hit);
    float s = o.scale;
    int x0 = (int)((a->x0 - vx) * s) - 8, x1 = (int)((a->x1 - vx) * s) + 8, y0 = (int)((a->y0 - vy) * s) - 8,
        y1 = (int)((a->y1 - vy) * s) + 8;
    size_t inside = 0, outside = 0;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            bool in = (int)x >= x0 && (int)x <= x1 && (int)y >= y0 && (int)y <= y1;
            bool same = !memcmp(at(&base, x, y), at(&hl, x, y), 4);
            if (in && !same)
                inside++;
            if (!in && !same)
                outside++;
        }
    CHECK(inside > 400);
    CHECK_EQ(outside, 0);
    int cx = (int)((a->ax - vx) * s), cy = (int)((a->ay - vy) * s), ring = (int)((a->x1 - a->x0) * s / 2);
    CHECK(near_rgb(at(&hl, (uint32_t)(cx + ring), (uint32_t)cy), 0x4a8cf0, 70));
    free(base.px);
    free(hl.px);
}

TEST(svgr_a_ring_only_highlight_keeps_the_control_in_its_own_colors)
{
    size_t len;
    const char *svg = rl_pad_picture(RL_PAD_XBOXONE, &len);
    float vx, vy, vw, vh;
    CHECK(rl_svgr_view_box(svg, len, &vx, &vy, &vw, &vh));
    uint32_t w = 480, h = (uint32_t)ceilf(480 * vh / vw);
    img base = img_new(w, h, 0x202020), hl = img_new(w, h, 0x202020);
    rl_svgr_opts o = { .scale = (float)w / vw };
    CHECK(draw(svg, &base, &o));
    memcpy(hl.px, base.px, (size_t)w * h * 4);
    rl_svgr_opts t = o;
    t.only = "ctl-a";
    t.tint_rgb = 0x4a8cf0;
    t.tint_alpha = 0;
    t.tint_stroke = 1.2f;
    CHECK(draw(svg, &hl, &t));
    const rl_pad_control *a = rl_pad_control_find(RL_PAD_XBOXONE, "a");
    CHECK(a && a->has_hit);
    float s = o.scale;
    int cx = (int)((a->ax - vx) * s), cy = (int)((a->ay - vy) * s), ring = (int)((a->x1 - a->x0) * s / 2);
    for (int dy = -ring / 2; dy <= ring / 2; dy++)
        for (int dx = -ring / 2; dx <= ring / 2; dx++)
            CHECK(!memcmp(at(&base, (uint32_t)(cx + dx), (uint32_t)(cy + dy)), at(&hl, (uint32_t)(cx + dx), (uint32_t)(cy + dy)), 4));
    CHECK(near_rgb(at(&hl, (uint32_t)(cx + ring), (uint32_t)cy), 0x4a8cf0, 70));
    free(base.px);
    free(hl.px);
}

TEST(svgr_a_theme_token_changes_the_color_it_names)
{
    size_t len;
    const char *svg = rl_pad_picture(RL_PAD_XBOXONE, &len);
    float vx, vy, vw, vh;
    CHECK(rl_svgr_view_box(svg, len, &vx, &vy, &vw, &vh));
    uint32_t w = 320, h = (uint32_t)ceilf(320 * vh / vw);
    rl_svgr_opts o = { .scale = (float)w / vw };
    img plain = img_new(w, h, 0x000000), themed = img_new(w, h, 0x000000);
    CHECK(draw(svg, &plain, &o));
    const rl_pad_token tok[] = { { "body", "#a02020" } };
    size_t tl = 0;
    char *tsvg = rl_pad_svg(RL_PAD_XBOXONE, tok, 1, &tl);
    CHECK(tsvg != NULL);
    rl_svgr_opts o2 = o;
    o2.px = themed.px;
    o2.w = w;
    o2.h = h;
    CHECK(rl_svgr_render(tsvg, tl, &o2));
    free(tsvg);
    uint32_t px = (uint32_t)((76 - vx) * o.scale), py = (uint32_t)((70 - vy) * o.scale);
    CHECK(near_rgb(at(&plain, px, py), 0xf5f5f5, 40));
    CHECK(at(&themed, px, py)[0] > 120 && at(&themed, px, py)[1] < 90);
    free(plain.px);
    free(themed.px);
}

TEST(svgr_survives_damaged_and_hostile_input)
{
    img i = img_new(64, 64, 0x112233);
    static const char *const bad[] = {
        "",
        "not svg at all",
        "<svg",
        "<svg viewBox='0 0 0 0'></svg>",
        "<svg viewBox='0 0 10 10'><path d='M'/></svg>",
        "<svg viewBox='0 0 10 10'><path d='M1 1L'/><path d='Q1'/><path d='A1 1 0 5 5 1 1'/></svg>",
        "<svg viewBox='0 0 10 10'><style>.a{fill:</style><rect class='a' width='5' height='5'/></svg>",
        "<svg viewBox='0 0 10 10'><style>{}{{ .a .b .c .d .e .f{x:y} </style></svg>",
        "<svg viewBox='0 0 10 10'><rect width='1e9' height='1e9' fill='red'/><circle r='1e9' cx='1e9'/></svg>",
        "<svg viewBox='0 0 10 10'><rect width='5' height='5' fill='url(#nope)' clip-path='url(#nope)'/></svg>",
        "<svg viewBox='0 0 10 10'><g><g><g><rect width='5' height='5' fill='red'",
        "<svg viewBox='0 0 10 10'><path d='M0 0 L1e38 1e38 L-1e38 5 Z' fill='red' stroke='blue' stroke-width='3'/></svg>",
    };
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++)
        (void)draw(bad[k], &i, NULL);
    rl_svgr_opts none = { 0 };
    CHECK(!rl_svgr_render(NULL, 0, &none));
    CHECK(!rl_svgr_render("<svg viewBox='0 0 1 1'/>", 24, &none));
    CHECK(!rl_svgr_render("", 0, NULL));
    float a, b, c, d;
    CHECK(!rl_svgr_view_box("<svg></svg>", 11, &a, &b, &c, &d));
    CHECK(rl_svgr_view_box("<svg viewBox='1 2 3 4'/>", 24, &a, &b, &c, &d));
    CHECK(a == 1 && b == 2 && c == 3 && d == 4);
    free(i.px);
}
