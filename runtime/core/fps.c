/**
 * @file fps.c
 * @brief The frame counter's measuring and drawing (relift/fps.h, fps_int.h): the card of the approved mockup, a
 * rounded translucent panel in a corner with the rate, the frame time, the graph and the parts, drawn on the
 * overlay canvas the window composes over the picture.
 */
#include "fps_int.h"

#include <relift/fps.h>
#include <relift/settings.h>

#include "core.h"
#include "touchpad_int.h"
#include "warmup_int.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief How often the card's numbers are drawn again (ns). */
#define REDRAW_NS (200ull * 1000000ull)
/** @brief How long a report from a guest layer counts after its last call (ns). */
#define LAPSE_NS (1000ull * 1000000ull)
/** @brief How long a part counts after its last report (ns): a layer that measures every few seconds still shows. */
#define PART_LAPSE_NS (10ull * 1000000000ull)
/** @brief The frame time at the top of the graph (ms). */
#define GRAPH_TOP_MS 33.3f

typedef struct part {
    char name[32];
    float ms;
    uint32_t rgb;
    uint64_t at;
} part;

static struct {
    pthread_mutex_t lock;
    float ms[RL_FPS_HISTORY];
    uint32_t head, count;
    uint64_t last_ns;
    uint32_t in_w, in_h, out_w, out_h;
    char upscaler[32];
    uint64_t render_at;
    part parts[RL_FPS_PARTS];
    rl_tp_canvas cv;
    uint32_t view_w, view_h;
    bool drawn;
    uint64_t drawn_at, drawn_sig, drawn_lay;
} g = { .lock = PTHREAD_MUTEX_INITIALIZER };

static int cmp_f(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

void rl_fps_summarize(const float *ms, uint32_t n, rl_fps_summary *out)
{
    memset(out, 0, sizeof *out);
    if (!ms || !n)
        return;
    if (n > RL_FPS_WINDOW) {
        ms += n - RL_FPS_WINDOW;
        n = RL_FPS_WINDOW;
    }
    float sorted[RL_FPS_WINDOW], sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        sorted[i] = ms[i];
        sum += ms[i];
    }
    qsort(sorted, n, sizeof sorted[0], cmp_f);
    out->frames = n;
    out->fps = sum > 0 ? (float)n * 1000.0f / sum : 0;
    out->median_ms = sorted[n / 2];
    out->slowest_ms = sorted[(uint64_t)n * 99 / 100];
}

void rl_fps_frame(uint64_t now_ns)
{
    pthread_mutex_lock(&g.lock);
    if (g.last_ns && now_ns > g.last_ns) {
        g.ms[g.head] = (float)((double)(now_ns - g.last_ns) * 1e-6);
        g.head = (g.head + 1) % RL_FPS_HISTORY;
        if (g.count < RL_FPS_HISTORY)
            g.count++;
    }
    g.last_ns = now_ns;
    pthread_mutex_unlock(&g.lock);
}

/** @brief The kept frame times, oldest first, into out (lock held); returns how many. */
static uint32_t history(float *out)
{
    uint32_t start = (g.head + RL_FPS_HISTORY - g.count) % RL_FPS_HISTORY;
    for (uint32_t i = 0; i < g.count; i++)
        out[i] = g.ms[(start + i) % RL_FPS_HISTORY];
    return g.count;
}

void rl_fps_get(rl_fps_summary *out)
{
    float h[RL_FPS_HISTORY];
    pthread_mutex_lock(&g.lock);
    uint32_t n = history(h);
    pthread_mutex_unlock(&g.lock);
    rl_fps_summarize(h, n, out);
}

void rl_fps_render(uint32_t in_w, uint32_t in_h, const char *upscaler, uint32_t out_w, uint32_t out_h)
{
    uint64_t now = rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    g.in_w = in_w;
    g.in_h = in_h;
    g.out_w = out_w;
    g.out_h = out_h;
    snprintf(g.upscaler, sizeof g.upscaler, "%s", upscaler ? upscaler : "");
    g.render_at = now;
    pthread_mutex_unlock(&g.lock);
}

void rl_fps_part(uint32_t slot, const char *name, float ms, uint32_t rgb)
{
    if (slot >= RL_FPS_PARTS)
        return;
    uint64_t now = rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    part *p = &g.parts[slot];
    if (!name) {
        memset(p, 0, sizeof *p);
    } else {
        snprintf(p->name, sizeof p->name, "%s", name);
        p->ms = ms;
        p->rgb = rgb;
        p->at = now;
    }
    pthread_mutex_unlock(&g.lock);
}

/** @brief The card's content at one moment: what decides how it looks (lock held). */
typedef struct card {
    uint32_t level;
    bool resolution;
    rl_fps_summary s;
    float graph[RL_FPS_HISTORY];
    uint32_t ngraph;
    float cap_ms;
    part parts[RL_FPS_PARTS];
    uint32_t nparts;
    bool have_render;
    uint32_t in_w, in_h, out_w, out_h;
    char upscaler[32];
} card;

static void gather(card *c, uint64_t now)
{
    c->level = rl_setting_enum("overlay.fps");
    c->resolution = rl_setting_bool("overlay.fps_resolution");
    c->ngraph = history(c->graph);
    rl_fps_summarize(c->graph, c->ngraph, &c->s);
    int64_t cap = rl_setting_int("video.frame_cap");
    c->cap_ms = 1000.0f / (float)(cap > 0 ? cap : 60);
    c->nparts = 0;
    for (uint32_t i = 0; i < RL_FPS_PARTS; i++)
        if (g.parts[i].name[0] && now - g.parts[i].at < PART_LAPSE_NS)
            c->parts[c->nparts++] = g.parts[i];
    c->have_render = c->resolution && g.render_at && now - g.render_at < LAPSE_NS && g.out_w && g.out_h;
    c->in_w = g.in_w;
    c->in_h = g.in_h;
    c->out_w = g.out_w;
    c->out_h = g.out_h;
    memcpy(c->upscaler, g.upscaler, sizeof c->upscaler);
}

/** @brief What a change of the card's numbers looks like, folded to one number: a redraw is due when it changes. */
static uint64_t layout_signature(const card *c)
{
    return (uint64_t)c->level | (uint64_t)c->resolution << 4 | (uint64_t)c->nparts << 8 | (uint64_t)c->have_render << 12 |
           (uint64_t)rl_setting_enum("overlay.fps_corner") << 16 | (uint64_t)(c->ngraph > 1) << 20;
}

static uint64_t signature(const card *c)
{
    uint64_t h = 1469598103934665603ull;
    uint64_t v[] = { c->level, c->resolution, c->ngraph, (uint64_t)lroundf(c->s.fps * 10), (uint64_t)lroundf(c->s.median_ms * 10),
                     (uint64_t)lroundf(c->s.slowest_ms * 10), c->nparts, c->have_render, c->in_w, c->in_h, c->out_w, c->out_h };
    for (size_t i = 0; i < sizeof v / sizeof *v; i++)
        h = (h ^ v[i]) * 1099511628211ull;
    for (uint32_t i = 0; i < c->nparts; i++)
        h = (h ^ (uint64_t)lroundf(c->parts[i].ms * 10)) * 1099511628211ull;
    return h | 1;
}

/** @brief Pixels per card unit: a 1080 pixel high window draws the mockup's size. */
static float unit(uint32_t view_h)
{
    float k = (float)view_h / 1080.0f;
    return k < 0.6f ? 0.6f : k;
}

#define BG 0x14161a
#define TEXT 0xffffff
#define MUTED 0x9aa1ad
#define ACCENT 0x8ab4ff
#define GRID 0x7d838e

/** @brief An upscaler's id as the card names it. */
static const char *pretty(const char *id, char *buf, size_t n)
{
    static const struct {
        const char *id, *name;
    } t[] = { { "fsr1", "FSR 1" }, { "fsr2", "FSR 2" }, { "fsr3", "FSR 3" }, { "taa", "TAA" },
              { "dlss", "DLSS" }, { "sharp_bilinear", "Sharp bilinear" }, { "bilinear", "Bilinear" },
              { "nearest", "Nearest" }, { "lanczos", "Lanczos" }, { "nis", "NIS" }, { "sgsr", "SGSR" }, { "off", "Nothing" }, { "game", "The game's own" } };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (!strcmp(id, t[i].id))
            return t[i].name;
    snprintf(buf, n, "%s", id);
    return buf;
}

static void ms_text(char *out, size_t n, float ms)
{
    snprintf(out, n, "%.1f ms", (double)ms);
}

/** @brief Text right aligned to x with its line box top. */
static void right_text(rl_tp_canvas *cv, float x, float top, float lh, const char *s, float px, uint32_t rgb)
{
    rl_wu_text(cv, x - rl_wu_text_width(s, px, false), top, lh, s, px, false, rgb);
}

/** @brief The card's height for c at unit k. */
static float card_height(const card *c, float k)
{
    float h = 12 * k;
    h += c->level >= 2 ? 54 * k : 46 * k;
    if (c->level >= 3) {
        h += 10 * k + 86 * k;
        if (c->nparts)
            h += 10 * k + (float)c->nparts * 22 * k;
    }
    if (c->have_render)
        h += 12 * k + 3 * 22 * k;
    return h + 6 * k;
}

static void draw_graph(rl_tp_canvas *cv, const card *c, float x0, float y0, float w, float h, float k)
{
    rl_tp_rrect(cv, x0, y0, x0 + w, y0 + h, 8 * k, rl_tp_rgb(0x000000, 0.35f), rl_tp_rgb(0, 0), 0, 1);
    float cap_y = y0 + h - fminf(c->cap_ms / GRAPH_TOP_MS, 1.0f) * h;
    for (float x = x0 + 4 * k; x < x0 + w - 4 * k; x += 8 * k)
        rl_tp_line(cv, x, cap_y, fminf(x + 4 * k, x0 + w - 4 * k), cap_y, 1.0f * k, rl_tp_rgb(GRID, 0.8f));
    char lab[24];
    snprintf(lab, sizeof lab, "%d fps", (int)lroundf(1000.0f / c->cap_ms));
    right_text(cv, x0 + w - 6 * k, cap_y - 17 * k, 16 * k, lab, 13 * k, MUTED);
    if (c->ngraph < 2)
        return;
    float px = 0, py = 0;
    for (uint32_t i = 0; i < c->ngraph; i++) {
        float x = x0 + 4 * k + (w - 8 * k) * (float)(i + RL_FPS_HISTORY - c->ngraph) / (float)(RL_FPS_HISTORY - 1);
        float v = fminf(c->graph[i] / GRAPH_TOP_MS, 1.0f);
        float y = y0 + h - 3 * k - v * (h - 6 * k);
        if (i)
            rl_tp_line(cv, px, py, x, y, 1.1f * k, rl_tp_rgb(TEXT, 0.9f));
        px = x;
        py = y;
    }
}

/** @brief Draws the card with its top left at (x0, y0) and width w. */
static void draw_card(rl_tp_canvas *cv, const card *c, float x0, float y0, float w, float k)
{
    float h = card_height(c, k);
    rl_tp_rrect(cv, x0, y0, x0 + w, y0 + h, 14 * k, rl_tp_rgb(BG, 0.88f), rl_tp_rgb(0xffffff, 0.08f), 1.0f * k, 1);
    float pad = 16 * k, x = x0 + pad, r = x0 + w - pad, y = y0 + 10 * k;
    char buf[48];
    if (c->level >= 1) {
        snprintf(buf, sizeof buf, "%d", (int)lroundf(c->s.fps));
        float nw = rl_wu_text(cv, x, y, 52 * k, buf, 44 * k, false, TEXT);
        rl_wu_text(cv, x + nw + 6 * k, y + 14 * k, 24 * k, "FPS", 20 * k, false, ACCENT);
    }
    if (c->level >= 2 && c->s.frames) {
        ms_text(buf, sizeof buf, c->s.median_ms);
        right_text(cv, r, y + 2 * k, 24 * k, buf, 20 * k, TEXT);
        char low[48];
        snprintf(low, sizeof low, "slowest 1%%: %.1f ms", (double)c->s.slowest_ms);
        right_text(cv, r, y + 28 * k, 20 * k, low, 16 * k, MUTED);
    }
    y += c->level >= 2 ? 54 * k : 46 * k;
    y += 2 * k;
    if (c->level >= 3) {
        y += 8 * k;
        draw_graph(cv, c, x, y, r - x, 80 * k, k);
        y += 86 * k;
        if (c->nparts)
            y += 8 * k;
        for (uint32_t i = 0; i < c->nparts; i++) {
            rl_tp_rrect(cv, x, y + 6 * k, x + 10 * k, y + 16 * k, 3 * k, rl_tp_rgb(c->parts[i].rgb, 1), rl_tp_rgb(0, 0), 0, 1);
            rl_wu_text(cv, x + 18 * k, y, 22 * k, c->parts[i].name, 16 * k, false, 0xd5d9e0);
            ms_text(buf, sizeof buf, c->parts[i].ms);
            right_text(cv, r, y, 22 * k, buf, 16 * k, 0xd5d9e0);
            y += 22 * k;
        }
    }
    if (c->have_render) {
        y += 6 * k;
        rl_tp_line(cv, x, y, r, y, 1 * k, rl_tp_rgb(0xffffff, 0.12f));
        y += 6 * k;
        const char *labels[3] = { "3D drawn at", "Upscaled by", "Shown at" };
        for (int i = 0; i < 3; i++) {
            rl_wu_text(cv, x, y, 22 * k, labels[i], 16 * k, false, MUTED);
            if (i == 0)
                snprintf(buf, sizeof buf, "%u x %u", c->in_w, c->in_h);
            else if (i == 1)
                {
                    char raw[32];
                    snprintf(buf, sizeof buf, "%s", c->upscaler[0] ? pretty(c->upscaler, raw, sizeof raw) : "Nothing");
                }
            else
                snprintf(buf, sizeof buf, "%u x %u", c->out_w, c->out_h);
            right_text(cv, r, y, 22 * k, buf, 16 * k, 0xd5d9e0);
            y += 22 * k;
        }
    }
}

const uint8_t *rl_fps_pixels(uint64_t now_ns, uint32_t view_w, uint32_t view_h, int32_t dirty[4])
{
    (void)now_ns;
    dirty[0] = dirty[1] = dirty[2] = dirty[3] = 0;
    uint64_t now = rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    card c;
    gather(&c, now);
    bool on = c.level >= 1 && view_w && view_h;
    if (!on) {
        bool had = g.drawn;
        g.drawn = false;
        g.drawn_sig = 0;
        if (had && g.cv.px && g.cv.x1 > g.cv.x0) {
            dirty[0] = g.cv.x0;
            dirty[1] = g.cv.y0;
            dirty[2] = g.cv.x1 - g.cv.x0;
            dirty[3] = g.cv.y1 - g.cv.y0;
            rl_tp_clear(&g.cv);
            pthread_mutex_unlock(&g.lock);
            return NULL;
        }
        pthread_mutex_unlock(&g.lock);
        return NULL;
    }
    if (g.view_w != view_w || g.view_h != view_h || !g.cv.px) {
        free(g.cv.px);
        g.cv.px = calloc((size_t)view_w * view_h, 4);
        g.cv.w = g.cv.px ? view_w : 0;
        g.cv.h = g.cv.px ? view_h : 0;
        g.cv.x0 = g.cv.y0 = g.cv.x1 = g.cv.y1 = 0;
        g.view_w = view_w;
        g.view_h = view_h;
        g.drawn = false;
    }
    if (!g.cv.px) {
        pthread_mutex_unlock(&g.lock);
        return NULL;
    }
    uint64_t sig = signature(&c), lay = layout_signature(&c);
    if (!g.drawn || lay != g.drawn_lay || (sig != g.drawn_sig && now - g.drawn_at >= REDRAW_NS)) {
        int32_t old[4] = { g.cv.x0, g.cv.y0, g.cv.x1, g.cv.y1 };
        rl_tp_clear(&g.cv);
        float k = unit(view_h), w = 340 * k, h = card_height(&c, k), m = 16 * k;
        uint32_t corner = rl_setting_enum("overlay.fps_corner");
        float x0 = corner & 1 ? m : (float)view_w - w - m;
        float y0 = corner & 2 ? (float)view_h - h - m : m;
        if (x0 < 0)
            x0 = 0;
        if (y0 < 0)
            y0 = 0;
        draw_card(&g.cv, &c, x0, y0, w, k);
        int32_t nx0 = g.cv.x0, ny0 = g.cv.y0, nx1 = g.cv.x1, ny1 = g.cv.y1;
        if (old[2] > old[0] && old[3] > old[1]) {
            nx0 = nx0 < old[0] ? nx0 : old[0];
            ny0 = ny0 < old[1] ? ny0 : old[1];
            nx1 = nx1 > old[2] ? nx1 : old[2];
            ny1 = ny1 > old[3] ? ny1 : old[3];
        }
        dirty[0] = nx0;
        dirty[1] = ny0;
        dirty[2] = nx1 - nx0;
        dirty[3] = ny1 - ny0;
        g.drawn = true;
        g.drawn_sig = sig;
        g.drawn_lay = lay;
        g.drawn_at = now;
    }
    const uint8_t *px = g.cv.px;
    pthread_mutex_unlock(&g.lock);
    return px;
}

void rl_fps_reset(void)
{
    pthread_mutex_lock(&g.lock);
    g.head = g.count = 0;
    g.last_ns = 0;
    g.render_at = 0;
    memset(g.parts, 0, sizeof g.parts);
    g.drawn = false;
    g.drawn_sig = 0;
    pthread_mutex_unlock(&g.lock);
}

void rl_fps_extent(int32_t out[4])
{
    pthread_mutex_lock(&g.lock);
    bool has = g.drawn && g.cv.x1 > g.cv.x0 && g.cv.y1 > g.cv.y0;
    out[0] = has ? g.cv.x0 : 0;
    out[1] = has ? g.cv.y0 : 0;
    out[2] = has ? g.cv.x1 : 0;
    out[3] = has ? g.cv.y1 : 0;
    pthread_mutex_unlock(&g.lock);
}
