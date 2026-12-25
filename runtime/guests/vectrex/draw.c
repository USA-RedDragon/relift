/**
 * @file draw.c
 * @brief The software line renderer for the Vectrex beam's segments; see
 * draw.h. Each segment is stamped as a distance-shaped, anti-aliased line with
 * round ends into a float plane; Glow and Phosphor blur that plane three times
 * with a box filter (a Gaussian to within a few percent) for the halo.
 */
#include "draw.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <relift/settings.h>

#define TUBE_PIXELS 300.0
#define SHARP_WIDTH 1.2
#define GLOW_WIDTH 1.4
#define HALO_SIGMA 3.0
#define HALO_GAIN 2.2
#define FADE_FRAMES 0.45
#define DWELL_MAX 2.5
#define DWELL_BASE 0.6
#define DWELL_PER_CLOCK 20.0
#define MIN_SIDE 16u

static const char *const g_names[VECTREX_STYLE_COUNT] = {"sharp", "glow", "phosphor"};
static const char *const g_labels[VECTREX_STYLE_COUNT] = {"Sharp", "Glow", "Phosphor"};
static const char *const g_help[VECTREX_STYLE_COUNT] = {
    "Thin lines, as bright as the beam was",
    "Sharp lines with a soft halo; dots and corners where the beam lingers shine more",
    "Glow, and lines fade after the beam has passed",
};

static const rl_setting_def g_defs[] = {
    {
        .key = VECTREX_STYLE_KEY,
        .type = RL_SETTING_ENUM,
        .label = "Vector style",
        .description = "How the lines the beam draws look. sharp: thin lines at the brightness of the beam; glow: "
                       "the same with a soft halo, where the beam lingers shining more; phosphor: glow, with lines "
                       "fading after the beam has passed",
        .env = "RELIFT_VECTREX_STYLE",
        .apply = RL_APPLY_LIVE,
        .def_int = VECTREX_STYLE_GLOW,
        .choices = g_names,
        .nchoices = VECTREX_STYLE_COUNT,
        .page = "Picture",
        .order = 10,
        .help = "How the lines of the picture look",
        .choice_labels = g_labels,
        .choice_help = g_help,
    },
};

void vectrex_draw_declare_settings(void)
{
    rl_settings_declare_runtime();
    rl_settings_declare(g_defs, sizeof g_defs / sizeof g_defs[0]);
}

vectrex_style vectrex_draw_style(void)
{
    uint32_t v = rl_setting_enum(VECTREX_STYLE_KEY);
    return v < VECTREX_STYLE_COUNT ? (vectrex_style)v : VECTREX_STYLE_GLOW;
}

int vectrex_draw_init(vectrex_draw *d, uint32_t w, uint32_t h)
{
    memset(d, 0, sizeof *d);
    if (w < MIN_SIDE || h < MIN_SIDE || w > 16384u || h > 16384u)
        return -1;
    size_t n = (size_t)w * h;
    d->w = w;
    d->h = h;
    d->field = calloc(n, sizeof(float));
    d->scratch = calloc(n, sizeof(float));
    d->halo = calloc(n, sizeof(float));
    d->persist = calloc(n, sizeof(float));
    if (!d->field || !d->scratch || !d->halo || !d->persist) {
        vectrex_draw_free(d);
        return -1;
    }
    return 0;
}

void vectrex_draw_free(vectrex_draw *d)
{
    free(d->field);
    free(d->scratch);
    free(d->halo);
    free(d->persist);
    memset(d, 0, sizeof *d);
}

void vectrex_draw_reset(vectrex_draw *d)
{
    if (d->persist)
        memset(d->persist, 0, (size_t)d->w * d->h * sizeof(float));
    d->phosphor_live = 0;
}

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void stamp(float *plane, uint32_t w, uint32_t h, double x0, double y0, double x1, double y1, double width,
                  double level, int additive)
{
    double dx = x1 - x0, dy = y1 - y0;
    int steep = fabs(dy) > fabs(dx);
    double a0 = steep ? y0 : x0, b0 = steep ? x0 : y0;
    double da = steep ? dy : dx, db = steep ? dx : dy;
    double slope = fabs(da) > 1e-9 ? fabs(db / da) : 0.0;
    double len2 = dx * dx + dy * dy;
    double reach = width / 2 + 0.5;
    double span = reach * sqrt(1.0 + slope * slope) + 1.0;
    double amin = fmin(a0, a0 + da) - reach, amax = fmax(a0, a0 + da) + reach;
    uint32_t amaxpix = steep ? h : w, bmaxpix = steep ? w : h;
    int64_t m0 = (int64_t)floor(amin), m1 = (int64_t)ceil(amax);
    if (m0 < 0)
        m0 = 0;
    if (m1 > (int64_t)amaxpix - 1)
        m1 = (int64_t)amaxpix - 1;
    for (int64_t m = m0; m <= m1; m++) {
        double ac = (double)m + 0.5;
        double t = fabs(da) > 1e-9 ? clamp01((ac - a0) / da) : 0.0;
        double bc = b0 + t * db;
        int64_t n0 = (int64_t)floor(bc - span), n1 = (int64_t)ceil(bc + span);
        if (n0 < 0)
            n0 = 0;
        if (n1 > (int64_t)bmaxpix - 1)
            n1 = (int64_t)bmaxpix - 1;
        for (int64_t k = n0; k <= n1; k++) {
            double px = steep ? (double)k + 0.5 : ac, py = steep ? ac : (double)k + 0.5;
            double u = len2 > 1e-12 ? clamp01(((px - x0) * dx + (py - y0) * dy) / len2) : 0.0;
            double ex = px - (x0 + u * dx), ey = py - (y0 + u * dy);
            double cov = clamp01(width / 2 + 0.5 - sqrt(ex * ex + ey * ey));
            if (cov <= 0)
                continue;
            float *p = &plane[(steep ? (size_t)m * w + (size_t)k : (size_t)k * w + (size_t)m)];
            double v = cov * level;
            if (additive)
                *p += (float)v;
            else
                *p += (float)(v - *p * v);
        }
    }
}

static void box_rows(const float *src, float *dst, uint32_t w, uint32_t h, int r)
{
    float inv = 1.0f / (float)(2 * r + 1);
    for (uint32_t y = 0; y < h; y++) {
        const float *s = src + (size_t)y * w;
        float *o = dst + (size_t)y * w;
        float acc = 0;
        for (int i = 0; i <= r && (uint32_t)i < w; i++)
            acc += s[i];
        for (uint32_t x = 0; x < w; x++) {
            o[x] = acc * inv;
            int64_t add = (int64_t)x + r + 1, sub = (int64_t)x - r;
            if (add < (int64_t)w)
                acc += s[add];
            if (sub >= 0)
                acc -= s[sub];
        }
    }
}

static void box_cols(const float *src, float *dst, uint32_t w, uint32_t h, int r)
{
    float inv = 1.0f / (float)(2 * r + 1);
    for (uint32_t x = 0; x < w; x++) {
        float acc = 0;
        for (int i = 0; i <= r && (uint32_t)i < h; i++)
            acc += src[(size_t)i * w + x];
        for (uint32_t y = 0; y < h; y++) {
            dst[(size_t)y * w + x] = acc * inv;
            int64_t add = (int64_t)y + r + 1, sub = (int64_t)y - r;
            if (add < (int64_t)h)
                acc += src[(size_t)add * w + x];
            if (sub >= 0)
                acc -= src[(size_t)sub * w + x];
        }
    }
}

static void blur(vectrex_draw *d, const float *src, double sigma)
{
    int r = (int)lround((sqrt(4.0 * sigma * sigma + 1.0) - 1.0) / 2.0);
    if (r < 1)
        r = 1;
    size_t n = (size_t)d->w * d->h;
    memcpy(d->halo, src, n * sizeof(float));
    for (int pass = 0; pass < 3; pass++) {
        box_rows(d->halo, d->scratch, d->w, d->h, r);
        box_cols(d->scratch, d->halo, d->w, d->h, r);
    }
}

static uint8_t to_byte(double v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5); }

void vectrex_draw_render(vectrex_draw *d, vectrex_style style, const vectrex_segment *segs, size_t n, uint64_t frame_end,
                         uint64_t frame_ticks, uint8_t *rgb)
{
    if (style >= VECTREX_STYLE_COUNT)
        style = VECTREX_STYLE_GLOW;
    size_t px = (size_t)d->w * d->h;
    double scale = (double)d->w / TUBE_PIXELS;
    if (scale < 1.0 / 3.0)
        scale = 1.0 / 3.0;
    int phosphor = style == VECTREX_STYLE_PHOSPHOR;
    int additive = style != VECTREX_STYLE_SHARP;
    double width = (style == VECTREX_STYLE_SHARP ? SHARP_WIDTH : GLOW_WIDTH) * scale;
    if (width < 1.0)
        width = 1.0;

    if (!phosphor && d->phosphor_live)
        vectrex_draw_reset(d);
    if (phosphor && frame_ticks == 0 && n) {
        uint64_t lo = segs[0].start, hi = segs[0].end;
        for (size_t i = 1; i < n; i++) {
            if (segs[i].start < lo)
                lo = segs[i].start;
            if (segs[i].end > hi)
                hi = segs[i].end;
        }
        frame_ticks = hi - lo;
        if (frame_end == 0)
            frame_end = hi;
    }
    double tau = FADE_FRAMES * (double)frame_ticks;

    memset(d->field, 0, px * sizeof(float));
    double hw = (double)d->w / 2.0, hh = (double)d->h / 2.0;
    for (size_t i = 0; i < n; i++) {
        const vectrex_segment *s = &segs[i];
        if (!s->brightness)
            continue;
        double x0 = hw + (double)s->x0 * hw / VECTREX_SCREEN_HALF_W, y0 = hh - (double)s->y0 * hh / VECTREX_SCREEN_HALF_H;
        double x1 = hw + (double)s->x1 * hw / VECTREX_SCREEN_HALF_W, y1 = hh - (double)s->y1 * hh / VECTREX_SCREEN_HALF_H;
        double len = hypot(x1 - x0, y1 - y0);
        double level = (double)s->brightness / 127.0;
        if (len < 1.0) {
            double dwell = (double)(s->end - s->start) / VECTREX_TICKS_PER_CLOCK;
            double boost = DWELL_BASE + dwell / DWELL_PER_CLOCK;
            level *= boost < DWELL_MAX ? boost : DWELL_MAX;
        }
        if (level > 1.0)
            level = 1.0;
        if (phosphor && tau > 0) {
            double age = frame_end > s->end ? (double)(frame_end - s->end) : 0.0;
            level *= exp(-age / tau);
        }
        stamp(d->field, d->w, d->h, x0, y0, x1, y1, width, level, additive);
    }

    const float *shown = d->field;
    if (phosphor) {
        float keep = (float)exp(-1.0 / FADE_FRAMES);
        for (size_t i = 0; i < px; i++)
            d->persist[i] = d->persist[i] * keep + d->field[i];
        d->phosphor_live = 1;
        shown = d->persist;
    }
    if (style != VECTREX_STYLE_SHARP)
        blur(d, shown, HALO_SIGMA * scale);

    for (size_t i = 0; i < px; i++) {
        double core = clamp01(shown[i]);
        double r = core * 235.0, g = core * 245.0, b = core * 255.0;
        if (style != VECTREX_STYLE_SHARP) {
            double h = clamp01(d->halo[i] * HALO_GAIN);
            r += h * 170.0;
            g += h * 210.0;
            b += h * 255.0;
        }
        rgb[i * 3] = to_byte(r);
        rgb[i * 3 + 1] = to_byte(g);
        rgb[i * 3 + 2] = to_byte(b);
    }
}

void vectrex_draw_frame(vectrex_draw *d, const vectrex_segment *segs, size_t n, uint64_t frame_end, uint64_t frame_ticks,
                        uint8_t *rgb)
{
    vectrex_draw_render(d, vectrex_draw_style(), segs, n, frame_end, frame_ticks, rgb);
}
