/**
 * @file menu_draw.c
 * @brief The menu's default presenter (menu_int.h): the pause sheet and the settings screen drawn on the compile
 * screen's canvas in the approved mockups' units (.work/design/desktop-settings: two panes on a landscape window, a
 * list of pages on a portrait phone).
 */
#include "menu_int.h"

#include <relift/settings.h>

#include "core.h"
#include "warmup_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HITS_MAX 256

typedef rl_menu_row row;
typedef rl_menu_pitem pitem;

typedef struct hit {
    float x0, y0, x1, y1;
    int kind, index;
} hit;

/** @brief The model being drawn (set by each entry point; the model's lock is held). */
static rl_menu_model *M;
/** @brief The hits of the last drawing. */
static hit g_hits[HITS_MAX];
static int g_nhits;
/** @brief Hint lines the pause sheet drew under its card last (0 with no keyboard), for tests. */
static int g_pause_hint_lines;

static bool focusable(const row *r) { return rl_menu_row_focusable(r); }
static int pause_items(pitem *it) { return rl_menu_pause_items(M, it); }
static int pages(const char *names[], int max) { return rl_menu_pages(names, max); }
static const char *page_title(const char *p) { return rl_menu_page_title(p); }
static const char *sub_of(const char *p) { return rl_menu_page_sub(p); }

/* ---- look */

/** @brief The approved mockups' colors (gpu-driver widgets), dark and light. */
typedef struct pal {
    uint32_t bg, card, card2, sub, acc, line, text, amber, green, onacc, onamber, ongreen, dialog, body, track, pic;
} pal;

static const pal k_dark = { 0x14161a, 0x1e2127, 0x2b2e35, 0x9aa1ad, 0x8ab4ff, 0x2f333b, 0xffffff, 0xffc233,
                            0x7ddc9a, 0x0b1a33, 0x33260a, 0x0b2a17, 0x23262c, 0xd5d9e0, 0x3a3f48, 0x7d838e };
static const pal k_light = { 0xf4f5f7, 0xffffff, 0xe6e8ec, 0x5b6472, 0x1f5fcc, 0xd7dae0, 0x15181d, 0xb77800,
                             0x1f8a46, 0xffffff, 0xffffff, 0xffffff, 0xffffff, 0x2b313b, 0xd7dae0, 0x7d838e };

static const pal *P(void) { return M->dark ? &k_dark : &k_light; }

/* ---- layout */

/** @brief The size of the screen in units, and the unit's pixels. */
static float unit(float *uw, float *uh)
{
    float k = M->scale;
    if (k <= 0) {
        k = (float)M->h / 1800.0f;
        if (k < 0.5f)
            k = 0.5f;
    }
    *uw = (float)M->w / k;
    *uh = (float)M->h / k;
    return k;
}

static bool portrait(void)
{
    float uw, uh;
    unit(&uw, &uh);
    return uw < uh;
}

/** @brief Wraps s at maxw (units) into lines; returns their count. */
static int wrap(const char *s, float size, float maxw, float k, char lines[][LINE_LEN], int max)
{
    int n = 0;
    if (!s || !*s)
        return 0;
    char cur[LINE_LEN] = "";
    const char *p = s;
    while (*p && n < max) {
        while (*p == ' ')
            p++;
        const char *e = p;
        while (*e && *e != ' ')
            e++;
        if (e == p)
            break;
        char t[LINE_LEN];
        snprintf(t, sizeof t, "%s%s%.*s", cur, *cur ? " " : "", (int)(e - p), p);
        if (!*cur || rl_wu_text_width(t, size * k, false) / k <= maxw) {
            snprintf(cur, sizeof cur, "%s", t);
        } else {
            snprintf(lines[n++], LINE_LEN, "%s", cur);
            snprintf(cur, sizeof cur, "%.*s", (int)(e - p), p);
        }
        p = e;
    }
    if (*cur && n < max)
        snprintf(lines[n++], LINE_LEN, "%s", cur);
    return n;
}

static float tw(const char *s, float size, bool bold, float k) { return rl_wu_text_width(s, size * k, bold) / k; }

/** @brief The height of a row at width w (units), laid out like the mockups' row(). */
static float row_height(const row *r, float w, float k)
{
    char l[LINES_MAX][LINE_LEN];
    switch (r->kind) {
    case K_NOTE: {
        int n = wrap(r->title, 30, w - 40, k, l, LINES_MAX);
        return (float)n * 42 + 8;
    }
    case K_LABEL:
        return 40;
    case K_BANNER: {
        int t = wrap(r->title, 38, w - 100, k, l, LINES_MAX), b = wrap(r->sub, 31, w - 100, k, l, LINES_MAX);
        return 40 + (float)t * 48 + (float)b * 42 + 30;
    }
    case K_TABS:
        return 70;
    case K_BINDHEAD:
        return 40;
    case K_BIND:
        return 70;
    case K_BUTTON:
        return 90;
    case K_HERO:
        return 240;
    case K_SLIDER: {
        float h = 56 + (r->sub[0] ? 48 : 0) + 56 + 46;
        return h + (r->npills ? 54 : 0);
    }
    default:
        break;
    }
    float lx = r->kind == K_RADIO ? 120 : 44;
    float rr = (r->kind == K_ENUM || r->kind == K_STRCHOICE || r->kind == K_EXTRA || r->kind == K_SUBPAGE ||
                r->kind == K_PAGE || r->kind == K_ALLNAV || r->kind == K_BOOL)
                   ? 110
                   : 44;
    if (r->value[0] && rr < tw(r->value, 34, false, k) + 130)
        rr = tw(r->value, 34, false, k) + 130;
    int tl = wrap(r->title, 40, w - rr - lx, k, l, LINES_MAX);
    if (tl < 1)
        tl = 1;
    int sl = wrap(r->sub, 30, w - (r->kind == K_BOOL ? 170 : 44) - lx, k, l, LINES_MAX) + wrap(r->sub2, 30, w - (r->kind == K_BOOL ? 170 : 44) - lx, k, l, LINES_MAX);
    float cy = 56 + (float)(tl - 1) * 46;
    for (int i = 0; i < sl; i++)
        cy += i == 0 ? 48 : 40;
    float end = cy + 22;
    if (r->npills)
        end += 52;
    return end + 34;
}

/** @brief Lays the rows out in ncols columns from (x, y), w wide each with gap; returns the bottom. */
static float layout(row *rows, int n, float x, float y, float cw, int ncols, float k)
{
    float gap = 50;
    float colw = ncols > 1 ? (cw - gap * (float)(ncols - 1)) / (float)ncols : (cw < 1500 ? cw : 1500);
    float cy[2] = { y, y };
    int per = ncols > 1 ? (n + 1) / 2 : n;
    bool fixed = false;
    for (int i = 0; i < n; i++)
        fixed |= rows[i].col >= 0;
    /* on a page of sections, the second column starts at the heading nearest the middle, so no section is split */
    for (int i = 1, best = -1; ncols > 1 && i < n; i++)
        if (rows[i].kind == K_LABEL && (best < 0 || abs(i - (n + 1) / 2) < abs(best - (n + 1) / 2)))
            per = best = i;
    float bottom = y;
    for (int i = 0; i < n; i++) {
        int c = 0;
        if (ncols > 1)
            c = fixed ? (rows[i].col > 0 ? 1 : 0) : (i >= per ? 1 : 0);
        row *r = &rows[i];
        r->x = x + (float)c * (colw + gap);
        r->w = colw;
        r->y = cy[c];
        r->h = row_height(r, colw, k);
        float g2 = r->kind == K_LABEL ? 4 : r->kind == K_NOTE ? 18 : r->kind == K_BIND ? 8 : 26;
        cy[c] += r->h + g2;
        if (cy[c] > bottom)
            bottom = cy[c];
    }
    return bottom;
}

/* ---- drawing */

typedef struct dc {
    float k;
    float dy;
    const pal *c;
} dc;

static void fill_px(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgb, float a)
{
    rl_tp_canvas *c = &M->cv;
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > (int32_t)c->w ? (int32_t)c->w : x1;
    y1 = y1 > (int32_t)c->h ? (int32_t)c->h : y1;
    uint8_t r = (uint8_t)(((rgb >> 16) & 255) * a + 0.5f), gg = (uint8_t)(((rgb >> 8) & 255) * a + 0.5f),
            b = (uint8_t)((rgb & 255) * a + 0.5f), al = (uint8_t)(255 * a + 0.5f);
    for (int32_t y = y0; y < y1; y++) {
        uint8_t *p = c->px + ((size_t)y * c->w + (size_t)x0) * 4;
        for (int32_t x = x0; x < x1; x++, p += 4) {
            if (a >= 1.0f) {
                p[0] = r;
                p[1] = gg;
                p[2] = b;
                p[3] = 255;
            } else {
                float q = 1 - a;
                p[0] = (uint8_t)fminf(255.0f, r + p[0] * q + 0.5f);
                p[1] = (uint8_t)fminf(255.0f, gg + p[1] * q + 0.5f);
                p[2] = (uint8_t)fminf(255.0f, b + p[2] * q + 0.5f);
                p[3] = (uint8_t)fminf(255.0f, al + p[3] * q + 0.5f);
            }
        }
    }
}

static void rect(const dc *d, float x, float y, float w, float h, float r, uint32_t fill, float fa, uint32_t stroke,
                 float sw)
{
    float k = d->k;
    rl_tp_rrect(&M->cv, x * k, (y + d->dy) * k, (x + w) * k, (y + h + d->dy) * k, r * k, rl_tp_rgb(fill, fa),
                rl_tp_rgb(stroke, sw > 0 ? 1.0f : 0), sw * k, 1.0f);
}

static void circle(const dc *d, float cx, float cy, float r, uint32_t fill, float fa, uint32_t stroke, float sw)
{
    float k = d->k;
    rl_tp_circle(&M->cv, cx * k, (cy + d->dy) * k, r * k, rl_tp_rgb(fill, fa), rl_tp_rgb(stroke, sw > 0 ? 1.0f : 0),
                 sw * k, 1.0f);
}

enum { AL, AC, AR };

/** @brief Text whose vertical middle is cy (units), as the mockups' T(). Returns its width in units. */
static float text(const dc *d, float x, float cy, const char *s, float size, uint32_t color, int align, bool bold)
{
    float k = d->k;
    float w = tw(s, size, bold, k);
    if (align == AC)
        x -= w / 2;
    else if (align == AR)
        x -= w;
    rl_wu_text(&M->cv, x * k, (cy + d->dy - size * 0.70f) * k, size * 1.40f * k, s, size * k, bold, color);
    return w;
}

/** @brief The mockups' chevron (a "›" of size 56) whose right edge is at x, middle at cy. */
static void chevron(const dc *d, float x, float cy, uint32_t color, bool left)
{
    float k = d->k, w = 13, h = 15, t = 4.5f;
    float tip = left ? x - w : x, base = left ? x : x - w;
    rl_tp_line(&M->cv, base * k, (cy - h + d->dy) * k, tip * k, (cy + d->dy) * k, t * k, rl_tp_rgb(color, 1));
    rl_tp_line(&M->cv, tip * k, (cy + d->dy) * k, base * k, (cy + h + d->dy) * k, t * k, rl_tp_rgb(color, 1));
}

/** @brief A small up or down arrow centered at (cx, cy). */
static void arrow(const dc *d, float cx, float cy, bool up, uint32_t color)
{
    float k = d->k, s = up ? -1 : 1;
    rl_tp_line(&M->cv, cx * k, (cy - 10 * s) * k, cx * k, (cy + 10 * s) * k, 3 * k, rl_tp_rgb(color, 1));
    rl_tp_line(&M->cv, (cx - 7) * k, (cy + 3 * s) * k, cx * k, (cy + 10 * s) * k, 3 * k, rl_tp_rgb(color, 1));
    rl_tp_line(&M->cv, (cx + 7) * k, (cy + 3 * s) * k, cx * k, (cy + 10 * s) * k, 3 * k, rl_tp_rgb(color, 1));
}

static void add_hit(const dc *d, float x, float y, float w, float h, int kind, int index)
{
    if (g_nhits >= HITS_MAX)
        return;
    g_hits[g_nhits++] = (hit){ x * d->k, (y + d->dy) * d->k, (x + w) * d->k, (y + h + d->dy) * d->k, kind, index };
}

static float pill(const dc *d, float x, float y, int kind)
{
    static const char *const words[] = { "Next start", "All games", "In use now", "Default", "Next start" };
    const pal *c = d->c;
    /* Next start: muted until the setting has a change waiting for the next start, then amber */
    uint32_t bg = kind == PL_NEXT ? c->card2 : kind == PL_PENDING ? c->amber : kind == PL_USE ? c->green : c->acc;
    uint32_t fg = kind == PL_NEXT ? c->sub : kind == PL_PENDING ? c->onamber : kind == PL_USE ? c->ongreen : c->onacc;
    float w = tw(words[kind], 26, true, d->k) + 36;
    rect(d, x, y, w, 48, 24, bg, 1, 0, 0);
    text(d, x + w / 2, y + 24, words[kind], 26, fg, AC, true);
    return w;
}

static void button(const dc *d, float x, float y, float w, float h, const char *label, bool primary, bool focus,
                   float size)
{
    const pal *c = d->c;
    rect(d, x, y, w, h, h / 2, primary ? c->acc : c->card2, 1, c->text, focus ? 4 : 0);
    text(d, x + w / 2, y + h / 2, label, size, primary ? c->onacc : c->text, AC, true);
}

static float keycap(const dc *d, float x, float cy, const char *key)
{
    const pal *c = d->c;
    if (!strcmp(key, "updown")) {
        float w = 56;
        rect(d, x, cy - 21, w, 42, 10, 0, 0, c->sub, 2);
        arrow(d, x + 19, cy, true, c->sub);
        arrow(d, x + 37, cy, false, c->sub);
        return w;
    }
    float w = tw(key, 28, true, d->k) + 28;
    rect(d, x, cy - 21, w, 42, 10, 0, 0, c->sub, 2);
    text(d, x + w / 2, cy, key, 28, c->sub, AC, true);
    return w;
}

static float hints(const dc *d, float x, float cy, const char *const *items, int n)
{
    const pal *c = d->c;
    for (int i = 0; i + 1 < n; i += 2) {
        x += keycap(d, x, cy, items[i]) + 12;
        x += text(d, x, cy, items[i + 1], 28, c->sub, AL, false) + 40;
    }
    return x;
}

/** @brief The game's icon in a square (units), or a plain tile when there is none. */
static void icon(const dc *d, float x, float y, float side)
{
    float k = d->k;
    if (!M->icon || !M->iw || !M->ih) {
        rect(d, x, y, side, side, side * 0.18f, d->c->pic, 1, 0, 0);
        return;
    }
    int32_t X0 = (int32_t)(x * k), Y0 = (int32_t)((y + d->dy) * k), S = (int32_t)(side * k);
    float rad = side * 0.18f * k;
    for (int32_t j = 0; j < S; j++) {
        int32_t Y = Y0 + j;
        if (Y < 0 || Y >= (int32_t)M->cv.h)
            continue;
        for (int32_t i = 0; i < S; i++) {
            int32_t X = X0 + i;
            if (X < 0 || X >= (int32_t)M->cv.w)
                continue;
            float cx = (float)i < rad ? rad : (float)i > S - rad ? S - rad : (float)i;
            float cy = (float)j < rad ? rad : (float)j > S - rad ? S - rad : (float)j;
            float dd = hypotf((float)i - cx, (float)j - cy);
            if (dd > rad)
                continue;
            const uint8_t *s = M->icon + ((size_t)((uint32_t)j * M->ih / (uint32_t)S) * M->iw +
                                         (size_t)((uint32_t)i * M->iw / (uint32_t)S)) * 4;
            uint8_t *p = M->cv.px + ((size_t)Y * M->cv.w + (size_t)X) * 4;
            float a = s[3] / 255.0f, q = 1 - a;
            p[0] = (uint8_t)(s[0] * a + p[0] * q);
            p[1] = (uint8_t)(s[1] * a + p[1] * q);
            p[2] = (uint8_t)(s[2] * a + p[2] * q);
            p[3] = (uint8_t)(255 * a + p[3] * q);
        }
    }
}

/** @brief A row (the mockups' row(), slider(), note(), banner() and the bindings table). */
static void draw_row(const dc *d, const row *r, int index, bool focus)
{
    const pal *c = d->c;
    float x = r->x, y = r->y, w = r->w, h = r->h, k = d->k;
    char l[LINES_MAX][LINE_LEN];
    uint32_t ring = focus ? c->acc : 0;
    float rsw = focus ? 4 : 0;
    switch (r->kind) {
    case K_NOTE: {
        int n = wrap(r->title, 30, w - 40, k, l, LINES_MAX);
        for (int i = 0; i < n; i++)
            text(d, x + 20, y + 20 + (float)i * 42, l[i], 30, c->sub, AL, false);
        return;
    }
    case K_LABEL: {
        char up[128];
        snprintf(up, sizeof up, "%s", r->title);
        for (char *p = up; *p; p++)
            if (*p >= 'a' && *p <= 'z')
                *p = (char)(*p - 'a' + 'A');
        text(d, x + 14, y + 20, up, 28, c->sub, AL, true);
        return;
    }
    case K_BANNER: {
        rect(d, x, y, w, h, 28, c->card, 1, c->amber, 4);
        rect(d, x, y + 34, 12, h - 68, 6, c->amber, 1, 0, 0);
        int t = wrap(r->title, 38, w - 100, k, l, LINES_MAX);
        float yy = y + 62;
        for (int i = 0; i < t; i++, yy += 48)
            text(d, x + 50, yy, l[i], 38, c->text, AL, true);
        yy -= 8;
        int b = wrap(r->sub, 31, w - 100, k, l, LINES_MAX);
        for (int i = 0; i < b; i++, yy += 42)
            text(d, x + 50, yy, l[i], 31, c->body, AL, false);
        return;
    }
    case K_TABS: {
        float px = x;
        int players = 0;
        for (int p = 1; p <= 8; p++) {
            char key[32];
            snprintf(key, sizeof key, "bind.p%d.", p);
            size_t n = rl_settings_count();
            bool any = false;
            for (size_t i = 0; i < n && !any; i++) {
                const rl_setting_def *s = rl_settings_def_at(i);
                any = s && !strncmp(s->key, key, strlen(key));
            }
            if (!any)
                continue;
            players++;
            char lab[16];
            snprintf(lab, sizeof lab, "Player %d", p);
            float tww = tw(lab, 32, true, k) + 60;
            bool on = p == M->player;
            rect(d, px, y, tww, 70, 35, on ? c->acc : c->card2, 1, c->text, focus && on ? 4 : 0);
            text(d, px + tww / 2, y + 35, lab, 32, on ? c->onacc : c->text, AC, true);
            add_hit(d, px, y, tww, 70, H_TAB, p);
            px += tww + 16;
        }
        (void)players;
        return;
    }
    case K_BINDHEAD:
        text(d, x + 44, y + 24, "BUTTON", 26, c->sub, AL, true);
        text(d, x + w * 0.36f, y + 24, "KEYBOARD", 26, c->sub, AL, true);
        text(d, x + w * 0.68f, y + 24, "CONTROLLER", 26, c->sub, AL, true);
        return;
    case K_BIND:
        rect(d, x, y, w, 70, 18, c->card, 1, ring, rsw);
        text(d, x + 44, y + 35, r->title, 34, c->text, AL, true);
        text(d, x + w * 0.36f, y + 35, *r->sub ? r->sub : "-", 32, c->text, AL, false);
        text(d, x + w * 0.68f, y + 35, *r->sub2 ? r->sub2 : "-", 32, c->text, AL, false);
        add_hit(d, x, y, w, 70, H_ROW, index);
        return;
    case K_BUTTON: {
        float bw = tw(r->title, 34, true, k) + 80;
        button(d, x, y, bw, 90, r->title, false, focus, 34);
        add_hit(d, x, y, bw, 90, H_ROW, index);
        return;
    }
    case K_HERO: {
        rect(d, x, y, w, 240, 28, c->card, 1, 0, 0);
        float hx = M->icon ? x + 240 : x + 44;
        if (M->icon)
            icon(d, x + 40, y + 40, 160);
        text(d, hx, y + 80, M->name, 44, c->text, AL, true);
        if (*M->line)
            text(d, hx, y + 140, M->line, 30, c->sub, AL, false);
        text(d, hx, y + 186, M->icon ? "Name and icon from the game's own data" : "Name from the game's own data", 28,
             c->sub, AL, false);
        return;
    }
    case K_SLIDER: {
        rect(d, x, y, w, h, 28, c->card, 1, ring, rsw);
        text(d, x + 44, y + 56, r->title, 40, c->text, AL, false);
        text(d, x + w - 44, y + 56, r->value, 34, c->acc, AR, false);
        float yy = y + 56;
        if (*r->sub) {
            yy += 48;
            text(d, x + 44, yy, r->sub, 30, c->sub, AL, false);
        }
        float ty = yy + 56, f = r->frac < 0 ? 0 : r->frac > 1 ? 1 : r->frac;
        rect(d, x + 44, ty - 7, w - 88, 14, 7, c->track, 1, 0, 0);
        rect(d, x + 44, ty - 7, (w - 88) * f, 14, 7, c->acc, 1, 0, 0);
        circle(d, x + 44 + (w - 88) * f, ty, 22, c->acc, 1, 0, 0);
        float px = x + 44;
        for (int i = 0; i < r->npills; i++)
            px += pill(d, px, ty + 34, r->pills[i]) + 14;
        add_hit(d, x, y, w, h, H_ROW, index);
        return;
    }
    default:
        break;
    }
    bool nav = r->kind == K_ENUM || r->kind == K_STRCHOICE || r->kind == K_EXTRA || r->kind == K_SUBPAGE ||
               r->kind == K_PAGE || r->kind == K_ALLNAV;
    rect(d, x, y, w, h, 28, c->card, 1, focus || (r->kind == K_RADIO && r->selected) ? c->acc : 0,
         focus ? 4 : r->kind == K_RADIO && r->selected ? 3 : 0);
    float lx = x + (r->kind == K_RADIO ? 120 : 44);
    float rr = nav || r->kind == K_BOOL ? 110 : 44;
    if (r->value[0] && rr < tw(r->value, 34, false, k) + 130)
        rr = tw(r->value, 34, false, k) + 130;
    int tl = wrap(r->title, 40, x + w - rr - lx, k, l, LINES_MAX);
    float cy = y + 56;
    for (int i = 0; i < tl; i++, cy += 46)
        text(d, lx, cy, l[i], 40, c->text, AL, false);
    cy -= 46;
    const char *subs[2] = { r->sub, r->sub2 };
    bool first = true;
    for (int s = 0; s < 2; s++) {
        int sl = wrap(subs[s], 30, x + w - (r->kind == K_BOOL ? 170 : 44) - lx, k, l, LINES_MAX);
        for (int i = 0; i < sl; i++) {
            cy += first ? 48 : 40;
            first = false;
            text(d, lx, cy, l[i], 30, c->sub, AL, false);
        }
    }
    if (r->npills) {
        float px = lx;
        for (int i = 0; i < r->npills; i++)
            px += pill(d, px, cy + 26, r->pills[i]) + 14;
    }
    float mid = y + h / 2;
    if (r->kind == K_RADIO) {
        circle(d, x + 62, mid, 22, 0, 0, r->selected ? c->acc : 0x6b7280, 4);
        if (r->selected)
            circle(d, x + 62, mid, 11, c->acc, 1, 0, 0);
    }
    if (nav)
        chevron(d, x + w - 44, mid, c->acc, false);
    if (r->kind == K_BOOL) {
        if (r->on) {
            rect(d, x + w - 144, mid - 28, 100, 56, 28, c->acc, 1, 0, 0);
            circle(d, x + w - 72, mid, 22, 0xffffff, 1, 0, 0);
        } else {
            rect(d, x + w - 144, mid - 28, 100, 56, 28, c->track, 1, 0, 0);
            circle(d, x + w - 116, mid, 22, 0xffffff, 1, 0, 0);
        }
    }
    if (r->value[0])
        text(d, x + w - (nav ? 90 : 44), mid, r->value, 34, c->acc, AR, false);
    if (focusable(r))
        add_hit(d, x, y, w, h, H_ROW, index);
}

/** @brief The message over the screen (the mockups' dialog()). */
static void draw_dialog(const dc *d, float uw, float uh)
{
    const pal *c = d->c;
    fill_px(0, 0, (int32_t)M->w, (int32_t)M->h, 0, 0.55f);
    float w = uw < uh ? uw - 80 : (uw < 1500 ? uw - 120 : 1300);
    char tl[LINES_MAX][LINE_LEN], bl[LINES_MAX][LINE_LEN];
    int nt = wrap(M->dlg_title, 44, w - 100, d->k, tl, LINES_MAX), nb = wrap(M->dlg_body, 33, w - 100, d->k, bl, LINES_MAX);
    const char *btns[2];
    int nbtn = 0;
    if (M->dlg_kind == DLG_CAPTURE) {
        btns[nbtn++] = "Cancel";
    } else if (M->host && M->host->restart) {
        btns[nbtn++] = "Later";
        btns[nbtn++] = "Restart now";
    } else {
        btns[nbtn++] = "OK";
    }
    float bh = 90;
    float h = 50 + (float)nt * 54 + 14 + (float)nb * 46 + 40 + bh + 44;
    float x = uw / 2 - w / 2, y = uh / 2 - h / 2;
    rect(d, x, y, w, h, 40, c->dialog, 1, 0x555555, 3);
    float yy = y + 74;
    for (int i = 0; i < nt; i++, yy += 54)
        text(d, x + 50, yy, tl[i], 44, c->text, AL, true);
    yy += 22 - 14;
    for (int i = 0; i < nb; i++, yy += 46)
        text(d, x + 50, yy, bl[i], 33, c->body, AL, false);
    float by = y + h - 44 - bh;
    float bw = (w - 100 - 20 * (float)(nbtn - 1)) / (float)nbtn, bx = x + 50;
    for (int i = 0; i < nbtn; i++) {
        bool primary = i == nbtn - 1 && M->dlg_kind == DLG_RESTART && nbtn > 1;
        button(d, bx, by, bw, bh, btns[i], primary, i == M->dlg_focus, 34);
        add_hit(d, bx, by, bw, bh, H_DLG, i);
        bx += bw + 20;
    }
}

/**
 * @brief The pause sheet: the buttons in a card, and the hint lines below the card, on one line where the window is
 * wide enough for both and on two where it is not (the approved mockup).
 */
static void draw_pause(float k, float uw, float uh)
{
    pitem it[6];
    int n = pause_items(it);
    static const char *const h1[] = { "F1", "or Home button opens this" };
    static const char *const h2[] = { "Minus + Plus", "held 1 second, on pads with no Home button" };
    float w = 1000;
    float l1 = tw(h1[0], 28, true, k) + 28 + 12 + tw(h1[1], 28, false, k);
    float l2 = tw(h2[0], 28, true, k) + 28 + 12 + tw(h2[1], 28, false, k);
    bool one = l1 + 40 + l2 <= uw - 80;
    float hint_h = M->keyboard ? (one ? 40 : 90) : 0;
    float h = 230 + (float)n * 140 + 40;
    float total = h + (M->keyboard ? 40 + hint_h : 0);
    float need = total + 80;
    if (need * k > (float)M->h) {
        k = (float)M->h / need;
        uw = (float)M->w / k;
        uh = (float)M->h / k;
        one = l1 + 40 + l2 <= uw - 80;
        hint_h = M->keyboard ? (one ? 40 : 90) : 0;
    }
    g_pause_hint_lines = M->keyboard ? (one ? 1 : 2) : 0;
    dc d = { k, 0, P() };
    fill_px(0, 0, (int32_t)M->w, (int32_t)M->h, 0, 0.6f);
    total = h + (M->keyboard ? 40 + hint_h : 0);
    float x = uw / 2 - w / 2, y = uh / 2 - total / 2;
    rect(&d, x, y, w, h, 36, M->dark ? 0x1b1d22 : 0xffffff, 1, 0x555555, 4);
    text(&d, uw / 2, y + 90, "Paused", 52, d.c->text, AC, false);
    for (int i = 0; i < n; i++) {
        float yy = y + 220 + (float)i * 140;
        bool f = i == M->pause_focus;
        rect(&d, x + 80, yy - 55, w - 160, 110, 26, d.c->card2, 1, d.c->acc, f ? 5 : 0);
        text(&d, uw / 2, yy, it[i].label, 40, d.c->text, AC, false);
        if (*it[i].key)
            keycap(&d, x + w - 80 - 30 - tw(it[i].key, 28, true, k) - 28, yy, it[i].key);
        add_hit(&d, x + 80, yy - 55, w - 160, 110, H_PAUSE, i);
    }
    if (M->keyboard) {
        float hy = y + h + 40;
        if (one) {
            hints(&d, uw / 2 - (l1 + 40 + l2) / 2, hy, h1, 2);
            hints(&d, uw / 2 - (l1 + 40 + l2) / 2 + l1 + 40, hy, h2, 2);
        } else {
            hints(&d, uw / 2 - l1 / 2, hy, h1, 2);
            hints(&d, uw / 2 - l2 / 2, hy + 50, h2, 2);
        }
    }
}

/** @brief The settings screen on a landscape window: the top bar, the pages, the rows, the hints. */
static void draw_two_pane(float k, float uw, float uh, row *rows, int n, const char *title, bool two_ok)
{
    const pal *c = P();
    dc d = { k, 0, c };
    fill_px(0, 0, (int32_t)M->w, (int32_t)M->h, c->bg, 1);
    float sw = uw >= 1600 ? 600 : 420;
    float cx = sw + 70, cw = uw - cx - 70, foot = uh - 96;
    int ncols = two_ok && cw >= 2200 ? 2 : 1;
    /* the page's note: when its changes apply */
    float ty = 290;
    bool any_next = false;
    for (int i = 0; i < n; i++)
        for (int p = 0; p < rows[i].npills; p++)
            any_next |= rows[i].pills[p] == PL_NEXT || rows[i].pills[p] == PL_PENDING;
    const char *msg = M->launcher ? "Changes apply when the game starts."
                      : any_next ? "Next start: applies the next time you start the game. Everything else changes right away."
                                 : "Changes apply right away.";
    if (*M->choice_key)
        msg = NULL;
    char ml[LINES_MAX][LINE_LEN];
    int nm = msg ? wrap(msg, 30, cw - 20, k, ml, LINES_MAX) : 0;
    ty += (float)nm * 42 + (nm ? 20 : 0);
    float bottom = layout(rows, n, cx, ty, cw, ncols, k);
    /* keep the focused row in sight */
    float view = foot - 20 - ty;
    if (!M->sidebar && M->focus >= 0 && M->focus < n) {
        const row *r = &rows[M->focus];
        if (r->y + r->h - M->scroll > ty + view)
            M->scroll = r->y + r->h - ty - view;
        if (r->y - M->scroll < ty)
            M->scroll = r->y - ty;
    }
    float most = bottom - ty - view;
    if (M->scroll > most)
        M->scroll = most;
    if (M->scroll < 0)
        M->scroll = 0;
    d.dy = -M->scroll;
    for (int i = 0; i < n; i++)
        if (rows[i].y + rows[i].h - M->scroll > ty - 10 && rows[i].y - M->scroll < foot)
            draw_row(&d, &rows[i], i, !M->sidebar && !M->dialog && i == M->focus);
    /* what lies outside the content is drawn over it */
    d.dy = 0;
    fill_px(0, 0, (int32_t)M->w, (int32_t)((ty - 12) * k), c->bg, 1);
    fill_px(0, (int32_t)(foot * k), (int32_t)M->w, (int32_t)M->h, c->bg, 1);
    fill_px(0, 0, (int32_t)(sw * k), (int32_t)M->h, c->bg, 1);
    if (bottom - M->scroll > foot)
        for (int i = 0; i < 12; i++)
            fill_px((int32_t)((sw + 2) * k), (int32_t)((foot - 120 + (float)i * 10) * k), (int32_t)M->w,
                    (int32_t)((foot - 110 + (float)i * 10) * k), c->bg, (float)(i + 1) / 13.0f);
    /* top bar: the game's icon and name from its own data, and the way back */
    float nx = M->icon ? 160 : 40;
    if (M->icon)
        icon(&d, 40, 30, 90);
    text(&d, nx, 58, M->name, 42, c->text, AL, true);
    text(&d, nx, 104, "Settings", 30, c->sub, AL, false);
    const char *back = M->launcher ? "Start game" : "Back to game";
    float bw = tw(back, 34, true, k) + 80;
    button(&d, uw - 40 - bw, 35, bw, 80, back, true, false, 34);
    add_hit(&d, uw - 40 - bw, 35, bw, 80, H_TOP, 0);
    if (M->keyboard && !M->launcher)
        keycap(&d, uw - 40 - bw - 40 - 60, 75, "F1");
    fill_px(0, (int32_t)(150 * k), (int32_t)M->w, (int32_t)(152 * k), c->line, 1);
    /* the pages */
    const char *names[PAGES_MAX];
    int np = pages(names, PAGES_MAX);
    float room = foot - 10 - 190;
    float step = 128 * (float)np <= room ? 128 : 96 * (float)np <= room ? 96 : room / (float)np, y = 190;
    for (int i = 0; i < np; i++) {
        bool sel = i == M->page;
        float bh = step - 12;
        if (sel)
            rect(&d, 24, y, sw - 48, bh, 24, c->card2, 1, c->acc, M->sidebar && !M->dialog ? 4 : 0);
        if (sel)
            rect(&d, 24, y + bh / 2 - 32, 10, 64, 5, c->acc, 1, 0, 0);
        const char *t = page_title(names[i]);
        if (step == 128) {
            text(&d, 70, y + 42, t, 38, c->text, AL, sel);
            const char *s = sub_of(names[i]);
            text(&d, 70, y + 86, s, 28, c->sub, AL, false);
        } else {
            float size = step >= 96 ? 38 : step * 0.42f;
            text(&d, 70, y + bh / 2, t, size, c->text, AL, sel);
        }
        add_hit(&d, 24, y, sw - 48, bh, H_PAGE, i);
        y += step;
    }
    fill_px((int32_t)(sw * k), (int32_t)(150 * k), (int32_t)(sw * k + 2 * k), (int32_t)((uh - 96) * k), c->line, 1);
    /* the view's title and note */
    if (*M->choice_key || *M->sub) {
        chevron(&d, cx + 18, 225, c->text, true);
        text(&d, cx + 44, 225, title, 52, c->text, AL, true);
        add_hit(&d, cx, 190, tw(title, 52, true, k) + 44, 70, H_BACKARROW, 0);
    } else {
        text(&d, cx, 225, title, 52, c->text, AL, true);
    }
    for (int i = 0; i < nm; i++)
        text(&d, cx + 4, 290 + (float)i * 42, ml[i], 30, c->sub, AL, false);
    /* the hints */
    fill_px(0, (int32_t)(foot * k), (int32_t)M->w, (int32_t)((foot + 2) * k), c->line, 1);
    float kbw = 0;
    if (M->keyboard) {
        static const char *const kb0[] = { "updown", "Move", "Enter", "Choose", "Esc", "Back", "Tab", "Pages" };
        static const char *const pad0[] = { "A", "Choose", "B", "Back", "L / R", "Pages" };
        kbw = 40 + tw("Keyboard", 28, true, k) + 20 + 20 + tw("Controller", 28, true, k) + 20;
        for (int i = 0; i < 8; i += 2)
            kbw += (!strcmp(kb0[i], "updown") ? 56 : tw(kb0[i], 28, true, k) + 28) + 12 + tw(kb0[i + 1], 28, false, k) + 40;
        for (int i = 0; i < 6; i += 2)
            kbw += tw(pad0[i], 28, true, k) + 28 + 12 + tw(pad0[i + 1], 28, false, k) + 40;
    }
    if (M->keyboard && kbw > uw) {
        static const char *const kb[] = { "updown", "Move", "Enter", "Choose", "Esc", "Back", "Tab", "Pages" };
        hints(&d, 40, foot + 50, kb, 8);
    } else if (M->keyboard) {
        text(&d, 40, foot + 50, "Keyboard", 28, c->sub, AL, true);
        static const char *const kb[] = { "updown", "Move", "Enter", "Choose", "Esc", "Back", "Tab",
                                          "Pages" };
        float x = hints(&d, 40 + tw("Keyboard", 28, true, k) + 20, foot + 50, kb, 8);
        text(&d, x + 20, foot + 50, "Controller", 28, c->sub, AL, true);
        static const char *const pad[] = { "A", "Choose", "B", "Back", "L / R", "Pages" };
        hints(&d, x + 40 + tw("Controller", 28, true, k), foot + 50, pad, 6);
    } else {
        static const char *const pad[] = { "A", "Choose", "B", "Back", "L / R", "Pages" };
        hints(&d, 40, foot + 50, pad, 6);
    }
    if (M->dialog)
        draw_dialog(&d, uw, uh);
}

/** @brief The settings screen on a portrait phone: a list of pages, then one page at a time. */
static void draw_portrait(float k, float uw, float uh, row *rows, int n, const char *title)
{
    const pal *c = P();
    dc d = { k, 0, c };
    fill_px(0, 0, (int32_t)M->w, (int32_t)M->h, c->bg, 1);
    float top = 70, cy0 = top + 170, foot = uh - 40;
    float bottom = layout(rows, n, 40, cy0, uw - 80, 1, k);
    float view = foot - cy0;
    if (M->focus >= 0 && M->focus < n) {
        const row *r = &rows[M->focus];
        if (r->y + r->h - M->scroll > cy0 + view)
            M->scroll = r->y + r->h - cy0 - view;
        if (r->y - M->scroll < cy0)
            M->scroll = r->y - cy0;
    }
    if (M->scroll > bottom - cy0 - view)
        M->scroll = bottom - cy0 - view;
    if (M->scroll < 0)
        M->scroll = 0;
    d.dy = -M->scroll;
    for (int i = 0; i < n; i++)
        if (rows[i].y + rows[i].h - M->scroll > cy0 - 10 && rows[i].y - M->scroll < uh)
            draw_row(&d, &rows[i], i, !M->dialog && i == M->focus);
    d.dy = 0;
    fill_px(0, 0, (int32_t)M->w, (int32_t)((cy0 - 12) * k), c->bg, 1);
    bool back = !M->home || *M->choice_key || *M->sub;
    if (back) {
        chevron(&d, 44, top + 70, c->text, true);
        add_hit(&d, 0, top, 100, 130, H_BACKARROW, 0);
    }
    text(&d, back ? 100 : 50, top + 70, title, 52, c->text, AL, true);
    fill_px(0, (int32_t)((top + 130) * k), (int32_t)M->w, (int32_t)((top + 132) * k), c->line, 1);
    if (M->dialog)
        draw_dialog(&d, uw, uh);
}


/* ---- the presenter */

static void check_font(void)
{
    static bool warned;
    if (!warned && !rl_wu_has_font()) {
        warned = true;
        rl_log(RL_LOG_WARN, "menu",
               "no shipped font (fonts/0.ttf beside the program): the settings screen draws ASCII only, and game "
               "names in other scripts show as '?'");
    }
}

static bool p_portrait(const rl_menu_model *m)
{
    rl_menu_model *was = M;
    M = (rl_menu_model *)m;
    bool p = portrait();
    M = was;
    return p;
}

static void p_draw_pause(rl_menu_model *m)
{
    M = m;
    check_font();
    g_nhits = 0;
    float uw, uh, k = unit(&uw, &uh);
    draw_pause(k, uw, uh);
}

static void p_draw_settings(rl_menu_model *m, row *rows, int n, const char *title, bool two_ok)
{
    M = m;
    check_font();
    g_nhits = 0;
    float uw, uh, k = unit(&uw, &uh);
    if (portrait())
        draw_portrait(k, uw, uh, rows, n, title);
    else
        draw_two_pane(k, uw, uh, rows, n, title, two_ok);
}

static int p_hit(const rl_menu_model *m, float x, float y, int *index)
{
    (void)m;
    for (int i = g_nhits - 1; i >= 0; i--)
        if (x >= g_hits[i].x0 && x < g_hits[i].x1 && y >= g_hits[i].y0 && y < g_hits[i].y1) {
            *index = g_hits[i].index;
            return g_hits[i].kind;
        }
    return -1;
}

static float p_slider_at(const rl_menu_model *m, const row *r, float x)
{
    M = (rl_menu_model *)m;
    float k = unit(&(float){ 0 }, &(float){ 0 });
    float x0 = (r->x + 44) * k, x1 = (r->x + r->w - 44) * k;
    return (x - x0) / (x1 - x0);
}

static int p_pause_hint_lines(const rl_menu_model *m)
{
    (void)m;
    return g_pause_hint_lines;
}

static void p_reset(void) { g_nhits = 0; }

const rl_menu_presenter rl_menu_default_presenter = {
    .name = "default",
    .portrait = p_portrait,
    .draw_pause = p_draw_pause,
    .draw_settings = p_draw_settings,
    .hit = p_hit,
    .slider_at = p_slider_at,
    .pause_hint_lines = p_pause_hint_lines,
    .reset = p_reset,
    .spins = NULL,
    .next_page = NULL,
};
