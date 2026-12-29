/**
 * @file menu_draw.c
 * @brief The menu's default presenter (menu_int.h): the pause sheet and the settings screen drawn on the compile
 * screen's canvas in the approved mockups' units (.work/design/desktop-settings: two panes on a landscape window, a
 * list of pages on a portrait phone).
 */
#include "menu_int.h"

#include <relift/settings.h>
#include <relift/post.h>

#include <relift/padart.h>
#include <relift/padview.h>
#include <relift/svgr.h>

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
/** @brief The rows of the settings screen being drawn, for the picture card. */
static const row *g_rows;
static int g_nrows;
/** @brief What the last drawing of the controls page laid out (menu.h rl_menu_controls_info). */
static rl_menu_controls_info g_info;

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

/** @brief Slider help wraps within the track width; long words break at a UTF-8 code point. */
static int slider_lines(const char *s, float width, float k, char lines[LINES_MAX][LINE_LEN])
{
    int n = 0;
    while (*s && n < LINES_MAX) {
        while (*s == ' ')
            s++;
        if (!*s)
            break;
        const char *end = s, *space = NULL;
        char *line = lines[n];
        while (*end) {
            const char *next = end + 1;
            while (((unsigned char)*next & 0xc0u) == 0x80u)
                next++;
            size_t size = (size_t)(next - s);
            if (size >= LINE_LEN)
                break;
            if (*end == ' ')
                space = end;
            memcpy(line, s, size);
            line[size] = 0;
            if (tw(line, 30, false, k) > width)
                break;
            end = next;
        }
        if (end == s)
            break; /* Even one glyph cannot fit in this layout. */
        if (*end && space && space > s)
            end = space;
        line[end - s] = 0;
        n++;
        s = end;
    }
    return n;
}

static bool leading_choice(const row *r)
{
    return r->kind == K_ENUM && r->col == COL_BEFORE_BINDINGS;
}

static bool inline_device_badge(const row *r, float w, float k)
{
    return r->npills == 1 && r->pills[0] == PL_DEVICE &&
           tw(r->title, 40, false, k) + tw("In use", 26, true, k) + 235 < w;
}

static float binding_column(float w, int i)
{
    return i == 0 ? fminf(44, w * 0.10f) : i == 1 ? w * 0.36f : i == 2 ? w * 0.68f : w;
}

static float binding_width(float w, int i)
{
    return (binding_column(w, i + 1) - binding_column(w, i)) - fminf(20, w * 0.03f);
}

static const char *binding_text(const row *r, int i)
{
    return i == 0 ? r->title : i == 1 && *r->sub ? r->sub : i == 2 && *r->sub2 ? r->sub2 : "Not set";
}

static int binding_lines(const row *r, float w, float k, int i, char lines[LINES_MAX][LINE_LEN])
{
    return wrap(binding_text(r, i), i == 0 ? 34 : 32, binding_width(w, i), k, lines, LINES_MAX);
}

static float preview_image_width(const row *r, float w, float k)
{
    float width = fminf(w - 48, (float)r->preview_w * 2 / k);
    if (width <= 0 || !r->preview_w || !r->preview_h)
        return 0;
    float one = (float)r->preview_w / k;
    if (r->preview_max_h > 0) {
        float fit = r->preview_max_h * (float)r->preview_w / (float)r->preview_h;
        width = fminf(width, fmaxf(one, fit));
    }
    float whole = floorf(width / one + 0.0001f);
    return whole >= 1 ? whole * one : width;
}

static float preview_background_height(const row *r, float w, float k)
{
    float height = r->preview_w ? preview_image_width(r, w, k) * (float)r->preview_h / (float)r->preview_w : 0;
    return fmaxf(150, height + 32);
}

static float preview_copy_height(const row *r, float w, float k)
{
    char lines[LINES_MAX][LINE_LEN];
    return 92 + (float)wrap(r->sub, 28, w, k, lines, LINES_MAX) * 36;
}

static float preview_help_width(const row *r, float w, float k)
{
    return w - 48 - (r->stack_value ? 0 : tw(r->value, 32, false, k) + 56);
}

/** @brief The height of a row at width w (units), laid out like the mockups' row(). */
static float row_height(const row *r, float w, float k)
{
    char l[LINES_MAX][LINE_LEN];
    const float binding_height = 70;
    if (r->preview_card) {
        if (r->kind == K_PAGE)
            return 88;
        float width = preview_help_width(r, w, k);
        int title = wrap(r->title, 34, width, k, l, LINES_MAX);
        int help = wrap(r->sub, 28, width, k, l, LINES_MAX);
        float value = r->stack_value ? (focusable(r) && r->kind != K_BOOL ? 64 : 44) : 0;
        return 48 + (float)title * 40 + (float)help * 36 + value;
    }
    if (leading_choice(r))
        return tw(r->title, 40, false, k) + tw(r->value, 34, false, k) + 156 <= w ? 112 : 154;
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
        return binding_height;
    case K_BINDHEAD:
        return 40;
    case K_BIND: {
        int n = 1;
        for (int i = 0; i < 3; ++i) {
            int count = binding_lines(r, w, k, i, l);
            if (count > n)
                n = count;
        }
        return binding_height + 38 * (float)(n - 1);
    }
    case K_BUTTON:
        return 90;
    case K_GAME_PREVIEW:
        return preview_copy_height(r, w, k) + preview_background_height(r, w, k);
    case K_PICTURE:
        return r->h;
    case K_HERO:
        return 240;
    case K_SLIDER: {
        int n = slider_lines(r->sub, w - 88, k, l);
        float h = 56 + (n ? 48 + (float)(n - 1) * 40 : 0) + 56 + 46;
        if (r->stack_value)
            h += 48;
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
    if (r->npills && !inline_device_badge(r, w, k))
        end += 52;
    return end + 34;
}

/* ---- the controls page: a picture of the pad beside or over the bindings */

/** @brief The content width (units) from which the picture sits left of the rows; narrower, it sits over them. */
#define WIDE_MIN 2000.0f
#define CARD_PAD 30.0f
#define CARD_GAP 50.0f

enum { CARD_BESIDE, CARD_OVER_SIDE_TEXT, CARD_OVER_STACKED };

typedef struct card_plan {
    int mode;
    float picw, pich, h;
    float text_h;
    float text_w;
} card_plan;

/** @brief How tall the card is and how big its picture, for a card cardw units wide (the layouts of the approved mockups). */
static card_plan plan_card(unsigned model, float cardw, bool wide, float uh, float k)
{
    card_plan p = { 0 };
    const rl_pad_info *in = rl_pad_info_of(model);
    float asp = in && in->vw > 0 ? in->vh / in->vw : 0.78f;
    float inner = cardw - 2 * CARD_PAD;
    bool kbm = model == RL_PAD_KBM;
    char l[LINES_MAX][LINE_LEN];
    p.mode = wide ? CARD_BESIDE : (kbm || cardw < 1200) ? CARD_OVER_STACKED : CARD_OVER_SIDE_TEXT;
    p.picw = p.mode == CARD_OVER_SIDE_TEXT ? fminf(inner, cardw * 0.45f) : inner;
    if (p.mode == CARD_OVER_STACKED) {
        char text[160];
        snprintf(text, sizeof text, "The %s you play with. Pick a row, press a key or button to rebind.", rl_padview_name(model));
        int n = wrap(text, 30, inner, k, l, LINES_MAX);
        p.text_h = (float)n * 42 + 14;
        p.text_w = inner;
    }
    float cap = (wide ? 0.62f : 0.30f) * uh;
    float fixed = 2 * CARD_PAD + p.text_h + (kbm ? 130.0f : 0);
    if (p.picw * asp + fixed > cap && cap > fixed)
        p.picw = (cap - fixed) / asp;
    p.pich = p.picw * asp;
    p.h = p.pich + fixed;
    return p;
}

static int find_picture(const row *rows, int n)
{
    for (int i = 0; i < n; i++)
        if (rows[i].kind == K_PICTURE)
            return i;
    return -1;
}

/** @brief The top of the rows that scroll: the lowest of their tops, or fallback when every row stays. */
static float scroll_top(const row *rows, int n, float fallback)
{
    float top = 1e9f;
    for (int i = 0; i < n; i++)
        if (!rows[i].pin && rows[i].y < top)
            top = rows[i].y;
    return top < 1e9f ? top : fallback;
}

/**
 * @brief The controls page with its picture: the tabs and the picture card stay put; wide, the bindings and the rows
 * after them fill a column right of the card, narrow they follow under it. Returns the bottom of the rows that scroll.
 */
static float layout_controls(row *rows, int n, int pi, float x, float y, float cw, float k)
{
    float uw, uh;
    unit(&uw, &uh);
    bool wide = cw >= WIDE_MIN;
    float cardw = wide ? floorf((cw - CARD_GAP) * 0.48f) : cw;
    card_plan cp = plan_card((unsigned)rows[pi].art, cardw, wide, uh, k);
    float top = y;
    int leading = 0;
    bool pin_defaults = true;
    while (leading < n && rows[leading].col == COL_BEFORE_BINDINGS) {
        row *r = &rows[leading++];
        r->x = x;
        r->y = top;
        r->w = cw;
        r->h = row_height(r, cw, k);
        pin_defaults = pin_defaults && r->pin;
        top += r->h + 18;
    }
    for (int i = leading; i < n; i++)
        if (rows[i].kind == K_TABS) {
            rows[i].x = x;
            rows[i].y = top;
            rows[i].w = cw;
            rows[i].h = 70;
            rows[i].pin = pin_defaults;
            top += 70 + 30;
            break;
        }
    row *pic = &rows[pi];
    pic->x = x;
    pic->y = top;
    pic->w = cardw;
    pic->h = cp.h;
    pic->pin = pin_defaults;
    pic->col = cp.mode;
    float rx = wide ? x + cardw + CARD_GAP : x, rw = wide ? cw - cardw - CARD_GAP : cw;
    float cy = wide ? top : top + cp.h + 30;
    for (int i = leading; i < n; i++) {
        row *r = &rows[i];
        if (r->kind == K_TABS || r->kind == K_PICTURE)
            continue;
        r->pin = false;
        r->x = rx;
        r->w = rw;
        r->y = cy;
        r->h = row_height(r, rw, k);
        float g2 = r->kind == K_LABEL ? 4 : r->kind == K_NOTE ? 18 : r->kind == K_BIND ? 8 : 26;
        cy += r->h + g2;
    }
    g_info.layout = wide ? 1 : 2;
    return cy;
}

/** @brief Lays the rows out in ncols columns from (x, y), w wide each with gap; returns the bottom. */
static float layout(row *rows, int n, float x, float y, float cw, int ncols, float k)
{
    g_info.layout = 0;
    int pic = find_picture(rows, n);
    if (pic >= 0)
        return layout_controls(rows, n, pic, x, y, cw, k);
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
    static const char *const words[] = { "Next start", "All games", "In use now", "Default", "Next start", "In use" };
    const pal *c = d->c;
    if (kind == PL_DEVICE) {
        float w = tw(words[kind], 26, true, d->k) + 36;
        rect(d, x, y, w, 42, 21, c->card2, 1, 0, 0);
        text(d, x + w / 2, y + 21, words[kind], 26, c->acc, AC, true);
        return w;
    }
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

/** @brief The picture of the pad drawn once and kept: it is drawn again only when its size, its colors or the art change. */
static struct {
    uint8_t *px;
    uint32_t w, h;
    int model;
    uint32_t card_rgb, serial;
    char *svg;
    size_t svg_len;
    bool ok;
} g_pic;

typedef struct text_ctx {
    rl_tp_canvas cv;
} text_ctx;

static void pic_text(void *user, float x, float cy, float px, int anchor, const char *s, uint32_t rgb, float alpha, bool bold)
{
    text_ctx *t = user;
    (void)alpha;
    char plain[96];
    if (!rl_wu_has_font()) {
        size_t n = 0;
        for (const unsigned char *p = (const unsigned char *)s; *p && n + 1 < sizeof plain; p++) {
            if (*p < 0x80)
                plain[n++] = (char)*p;
            else if (p[0] == 0xe2 && p[1] == 0x86 && p[2] >= 0x90 && p[2] <= 0x93) {
                plain[n++] = "<^>v"[p[2] - 0x90];
                p += 2;
            } else if (*p >= 0xc0)
                plain[n++] = '?';
        }
        plain[n] = 0;
        s = plain;
    }
    float w = rl_wu_text_width(s, px, bold);
    if (anchor == RL_SVGR_TEXT_MIDDLE)
        x -= w / 2;
    else if (anchor == RL_SVGR_TEXT_END)
        x -= w;
    rl_wu_text(&t->cv, x, cy - px * 0.70f, px * 1.40f, s, px, bold, rgb);
}

/** @brief Draws the picture of model into the kept buffer (w by h pixels) over the card's color. */
static bool pic_render(unsigned model, uint32_t w, uint32_t h, uint32_t card_rgb)
{
    unsigned serial = rl_pad_art_serial();
    if (g_pic.px && g_pic.ok && g_pic.model == (int)model && g_pic.w == w && g_pic.h == h && g_pic.card_rgb == card_rgb &&
        g_pic.serial == serial)
        return true;
    free(g_pic.px);
    free(g_pic.svg);
    g_pic.px = malloc((size_t)w * h * 4);
    g_pic.svg = rl_pad_svg(model, NULL, 0, &g_pic.svg_len);
    g_pic.ok = false;
    if (!g_pic.px || !g_pic.svg)
        return false;
    uint8_t br = (uint8_t)(card_rgb >> 16), bg = (uint8_t)(card_rgb >> 8), bb = (uint8_t)card_rgb;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        g_pic.px[i * 4] = br;
        g_pic.px[i * 4 + 1] = bg;
        g_pic.px[i * 4 + 2] = bb;
        g_pic.px[i * 4 + 3] = 255;
    }
    text_ctx tc = { { g_pic.px, w, h, 0, 0, (int32_t)w, (int32_t)h } };
    rl_svgr_opts o = { .px = g_pic.px, .w = w, .h = h, .text = pic_text, .user = &tc };
    g_pic.model = (int)model;
    g_pic.w = w;
    g_pic.h = h;
    g_pic.card_rgb = card_rgb;
    g_pic.serial = serial;
    g_pic.ok = rl_svgr_render(g_pic.svg, g_pic.svg_len, &o);
    return g_pic.ok;
}

/** @brief A control's box in the picture's units on the card (units), from its hit area or its anchor circle. */
typedef struct cbox {
    float x0, y0, x1, y1, cx, cy;
    bool shaped;
} cbox;

static bool control_box(const rl_pad_info *in, const rl_pad_control *c, float px, float py, float su, cbox *b)
{
    if (!c)
        return false;
    if (c->has_hit) {
        b->x0 = px + (c->x0 - in->vx) * su;
        b->y0 = py + (c->y0 - in->vy) * su;
        b->x1 = px + (c->x1 - in->vx) * su;
        b->y1 = py + (c->y1 - in->vy) * su;
        b->shaped = true;
    } else if (c->has_anchor) {
        b->x0 = px + (c->ax - c->ar - in->vx) * su;
        b->y0 = py + (c->ay - c->ar - in->vy) * su;
        b->x1 = px + (c->ax + c->ar - in->vx) * su;
        b->y1 = py + (c->ay + c->ar - in->vy) * su;
        b->shaped = false;
    } else
        return false;
    b->cx = c->has_anchor ? px + (c->ax - in->vx) * su : (b->x0 + b->x1) / 2;
    b->cy = c->has_anchor ? py + (c->ay - in->vy) * su : (b->y0 + b->y1) / 2;
    return true;
}

/**
 * @brief Where the callout's label goes: a place near the control where it covers the least of the other controls and
 * stays inside the card, tried from below the control outward. Returns the label's box in x0..y1.
 */
static void place_label(const rl_pad_info *in, const cbox *t, const char *id, float px, float py, float su,
                        const float card[4], float lw, float lh, float out[4])
{
    static const float dirs[8][2] = { { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 }, { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    float best = 1e30f;
    float gap = fminf(t->x1 - t->x0, t->y1 - t->y0) / 2 + 56;
    float area = (in->vw * su) * (in->vh * su);
    float left_bias = t->cx < px + in->vw * su / 2 ? 1.0f : 0.0f;
    for (int i = 0; i < 24; i++) {
        float dx = dirs[i % 8][0], dy = dirs[i % 8][1], reach = i < 8 ? 0.8f : i < 16 ? 1.6f : 2.4f;
        float cx = t->cx + dx * gap * reach + dx * lw / 2, cy = t->cy + dy * gap * reach + dy * lh / 2;
        if (dx == 0)
            cx = t->cx;
        float x0 = cx - lw / 2, y0 = cy - lh / 2, x1 = x0 + lw, y1 = y0 + lh;
        float score = (float)(i % 8) * 40 + (float)(i / 8) * 150;
        if (x0 < card[0] + 10)
            score += 1e7f + (card[0] + 10 - x0) * 1000;
        if (x1 > card[2] - 10)
            score += 1e7f + (x1 - card[2] + 10) * 1000;
        if (y0 < card[1] + 10)
            score += 1e7f + (card[1] + 10 - y0) * 1000;
        if (y1 > card[3] - 10)
            score += 1e7f + (y1 - card[3] + 10) * 1000;
        if ((dx > 0) == (left_bias > 0.5f) && dx != 0)
            score += 20;
        for (uint32_t c = 0; c < in->ncontrols; c++) {
            const rl_pad_control *oc = &in->controls[c];
            if (!strcmp(oc->id, id))
                continue;
            cbox b;
            if (!control_box(in, oc, px, py, su, &b))
                continue;
            if ((b.x1 - b.x0) * (b.y1 - b.y0) > area * 0.15f)
                continue;
            float w = fminf(x1, b.x1) - fmaxf(x0, b.x0), h = fminf(y1, b.y1) - fmaxf(y0, b.y0);
            if (w > 0 && h > 0)
                score += w * h * 4;
        }
        if (score < best) {
            best = score;
            out[0] = x0;
            out[1] = y0;
            out[2] = x1;
            out[3] = y1;
        }
    }
}

/** @brief The point where the line from the middle of box b toward (tx, ty) leaves the control's edge (an ellipse in its box; a key is a rectangle). */
static void edge_point(const cbox *b, bool key, float tx, float ty, float *ex, float *ey)
{
    float hx = fmaxf((b->x1 - b->x0) / 2, 1), hy = fmaxf((b->y1 - b->y0) / 2, 1);
    float dx = tx - b->cx, dy = ty - b->cy;
    float t;
    if (key)
        t = 1 / fmaxf(fabsf(dx) / hx, fabsf(dy) / hy > 0 ? fabsf(dy) / hy : 1e-6f);
    else
        t = 1 / fmaxf(hypotf(dx / hx, dy / hy), 1e-6f);
    if (key && dx == 0 && dy == 0)
        t = 0;
    *ex = b->cx + dx * t;
    *ey = b->cy + dy * t;
}

static const char *keys_of(const row *r)
{
    return *r->sub ? r->sub : *r->sub2 ? r->sub2 : "Not set";
}

/** @brief The picture card of the controls page: the pad, the control of the focused row lit and a callout on it. */
static void draw_card(const dc *d, const row *r)
{
    const pal *c = d->c;
    uint32_t stage = M->dark ? c->card : 0xc3c8d1;
    float k = d->k;
    float x = r->x, y = r->y, w = r->w, h = r->h;
    rect(d, x, y, w, h, 28, stage, 1, 0, 0);
    unsigned model = (unsigned)r->art;
    const rl_pad_info *in = rl_pad_info_of(model);
    if (!in)
        return;
    float su, picw = 0, pich = 0, px, py;
    {
        float asp = in->vh / in->vw;
        float inner = w - 2 * CARD_PAD;
        float text_h = 0;
        if (r->col == CARD_OVER_STACKED) {
            char t[160], l[LINES_MAX][LINE_LEN];
            snprintf(t, sizeof t, "The %s you play with. Pick a row, press a key or button to rebind.", rl_padview_name(model));
            text_h = (float)wrap(t, 30, inner, k, l, LINES_MAX) * 42 + 14;
        }
        float room = h - 2 * CARD_PAD - text_h - (model == RL_PAD_KBM ? 130.0f : 0);
        picw = r->col == CARD_OVER_SIDE_TEXT ? fminf(inner, w * 0.45f) : inner;
        if (picw * asp > room)
            picw = room / asp;
        pich = picw * asp;
        px = x + (w - picw) / 2;
        py = y + CARD_PAD + text_h;
        su = picw / in->vw;
    }
    uint32_t pw = (uint32_t)(picw * k + 0.5f), ph = (uint32_t)(pich * k + 0.5f);
    int32_t bx = (int32_t)(px * k + 0.5f), by = (int32_t)((py + d->dy) * k + 0.5f);
    bool raster = M->cv.w && M->cv.h;
    uint32_t cw = raster ? M->cv.w : M->w, ch = raster ? M->cv.h : M->h;
    bool inside = pw && ph && bx >= 0 && by >= 0 && bx + (int32_t)pw <= (int32_t)cw && by + (int32_t)ph <= (int32_t)ch;
    /* The glyph test clips the destination, but the picture still has its own text labels. */
    if (inside && pic_render(model, pw, ph, stage) && raster) {
        for (uint32_t j = 0; j < ph; j++)
            memcpy(M->cv.px + ((size_t)((uint32_t)by + j) * M->cv.w + (size_t)bx) * 4, g_pic.px + (size_t)j * pw * 4, (size_t)pw * 4);
    }
    char l[LINES_MAX][LINE_LEN];
    if (r->col == CARD_BESIDE) {
        text(d, x + 36, y + h - 34, rl_padview_name(model), 26, M->dark ? c->sub : 0x3d4552, AL, false);
    } else {
        char t[160];
        snprintf(t, sizeof t, "The %s you play with. Pick a row, press a key or button to rebind.", rl_padview_name(model));
        float tw_ = r->col == CARD_OVER_STACKED ? w - 2 * CARD_PAD : w * 0.26f;
        int n = wrap(t, 30, tw_, k, l, LINES_MAX);
        for (int i = 0; i < n; i++)
            text(d, x + 40, y + 50 + (float)i * 42, l[i], 30, M->dark ? c->sub : 0x3d4552, AL, false);
    }
    float vx0 = px, vy0 = py;
    const row *fr = g_rows && M->focus >= 0 && M->focus < g_nrows ? &g_rows[M->focus] : NULL;
    for (int i = 0; g_rows && i < g_nrows; i++) {
        const row *br = &g_rows[i];
        if (br->kind != K_BIND || !br->d)
            continue;
        char bind[256];
        snprintf(bind, sizeof bind, "%s", rl_setting_binding(br->d->key));
        rl_padview_target tg[RL_PADVIEW_TARGETS];
        unsigned nt = rl_padview_targets(model, bind, tg, RL_PADVIEW_TARGETS);
        for (unsigned t = 0; t < nt; t++) {
            cbox b;
            if (control_box(in, rl_pad_control_find(model, tg[t].id), vx0, vy0, su, &b))
                add_hit(d, b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0, H_ROW, i);
        }
    }
    g_info.card[0] = x * k;
    g_info.card[1] = (y + d->dy) * k;
    g_info.card[2] = (x + w) * k;
    g_info.card[3] = (y + h + d->dy) * k;
    for (int i = 0; g_rows && i < g_nrows; i++)
        if (g_rows[i].kind == K_BIND) {
            const row *br = &g_rows[i];
            g_info.first_row[0] = br->x * k;
            g_info.first_row[1] = (br->y - M->scroll) * k;
            g_info.first_row[2] = (br->x + br->w) * k;
            g_info.first_row[3] = (br->y + br->h - M->scroll) * k;
            break;
        }
    g_info.model = (int)model;
    g_info.highlighted = 0;
    g_info.callout = false;
    if (!fr || fr->kind != K_BIND || !fr->d || M->sidebar)
        return;
    char bind[256];
    snprintf(bind, sizeof bind, "%s", rl_setting_binding(fr->d->key));
    rl_padview_target tg[RL_PADVIEW_TARGETS];
    unsigned nt = rl_padview_targets(model, bind, tg, RL_PADVIEW_TARGETS);
    if (!nt)
        return;
    float ring = fmaxf(3.0f, 5.0f * k);
    for (unsigned t = 0; t < nt; t++) {
        cbox b;
        const rl_pad_control *pc = rl_pad_control_find(model, tg[t].id);
        if (!control_box(in, pc, vx0, vy0, su, &b))
            continue;
        g_info.highlighted++;
        if (b.shaped && inside && raster && g_pic.ok) {
            char sid[48];
            snprintf(sid, sizeof sid, "ctl-%s", tg[t].id);
            rl_svgr_opts o = { .px = M->cv.px + ((size_t)by * M->cv.w + (size_t)bx) * 4, .w = pw, .h = ph,
                               .stride = (size_t)M->cv.w * 4, .only = sid, .tint_rgb = c->acc, .tint_alpha = 0,
                               .tint_stroke = ring / (pw / in->vw) };
            rl_svgr_render(g_pic.svg, g_pic.svg_len, &o);
        } else if (!b.shaped) {
            circle(d, b.cx, b.cy, (b.x1 - b.x0) / 2 + ring / k / 2, c->acc, 0, c->acc, ring / k);
        }
    }
    cbox tb;
    const rl_pad_control *tc = rl_pad_control_find(model, tg[0].anchor);
    if (!control_box(in, tc, vx0, vy0, su, &tb))
        return;
    g_info.control[0] = tb.x0 * k;
    g_info.control[1] = (tb.y0 + d->dy) * k;
    g_info.control[2] = tb.x1 * k;
    g_info.control[3] = (tb.y1 + d->dy) * k;
    char label[160];
    snprintf(label, sizeof label, "%s: %s", fr->title, keys_of(fr));
    float lw = tw(label, 30, true, k) + 48, lh = 56;
    float card[4] = { x, y, x + w, y + h }, lb[4];
    place_label(in, &tb, tg[0].id, vx0, vy0, su, card, lw, lh, lb);
    float tx = fminf(fmaxf(tb.cx, lb[0] + lh / 2), lb[2] - lh / 2), ty = fminf(fmaxf(tb.cy, lb[1]), lb[3]);
    float ex, ey;
    bool key = model == RL_PAD_KBM && !strncmp(tg[0].id, "key-", 4);
    edge_point(&tb, key, tx, ty, &ex, &ey);
    float dx = tx - ex, dy = ty - ey, dl = hypotf(dx, dy);
    if (dl > 1)
        rl_tp_line(&M->cv, ex * k, (ey + d->dy) * k, tx * k, (ty + d->dy) * k, fmaxf(2.5f, 4.0f * k), rl_tp_rgb(c->acc, 1));
    circle(d, ex, ey, 7, c->acc, 1, stage, 2);
    rect(d, lb[0], lb[1], lw, lh, lh / 2, c->acc, 1, 0, 0);
    text(d, lb[0] + lw / 2, lb[1] + lh / 2, label, 30, c->onacc, AC, true);
    g_info.callout = true;
    g_info.line[0] = ex * k;
    g_info.line[1] = (ey + d->dy) * k;
    g_info.line[2] = tx * k;
    g_info.line[3] = (ty + d->dy) * k;
    g_info.label[0] = lb[0] * k;
    g_info.label[1] = (lb[1] + d->dy) * k;
    g_info.label[2] = lb[2] * k;
    g_info.label[3] = (lb[3] + d->dy) * k;
    snprintf(g_info.label_text, sizeof g_info.label_text, "%s", label);
}

static bool editing_row(const row *rows, int n)
{
    return M->editing && !M->dialog && !M->sidebar && M->focus >= 0 && M->focus < n &&
           rows[M->focus].kind == K_SLIDER;
}

/** @brief The controls shown in the footer while a slider is being edited. */
static void edit_hint(const dc *d, float x, float y, float width)
{
    const char *change = "Left/Right: change", *keep = "Confirm: keep", *cancel = "Back: cancel";
    float a = tw(change, 28, true, d->k), b = tw(keep, 28, false, d->k), c = tw(cancel, 28, false, d->k);
    if (a + b + c + 80 <= width) {
        text(d, x, y, change, 28, d->c->text, AL, true);
        text(d, x + a + 40, y, keep, 28, d->c->sub, AL, false);
        text(d, x + a + b + 80, y, cancel, 28, d->c->sub, AL, false);
    } else {
        text(d, x, y - 20, change, 28, d->c->text, AL, true);
        text(d, x, y + 20, keep, 28, d->c->sub, AL, false);
        text(d, x + b + 30, y + 20, cancel, 28, d->c->sub, AL, false);
    }
}

static void draw_preview_card(const dc *d, const row *r, int index, bool focus)
{
    float x = r->x, y = r->y, w = r->w, h = r->h;
    if (r->kind == K_PAGE) {
        float width = tw(r->title, 32, false, d->k) + 52;
        button(d, x, y, width, h, r->title, false, focus, 32);
        add_hit(d, x, y, width, h, H_ROW, index);
        return;
    }
    rect(d, x, y, w, h, 24, d->c->card, 1, d->c->acc, focus ? 4 : 0);
    char lines[LINES_MAX][LINE_LEN];
    float width = preview_help_width(r, w, d->k), cy = y + 44;
    int title = wrap(r->title, 34, width, d->k, lines, LINES_MAX);
    for (int i = 0; i < title; i++, cy += 40)
        text(d, x + 24, cy, lines[i], 34, d->c->text, AL, false);
    int help = wrap(r->sub, 28, width, d->k, lines, LINES_MAX);
    for (int i = 0; i < help; i++, cy += 36)
        text(d, x + 24, cy, lines[i], 28, d->c->sub, AL, false);
    if (focusable(r))
        add_hit(d, x, y, w, h, H_ROW, index);
    if (focusable(r) && r->kind != K_BOOL) {
        float fill = tw(r->value, 32, false, d->k) + 56;
        float bx = r->stack_value ? x + 24 : x + w - fill - 20;
        float by = r->stack_value ? cy : y + (h - 56) / 2;
        if (focus && r->stack_value && help) {
            g_info.label[0] = (x + 24) * d->k;
            g_info.label[1] = (cy - 36 * (float)help - 19.6f + d->dy) * d->k;
            g_info.label[2] = g_info.label[0] + width * d->k;
            g_info.label[3] = (cy - 36 + 19.6f + d->dy) * d->k;
            g_info.control[0] = bx * d->k;
            g_info.control[1] = (by + d->dy) * d->k;
            g_info.control[2] = (bx + fill) * d->k;
            g_info.control[3] = (by + 56 + d->dy) * d->k;
        }
        rect(d, bx, by, fill, 56, 14, d->c->card2, 1, d->c->line, 2);
        text(d, bx + 14, by + 28, r->value, 32, d->c->text, AL, false);
        chevron(d, bx + fill - 18, by + 28, d->c->sub, false);
    } else if (r->stack_value) {
        text(d, x + 24, cy, r->value, 32, d->c->acc, AL, false);
    } else {
        text(d, x + w - 24, y + h / 2, r->value, 32, d->c->acc, AR, false);
    }
}

static void draw_game_preview(const dc *d, const row *r)
{
    const rl_menu_preview_image *img = &M->picture[r->on];
    float k = d->k, x = r->x, y = r->y, w = r->w;
    float bg = preview_background_height(r, w, k);
    text(d, x, y + 21, r->title, 34, d->c->text, AL, true);
    rect(d, x, y + 52, w, bg, 0, 0x090a0c, 1, 0, 0);
    if (img->w && img->h) {
        float width = preview_image_width(r, w, k), height = width * (float)img->h / (float)img->w;
        int32_t dw = (int32_t)lroundf(width * k), dh = (int32_t)lroundf(height * k);
        int32_t left = (int32_t)((x + (w - width) / 2) * k);
        int32_t top = (int32_t)((y + d->dy + 52 + (bg - height) / 2) * k);
        for (int32_t j = top < 0 ? -top : 0; j < dh && top + j < (int32_t)M->cv.h; j++) {
            for (int32_t i = left < 0 ? -left : 0; i < dw && left + i < (int32_t)M->cv.w; i++) {
                size_t src = ((size_t)j * img->h / (uint32_t)dh * img->w + (size_t)i * img->w / (uint32_t)dw) * 3;
                size_t dst = ((size_t)(top + j) * M->cv.w + (uint32_t)(left + i)) * 4;
                memcpy(M->cv.px + dst, img->rgb + src, 3);
                M->cv.px[dst + 3] = 255;
            }
        }
    }
    char lines[LINES_MAX][LINE_LEN];
    int n = wrap(r->sub, 28, w, k, lines, LINES_MAX);
    for (int i = 0; i < n; i++)
        text(d, x, y + bg + 82 + (float)i * 36, lines[i], 28, d->c->sub, AL, false);
}

static void draw_row(const dc *d, const row *r, int index, bool focus)
{
    if (r->preview_card) {
        draw_preview_card(d, r, index, focus);
        return;
    }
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
    case K_GAME_PREVIEW:
        draw_game_preview(d, r);
        return;
    case K_PICTURE:
        draw_card(d, r);
        return;
    case K_BINDHEAD: {
        static const char *const headings[] = {"BUTTON", "KEYBOARD", "CONTROLLER"};
        for (int i = 0; i < 3; ++i) {
            float size = 26 * fminf(1, binding_width(w, i) / tw(headings[i], 26, true, k));
            text(d, x + binding_column(w, i), y + 24, headings[i], size, c->sub, AL, true);
        }
        return;
    }
    case K_BIND:
        rect(d, x, y, w, h, 18, c->card, 1, ring, rsw);
        for (int i = 0; i < 3; ++i) {
            int n = binding_lines(r, w, k, i, l);
            float yy = y + (h - 38 * (float)(n - 1)) / 2;
            float size = i == 0 ? 34 : 32;
            uint32_t ink = i == 0 || (i == 1 ? *r->sub : *r->sub2) ? c->text : c->sub;
            for (int j = 0; j < n; ++j, yy += 38) {
                float fit = fminf(1, binding_width(w, i) / tw(l[j], size, i == 0, k));
                text(d, x + binding_column(w, i), yy, l[j], size * fit, ink, AL, i == 0);
            }
        }
        add_hit(d, x, y, w, h, H_ROW, index);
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
        if (!r->stack_value)
            text(d, x + w - 44, y + 56, r->value, 34, r->locked ? c->sub : c->acc, AR, false);
        float yy = y + 56;
        if (r->stack_value) {
            yy += 48;
            text(d, x + 44, yy, r->value, 34, r->locked ? c->sub : c->acc, AL, false);
        }
        int sn = slider_lines(r->sub, w - 88, k, l);
        for (int i = 0; i < sn; i++) {
            yy += i ? 40 : 48;
            text(d, x + 44, yy, l[i], 30, c->sub, AL, false);
        }
        float ty = yy + 56, f = r->frac < 0 ? 0 : r->frac > 1 ? 1 : r->frac;
        bool edit = focus && M->editing && w > 170;
        if (focus && M->editing)
            rect(d, x - 10, y - 10, w + 20, h + 20, 36, 0, 0, c->acc, 3);
        float inset = edit ? 85 : 44;
        float track = w - 2 * inset;
        if (edit) {
            chevron(d, x + 57, ty, c->acc, true);
            chevron(d, x + w - 44, ty, c->acc, false);
        }
        uint32_t ink = r->locked ? c->sub : c->acc;
        rect(d, x + inset, ty - 7, track, 14, 7, c->track, 1, 0, 0);
        rect(d, x + inset, ty - 7, track * f, 14, 7, ink, 1, 0, 0);
        circle(d, x + inset + track * f, ty, 22, ink, 1, 0, 0);
        float px = x + 44;
        for (int i = 0; i < r->npills; i++)
            px += pill(d, px, ty + 34, r->pills[i]) + 14;
        if (focusable(r))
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
    bool compact_choice = leading_choice(r);
    float lx = x + (r->kind == K_RADIO ? 120 : 44);
    float rr = nav || r->kind == K_BOOL ? 110 : 44;
    if (r->value[0] && rr < tw(r->value, 34, false, k) + 130)
        rr = tw(r->value, 34, false, k) + 130;
    int tl = wrap(r->title, 40, compact_choice ? w - 88 : x + w - rr - lx, k, l, LINES_MAX);
    float cy = y + (compact_choice ? (h > 112 ? 51 : h / 2) : 56);
    uint32_t title_ink = compact_choice && r->locked ? c->sub : c->text;
    for (int i = 0; i < tl; i++, cy += 46)
        text(d, lx, cy, l[i], 40, title_ink, AL, false);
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
    if (inline_device_badge(r, w, k)) {
        pill(d, lx + tw(r->title, 40, false, k) + 28, cy - 21, PL_DEVICE);
    } else if (r->npills) {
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
        chevron(d, x + w - 44, mid, compact_choice && r->locked ? c->sub : c->acc, false);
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
        text(d, x + w - (nav ? 90 : 44), compact_choice && h > 112 ? y + 108 : mid, r->value, 34,
             r->locked ? c->sub : c->acc, AR, false);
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

static void notice_scrollbar(const dc *d, float x, float y, float view, float full, float offset);

/**
 * @brief The pause sheet: the buttons in a card, and the hint lines below the card, on one line where the window is
 * wide enough for both and on two where it is not (the approved mockup).
 */
static void draw_pause(float k, float uw, float uh)
{
    pitem it[PITEMS_MAX];
    int n = pause_items(it);
    const char *pad = rl_menu_pad_shortcut();
    const char *h1[] = { rl_menu_key_shortcut(), pad ? pad : "opens this" };
    if (M->disk_list) {
        h1[0] = "Enter";
        h1[1] = "insert";
    }
    const char *action = NULL;
    const char *extra = rl_menu_extra_shortcut(&action);
    if (M->disk_list) {
        extra = "Esc";
        action = "back";
    }
    const char *h2[] = { extra, action };
    float w = 1000;
    float l1 = tw(h1[0], 28, true, k) + 28 + 12 + tw(h1[1], 28, false, k);
    float l2 = extra ? 40 + tw(h2[0], 28, true, k) + 28 + 12 + tw(h2[1], 28, false, k) : 0;
    bool one = !extra || l1 + l2 <= uw - 80;
    float hint_h = M->keyboard ? (one ? 40 : 90) : 0;
    float h = 230 + (float)n * 140 + 40;
    float total = h + (M->keyboard ? 40 + hint_h : 0);
    float need = total + 80;
    if (need * k > (float)M->h) {
        k = (float)M->h / need;
        uw = (float)M->w / k;
        uh = (float)M->h / k;
        one = !extra || l1 + l2 <= uw - 80;
        hint_h = M->keyboard ? (one ? 40 : 90) : 0;
    }
    g_pause_hint_lines = M->keyboard ? (one ? 1 : 2) : 0;
    dc d = { k, 0, P() };
    fill_px(0, 0, (int32_t)M->w, (int32_t)M->h, 0, 0.6f);
    total = h + (M->keyboard ? 40 + hint_h : 0);
    float x = uw / 2 - w / 2, y = uh / 2 - total / 2;
    rect(&d, x, y, w, h, 36, M->dark ? 0x1b1d22 : 0xffffff, 1, 0x555555, 4);
    text(&d, uw / 2, y + 90, M->disk_list ? "Change disk" : "Paused", 52, d.c->text, AC, false);
    for (int i = 0; i < n; i++) {
        float yy = y + 220 + (float)i * 140;
        bool f = i == M->pause_focus;
        rect(&d, x + 80, yy - 55, w - 160, 110, 26, d.c->card2, 1, it[i].inserted && !f ? d.c->green : d.c->acc, f || it[i].inserted ? 5 : 0);
        const char *label = it[i].id == PI_DISKS && !rl_wu_has_font() ? "Change disk..." : it[i].label;
        text(&d, uw / 2, yy, label, 40, d.c->text, AC, false);
        if (it[i].inserted) {
            float tx = tw("Inserted", 28, true, k) + 44;
            rect(&d, x + w - 80 - 30 - tx, yy - 21, tx, 42, 21, d.c->green, 1, 0, 0);
            text(&d, x + w - 80 - 30 - tx / 2, yy, "Inserted", 28, d.c->ongreen, AC, true);
        } else if (it[i].chevron)
            chevron(&d, x + w - 80 - 50, yy, d.c->sub, false);
        else if (*it[i].key)
            keycap(&d, x + w - 80 - 30 - tw(it[i].key, 28, true, k) - 28, yy, it[i].key);
        add_hit(&d, x + 80, yy - 55, w - 160, 110, H_PAUSE, i);
    }
    if (M->disk_list && M->disk_total > DISK_ROWS)
        notice_scrollbar(&d, x + w - 44, y + 165, DISK_ROWS * 140 - 30,
                         (float)M->disk_total * 140 - 30, (float)M->disk_top * 140);
    if (M->keyboard) {
        float hy = y + h + 40;
        if (one) {
            hints(&d, uw / 2 - (l1 + l2) / 2, hy, h1, 2);
            if (extra)
                hints(&d, uw / 2 - (l1 + l2) / 2 + l1 + 40, hy, h2, 2);
        } else {
            hints(&d, uw / 2 - l1 / 2, hy, h1, 2);
            hints(&d, uw / 2 - (l2 - 40) / 2, hy + 50, h2, 2);
        }
    }
}

static int game_preview_row(const row *rows, int n)
{
    for (int i = 0; i < n; i++)
        if (rows[i].kind == K_GAME_PREVIEW)
            return i;
    return -1;
}

static float fit_game_preview(row *rows, int n, int preview, float foot, float k)
{
    if (preview < 0)
        return 0;
    row *r = &rows[preview];
    float old_h = r->h;
    float room = foot - r->y - preview_copy_height(r, r->w, k) - 56;
    r->preview_max_h = fmaxf(1, room);
    r->h = row_height(r, r->w, k);
    float dy = r->h - old_h;
    for (int i = preview + 1; i < n; i++)
        rows[i].y += dy;
    return dy;
}

/** @brief The settings screen on a landscape window: the top bar, the pages, the rows, the hints. */
static void draw_two_pane(float k, float uw, float uh, row *rows, int n, const char *title, bool two_ok)
{
    const pal *c = P();
    dc d = { k, 0, c };
    fill_px(0, 0, (int32_t)M->w, (int32_t)M->h, c->bg, 1);
    float sw = uw >= 1600 ? 600 : 420;
    float cx = sw + 70, cw = uw - cx - 70, foot = uh - 96;
    const char *device_hint = n && rows[n - 1].kind == K_DEVICE_HINT ? rows[--n].title : NULL;
    if (device_hint)
        foot -= 58;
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
    int preview = game_preview_row(rows, n);
    if (*M->choice_key || preview >= 0)
        msg = NULL;
    char ml[LINES_MAX][LINE_LEN];
    int nm = msg ? wrap(msg, 30, cw - 20, k, ml, LINES_MAX) : 0;
    ty += (float)nm * 42 + (nm ? 20 : 0);
    layout(rows, n, cx, ty, cw, ncols, k);
    fit_game_preview(rows, n, preview, foot, k);
    float sy = scroll_top(rows, n, ty);
    float right = cx, bottom = sy;
    for (int i = 0; i < n; i++) {
        if (rows[i].pin)
            continue;
        right = fmaxf(right, rows[i].x + rows[i].w);
        bottom = fmaxf(bottom, rows[i].y + rows[i].h);
    }
    /* keep the focused row in sight */
    bool editing = editing_row(rows, n);
    float clear = editing ? 24 : 0;
    float view = foot - 20 - sy;
    if (!M->sidebar && M->focus >= 0 && M->focus < n && !rows[M->focus].pin) {
        const row *r = &rows[M->focus];
        if (r->y + r->h - M->scroll > sy + view - clear)
            M->scroll = r->y + r->h - sy - view + clear;
        if (r->y - M->scroll < sy)
            M->scroll = r->y - sy;
    }
    float most = bottom - sy - view + clear;
    if (M->scroll > most)
        M->scroll = most;
    if (M->scroll < 0)
        M->scroll = 0;
    d.dy = -M->scroll;
    for (int i = 0; i < n; i++)
        if (!rows[i].pin && rows[i].y + rows[i].h - M->scroll > sy - 10 && rows[i].y - M->scroll < foot)
            draw_row(&d, &rows[i], i, !M->sidebar && !M->dialog && i == M->focus);
    /* what lies outside the content is drawn over it */
    d.dy = 0;
    fill_px(0, 0, (int32_t)M->w, (int32_t)((sy - 12) * k), c->bg, 1);
    for (int i = 0; i < n; i++)
        if (rows[i].pin)
            draw_row(&d, &rows[i], i, !M->sidebar && !M->dialog && i == M->focus);
    fill_px(0, (int32_t)(foot * k), (int32_t)M->w, (int32_t)M->h, c->bg, 1);
    fill_px(0, 0, (int32_t)(sw * k), (int32_t)M->h, c->bg, 1);
    float fade = foot - 120;
    if (preview >= 0) {
        const row *r = &rows[preview];
        float end = r->y + r->h - M->scroll;
        if (end <= foot)
            fade = fmaxf(fade, end);
    }
    if (!M->sidebar && M->focus >= 0 && M->focus < n) {
        const row *r = &rows[M->focus];
        fade = fmaxf(fade, r->y + r->h - (r->pin ? 0 : M->scroll) + 4);
    }
    if (bottom - M->scroll > foot && !editing)
        for (int i = 0; i < 12; i++) {
            float y = foot - 120 + (float)i * 10;
            if (y >= fade)
                fill_px((int32_t)((sw + 2) * k), (int32_t)(y * k), (int32_t)M->w, (int32_t)((y + 10) * k),
                        c->bg, (float)(i + 1) / 13.0f);
        }
    if (most > 0 && view > clear) {
        float u = uh / 1080, x = right + 15 * u, width = 12 * u * (ncols == 1 ? 1.28f : 1);
        float inset = ncols == 2 ? 2 : 0;
        float top = sy - 12 + inset, span = foot - inset - top, all = bottom - sy;
        rect(&d, x, top, width, span, 7 * u, M->dark ? 0x414956 : c->track, 1, 0, 0);
        rect(&d, x, top + span * M->scroll / all, width, span * (view - clear) / all, 7 * u,
             M->dark ? 0x89b4ff : c->acc, 1, 0, 0);
    }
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
        keycap(&d, uw - 40 - bw - 40 - 60, 75, rl_menu_key_shortcut());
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
    if (device_hint) {
        text(&d, cx + 4, foot + 29, device_hint, 30, c->sub, AL, false);
        foot += 58;
    }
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
    if (editing) {
        edit_hint(&d, 40, foot + 50, uw - 80);
    } else if (M->keyboard && kbw > uw) {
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
    bool editing = editing_row(rows, n);
    float top = 70, cy0 = top + 170, foot = uh - 40 - (editing ? 110 : 0);
    const char *device_hint = n && rows[n - 1].kind == K_DEVICE_HINT ? rows[--n].title : NULL;
    if (device_hint)
        foot -= 58;
    float bottom = layout(rows, n, 40, cy0, uw - 80, 1, k);
    bottom += fit_game_preview(rows, n, game_preview_row(rows, n), foot, k);
    float sy = scroll_top(rows, n, cy0);
    float view = foot - sy - (editing ? 24 : 0);
    if (M->focus >= 0 && M->focus < n && !rows[M->focus].pin) {
        const row *r = &rows[M->focus];
        if (r->y + r->h - M->scroll > sy + view)
            M->scroll = r->y + r->h - sy - view;
        if (r->y - M->scroll < sy)
            M->scroll = r->y - sy;
    }
    if (M->scroll > bottom - sy - view)
        M->scroll = bottom - sy - view;
    if (M->scroll < 0)
        M->scroll = 0;
    d.dy = -M->scroll;
    for (int i = 0; i < n; i++)
        if (!rows[i].pin && rows[i].y + rows[i].h - M->scroll > sy - 10 && rows[i].y - M->scroll < uh)
            draw_row(&d, &rows[i], i, !M->dialog && i == M->focus);
    d.dy = 0;
    fill_px(0, 0, (int32_t)M->w, (int32_t)((sy - 12) * k), c->bg, 1);
    for (int i = 0; i < n; i++)
        if (rows[i].pin)
            draw_row(&d, &rows[i], i, !M->dialog && i == M->focus);
    bool back = !M->home || *M->choice_key || *M->sub;
    if (back) {
        chevron(&d, 44, top + 70, c->text, true);
        add_hit(&d, 0, top, 100, 130, H_BACKARROW, 0);
    }
    text(&d, back ? 100 : 50, top + 70, title, 52, c->text, AL, true);
    fill_px(0, (int32_t)((top + 130) * k), (int32_t)M->w, (int32_t)((top + 132) * k), c->line, 1);
    if (device_hint) {
        fill_px(0, (int32_t)(foot * k), (int32_t)M->w, (int32_t)M->h, c->bg, 1);
        text(&d, 40, foot + 29, device_hint, 30, c->sub, AL, false);
    }
    if (editing) {
        fill_px(0, (int32_t)(foot * k), (int32_t)M->w, (int32_t)M->h, c->bg, 1);
        fill_px(0, (int32_t)(foot * k), (int32_t)M->w, (int32_t)((foot + 2) * k), c->line, 1);
        edit_hint(&d, 40, foot + 55, uw - 80);
    }
    if (M->dialog)
        draw_dialog(&d, uw, uh);
}


static float graphics_scale(bool phone)
{
    float k = M->scale > 0 ? M->scale * 2 : phone ? 1 : fminf(1.5625f, fmaxf(1, M->w / 1280.0f));
    return fminf(k, fminf(M->w / (phone ? 320.0f : 761.0f), M->h / 325.0f));
}

static void graphics_track(const row *r, bool phone, float *first, float *last)
{
    float pad = phone ? 18 : 28;
    *first = r->x + (phone ? pad : r->w * 0.62f);
    *last = r->x + r->w - pad;
}

static float graphics_slider(const dc *d, row *r, bool phone, bool draw, bool focus)
{
    const pal *c = d->c;
    float x = r->x, y = r->y, w = r->w, h = phone ? 118 : 76;
    if (!draw)
        return h;
    uint32_t muted = M->dark ? 0xadb4bf : c->sub;
    uint32_t ink = r->locked ? muted : c->acc;
    float inset = focus ? 1 : 0;
    rect(d, x + inset, y + inset, w - 2 * inset, h - 2 * inset, 13,
         r->locked ? (M->dark ? 0x191c21 : c->card2) : c->card, 1, c->acc, focus ? 2 : 0);
    float first, last;
    graphics_track(r, phone, &first, &last);
    float left = x + (phone ? 15 : 21.6f), track_y = y + (phone ? 78 : 32);
    text(d, left, y + 24, r->title, phone ? 17.28f : 19.68f, r->locked ? muted : c->text, AL, false);
    text(d, left, y + 46, r->sub, phone ? 14.4f : 15.2f, muted, AL, false);
    float f = fminf(1, fmaxf(0, r->frac));
    rect(d, first, track_y - 2.5f, last - first, 5, 2.5f, c->track, 1, 0, 0);
    rect(d, first, track_y - 2.5f, (last - first) * f, 5, 2.5f, ink, 1, 0, 0);
    circle(d, first + (last - first) * f, track_y, 8, ink, 1, 0, 0);
    text(d, first, track_y + 21, r->d->slider_min_label, 13, muted, AL, false);
    text(d, last, track_y + 21, r->d->slider_max_label, 13, muted, AR, false);
    return h;
}

/** @brief Measures and paints the same card; narrow cards may put the value below the name. */
static float graphics_card(const dc *d, row *r, int index, bool phone, bool draw)
{
    const pal *c = d->c;
    bool focus = index == M->focus && !M->sidebar && !M->dialog && !r->locked;
    if (r->kind == K_SLIDER && r->d && r->d->slider_min_label && r->d->slider_max_label)
        return graphics_slider(d, r, phone, draw, focus);
    bool radio = r->kind == K_RADIO, arrow_right = !radio && !r->locked;
    float x = r->x, y = r->y, w = r->w;
    if (r->kind == K_LABEL) {
        if (draw)
            text(d, x, y + 23, r->title, 17, c->sub, AL, true);
        return 40;
    }
    if (r->kind == K_DEVICE_HINT && r->d && r->d->game_only) {
        float size = phone ? 14.4f : 15.36f;
        char hint[LINES_MAX][LINE_LEN];
        int lines = wrap(r->title, size, w, d->k, hint, LINES_MAX);
        if (draw)
            for (int i = 0; i < lines; i++)
                text(d, x + 2, y + (i + 0.5f) * 1.36f * size, hint[i], size, c->sub, AL, false);
        return lines * 1.36f * size;
    }
    float pad = phone ? 15 : 21.6f, diameter = phone ? 19 : 21.4f;
    float left = x + pad + (radio ? diameter + (phone ? 12 : 16) : 0);
    float right = x + w - pad - (arrow_right ? (phone ? 27 : 31) : 0);
    float width = right - left;
    float name = phone ? 17.28f : 19.68f, desc = phone ? 14.4f : 15.2f;
    float value = radio ? (phone ? 12.2f : 13.92f) : (phone ? 16 : 17.28f);
    bool simple = radio && r->d && r->d->game_only;
    const char *v = radio ? (r->locked ? "Unavailable" : r->selected && !simple ? "Selected" : "") :
                    r->kind == K_ALLNAV ? "" : r->sub;
    const char *help = radio || r->kind == K_ALLNAV ? r->sub : r->sub2;
    char names[LINES_MAX][LINE_LEN], values[LINES_MAX][LINE_LEN], lines[LINES_MAX][LINE_LEN];
    bool show_default = simple && r->npills && r->pills[0] == PL_DEFAULT;
    float title_width = width - (show_default ? tw("Default", 13, true, d->k) + 12 : 0);
    int nn = wrap(r->title, name, title_width, d->k, names, LINES_MAX);
    int nv = wrap(v, value, width, d->k, values, LINES_MAX);
    bool stack = nv && (nn > 1 || nv > 1 || tw(r->title, name, false, d->k) + tw(v, value, false, d->k) + 8 > width);
    char phrase[LINE_LEN];
    size_t len = strlen(help);
    snprintf(phrase, sizeof phrase, "%.253s%s", help, len && !strchr(".!?", help[len - 1]) ? "." : "");
    int nl = wrap(phrase, desc, width, d->k, lines, LINES_MAX);
    bool next = false;
    for (int i = 0; i < r->npills; i++)
        next |= r->pills[i] == PL_NEXT || r->pills[i] == PL_PENDING;
    float last = nl ? tw(lines[nl - 1], desc, false, d->k) : 0;
    bool extra = next && (!nl || last + 12 + tw("Next start", 13, true, d->k) > width);
    float head = 1.36f * (nn * name + (stack ? nv * value : 0)) + (stack ? 2.7f : 0);
    float body = head + 5.2f + (nl + extra) * 1.36f * desc;
    float h = fmaxf(phone ? 76 : 72, body + (phone ? 26.2f : 27.2f));
    if (!draw)
        return h;
    uint32_t muted = M->dark ? 0xadb4bf : c->sub;
    float inset = focus ? 1 : 0;
    rect(d, x + inset, y + inset, w - 2 * inset, h - 2 * inset, 13, r->locked ? (M->dark ? 0x191c21 : c->card2) : c->card,
         1, c->acc, focus ? 2 : 0);
    if (radio) {
        float cx = x + pad + diameter / 2;
        circle(d, cx, y + h / 2, diameter / 2 - 1, 0, 0, r->selected ? c->acc : c->pic, 2);
        if (r->selected)
            circle(d, cx, y + h / 2, diameter / 2 - 5, c->acc, 1, 0, 0);
    } else if (arrow_right) {
        dc ch = { d->k / 2, d->dy * 2, c };
        chevron(&ch, (x + w - pad - 3) * 2, (y + h / 2) * 2, c->acc, false);
    }
    float start = y + (h - body) / 2;
    for (int i = 0; i < nn; i++)
        text(d, left, start + (i + 0.5f) * 1.36f * name, names[i], name, r->locked ? muted : c->text, AL, false);
    if (show_default && nn)
        text(d, left + tw(names[nn - 1], name, false, d->k) + 10, start + (nn - 0.5f) * 1.36f * name,
             "Default", 13, c->acc, AL, true);
    for (int i = 0; i < nv; i++) {
        float cy = stack ? start + head - (nv - i - 0.5f) * value * 1.36f : start + name * 0.68f;
        text(d, stack ? left : right, cy, values[i], value, r->locked ? muted : c->acc, stack ? AL : AR, false);
    }
    float cy = start + head + 5.2f + desc * 0.68f;
    for (int i = 0; i < nl; i++)
        text(d, left, cy + i * desc * 1.36f, lines[i], desc, muted, AL, false);
    if (next)
        text(d, left + (extra ? 0 : last + 12), cy + (nl + extra - 1) * desc * 1.36f, "Next start", 13, c->amber, AL, true);
    return h;
}

static void graphics_chrome(const dc *d, float w, float top, float foot, float side)
{
    const pal *c = d->c;
    uint32_t muted = M->dark ? 0xadb4bf : c->sub;
    float pad = w * 0.0155f;
    text(d, pad, top / 2 - 10, "relift", 20.16f, c->text, AL, true);
    text(d, pad, top / 2 + 14, "Settings", 15, muted, AL, false);
    const char *back = M->launcher ? "Start game" : "Back to game";
    float bw = tw(back, 16, true, d->k) + 42;
    button(d, w - pad - bw, top / 2 - 21, bw, 42, back, true, false, 16);
    add_hit(d, w - pad - bw, top / 2 - 21, bw, 42, H_TOP, 0);
    rect(d, 0, top - 1, w, 1, 0, c->line, 1, 0, 0);
    rect(d, side - 1, top, 1, foot - top, 0, c->line, 1, 0, 0);
    const char *names[PAGES_MAX];
    int n = pages(names, PAGES_MAX);
    float step = fminf(71.45f, (foot - top - 24) / n);
    for (int i = 0; i < n; i++) {
        float y = top + 18 + step * i, h = step - 6;
        bool sel = i == M->page;
        if (sel) {
            rect(d, 13, y, side - 26, h, 12, c->card2, 1, c->acc, M->sidebar ? 2 : 0);
            rect(d, 13, y + h / 4, 5, h / 2, 2.5f, c->acc, 1, 0, 0);
        }
        bool sub = step >= 60 && side > 230;
        float size = fminf(18.4f, h * 0.72f);
        text(d, 35, y + h / 2 - (sub ? 10 : 0), page_title(names[i]), size, c->text, AL, sel);
        if (sub) {
            const char *s = sub_of(names[i]);
            if (tw(s, 13.92f, false, d->k) < side - 52)
                text(d, 35, y + h / 2 + 13, s, 13.92f, muted, AL, false);
        }
        add_hit(d, 13, y, side - 26, h, H_PAGE, i);
    }
    rect(d, 0, foot, w, 1, 0, c->line, 1, 0, 0);
    static const char *const hints_gfx[] = { "A", "Choose", "B", "Back", "L / R", "Pages" };
    float x = pad;
    for (int i = 0; i < 6; i += 2) {
        float kw = tw(hints_gfx[i], 14.56f, true, d->k) + 18;
        rect(d, x, foot + 12, kw, 27, 7, c->card2, 1, 0, 0);
        text(d, x + kw / 2, foot + 25.5f, hints_gfx[i], 14.56f, c->text, AC, true);
        x += kw + 10;
        x += text(d, x, foot + 25.5f, hints_gfx[i + 1], 14.56f, c->body, AL, false) + 22;
    }
    bool browsing = *M->choice_key != '\0';
    float cy = foot + 25.5f;
    float label = text(d, w - pad, cy, browsing ? "Browse choices" : "Change choice", 14.56f, muted, AR, false);
    float edge = w - pad - label;
    const float scale = 0.55f;
    dc glyph = { d->k * scale, d->dy / scale, c };
    if (browsing) {
        arrow(&glyph, (edge - 25) / scale, cy / scale, true, muted);
        arrow(&glyph, (edge - 11) / scale, cy / scale, false, muted);
    } else {
        chevron(&glyph, (edge - 20) / scale, cy / scale, muted, true);
        chevron(&glyph, (edge - 7) / scale, cy / scale, muted, false);
    }
}

static void draw_graphics(row *rows, int n, const char *title)
{
    const pal *c = P();
    bool phone = portrait() || M->w <= 760;
    float k = graphics_scale(phone);
    float w = M->w / k, h = M->h / k;
    dc d = { k, 0, c };
    float top = phone ? 0 : fmaxf(72, fminf(122, h * 0.094f));
    float foot = phone ? h : h - 51.2f, side = phone ? 0 : w * 0.2345f;
    float pad = phone ? 15 : fminf(56, fmaxf(20, w * 0.0274f));
    float x = side + pad, width = w - x - pad;
    bool back = phone || *M->choice_key;
    float indent = phone ? 28 : back ? 35 : 0;
    float heading = phone ? 23.04f : 27.2f, small = phone ? 12.64f : 15.2f;
    float desc = phone ? 14.4f : 15.36f, bar = back ? 44 : 34;
    char gpu[LINES_MAX][LINE_LEN], summary[LINES_MAX][LINE_LEN];
    int ng = *M->adapter ? wrap(M->adapter, small, width * 0.4f, k, gpu, LINES_MAX) : 0;
    float gw = 0;
    for (int i = 0; i < ng; i++)
        gw = fmaxf(gw, tw(gpu[i], small, false, k));
    float title_width = width - indent - gw - 6;
    float measured = tw(title, heading, true, k);
    if (measured > title_width)
        heading *= title_width / measured;
    bar = fmaxf(bar, ng * 1.36f * small);
    float cy = top + (phone ? 10.72f : 18.88f) + bar / 2;
    int ns = wrap(M->summary, desc, width - (phone ? 12 : 0), k, summary, LINES_MAX);
    float sy = cy + bar / 2 + (phone ? 3.68f : 7.36f);
    float start = sy + ns * desc * 1.36f + (phone ? 14.16f : 19.6f);
    float bottom = start;
    for (int i = 0; i < n; i++) {
        row *r = &rows[i];
        r->x = x;
        r->y = bottom;
        r->w = width;
        r->h = graphics_card(&d, r, i, phone, false);
        bottom += r->h + (phone ? 10 : 10.4f);
    }
    if (!M->sidebar && M->focus >= 0 && M->focus < n) {
        const row *r = &rows[M->focus];
        M->scroll = fminf(r->y - start, fmaxf(M->scroll, r->y + r->h - foot + 6));
    }
    M->scroll = fmaxf(0, fminf(M->scroll, bottom - foot));
    d.dy = -M->scroll;
    fill_px(0, 0, M->w, M->h, c->bg, 1);
    for (int i = 0; i < n; i++) {
        row *r = &rows[i];
        float first = fmaxf(start - 2, r->y + d.dy), last = fminf(foot, r->y + d.dy + r->h);
        if (first >= last)
            continue;
        graphics_card(&d, r, i, phone, true);
        if (focusable(r) && !M->dialog)
            add_hit(&d, x, first - d.dy, width, last - first, H_ROW, i);
    }
    d.dy = 0;
    fill_px(0, 0, M->w, (int32_t)((start - 2) * k), c->bg, 1);
    fill_px(0, (int32_t)(foot * k), M->w, M->h, c->bg, 1);
    if (!phone)
        graphics_chrome(&d, w, top, foot, side);
    if (back) {
        dc ch = { k / 2, 0, c };
        chevron(&ch, (x + 12) * 2, cy * 2, c->text, true);
        add_hit(&d, x - 10, cy - 22, indent + 20, 44, H_BACKARROW, 0);
    }
    text(&d, x + indent, cy, title, heading, c->text, AL, true);
    uint32_t muted = M->dark ? 0xadb4bf : c->sub;
    for (int i = 0; i < ng; i++)
        text(&d, w - pad, cy + (i + 0.5f - ng / 2.0f) * small * 1.36f, gpu[i], small, muted, AR, false);
    for (int i = 0; i < ns; i++)
        text(&d, x, sy + (i + 0.5f) * desc * 1.36f, summary[i], desc, muted, AL, false);
    if (M->dialog) {
        g_nhits = 0;
        dc dialog = { k / 2, 0, c };
        draw_dialog(&dialog, w * 2, h * 2);
    }
}

/* ---- licenses: the approved runtime list and full-text reader */

enum notice_style { N_NORMAL, N_BOLD, N_CENTER, N_RULE, N_GAP };

typedef struct notice_line {
    size_t start, len;
    float y;
    enum notice_style style;
} notice_line;

static struct {
    const rl_notice *doc;
    char *text;
    notice_line *lines;
    size_t n, cap;
    float width, size, leading, height;
    bool font, failed;
} g_wrap;

void rl_menu_notices_clear_layout(void)
{
    free(g_wrap.text);
    free(g_wrap.lines);
    memset(&g_wrap, 0, sizeof g_wrap);
}

static bool notice_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static size_t notice_trim(const char *s, size_t p, size_t e)
{
    while (e > p && notice_space(s[e - 1]))
        e--;
    return e;
}

static bool notice_rule(const char *s, size_t len)
{
    if (len < 8)
        return false;
    for (size_t i = 0; i < len; i++)
        if (s[i] != '=' && s[i] != '-')
            return false;
    return true;
}

static bool notice_begin(const char *s, size_t len, const char *prefix)
{
    return len >= strlen(prefix) && !memcmp(s, prefix, strlen(prefix));
}

static size_t notice_next(const char *s, size_t p, size_t end)
{
    const char *nl = memchr(s + p, '\n', end - p);
    return nl ? (size_t)(nl - s) : end;
}

static void notice_line_add(size_t p, size_t len, enum notice_style style)
{
    if (g_wrap.failed)
        return;
    if (g_wrap.n == g_wrap.cap) {
        size_t cap = g_wrap.cap ? g_wrap.cap * 2 : 128;
        notice_line *new_lines = realloc(g_wrap.lines, cap * sizeof *g_wrap.lines);
        if (!new_lines) {
            g_wrap.failed = true;
            return;
        }
        g_wrap.lines = new_lines;
        g_wrap.cap = cap;
    }
    g_wrap.lines[g_wrap.n++] = (notice_line){ p, len, g_wrap.height, style };
    g_wrap.height += style == N_GAP ? g_wrap.size : g_wrap.leading;
}

/* Break at whitespace when possible, then at UTF-8 scalar boundaries for long words / URLs. */
static void notice_wrap_range(size_t p, size_t e, enum notice_style style)
{
    char *s = g_wrap.text;
    while (p < e && !g_wrap.failed) {
        size_t best = p, space = p;
        for (size_t q = p; q < e;) {
            size_t z = q + 1;
            while (z < e && z - q < 4 && ((unsigned char)s[z] & 0xc0) == 0x80)
                z++;
            if (z - p >= LINE_LEN * 2)
                break;
            char saved = s[z];
            s[z] = 0;
            float w = rl_wu_text_width(s + p, g_wrap.size, style == N_BOLD);
            s[z] = saved;
            if (best > p && w > g_wrap.width)
                break;
            if (notice_space(s[q]) && q > p && !notice_space(s[q - 1]))
                space = q;
            best = z;
            q = z;
        }
        size_t q = best < e && space > p ? space : best;
        size_t trimmed = notice_trim(s, p, q);
        if (trimmed > p)
            notice_line_add(p, trimmed - p, style);
        p = q;
        while (p < e && notice_space(s[p]))
            p++;
    }
}

static void notice_wrap_paragraph(size_t p, size_t end)
{
    char *s = g_wrap.text;
    bool structured = false, rules = false, centered = true, multi = false;
    for (size_t q = p; q < end;) {
        size_t newline = notice_next(s, q, end), e = notice_trim(s, q, newline), start = q;
        while (start < e && notice_space(s[start]))
            start++;
        size_t len = e - start;
        const char *t = s + start;
        rules |= notice_rule(t, len);
        multi |= q != p;
        centered &= start - q >= 10;
        bool numbered = false;
        size_t digits = 0;
        while (digits < len && t[digits] >= '0' && t[digits] <= '9')
            digits++;
        if (digits && digits + 1 < len)
            numbered = (t[digits] == '.' || t[digits] == ')') && t[digits + 1] == ' ';
        structured |= (q != p && start - q >= 2) || numbered || notice_begin(t, len, "Copyright") ||
                      notice_begin(t, len, "- ") || notice_begin(t, len, "* ") || notice_begin(t, len, "https://") ||
                      notice_begin(t, len, "http://");
        q = newline < end ? newline + 1 : end;
    }
    centered &= multi;
    if (rules || structured || centered) {
        for (size_t q = p; q < end;) {
            size_t newline = notice_next(s, q, end), e = notice_trim(s, q, newline), start = q;
            while (start < e && notice_space(s[start]))
                start++;
            if (notice_rule(s + start, e - start))
                notice_line_add(start, 0, N_RULE);
            else
                notice_wrap_range(centered || rules ? start : q, e, rules ? N_BOLD : centered ? N_CENTER : N_NORMAL);
            q = newline < end ? newline + 1 : end;
        }
    } else {
        size_t dst = p;
        for (size_t q = p; q < end;) {
            size_t newline = notice_next(s, q, end), e = notice_trim(s, q, newline);
            while (q < e && notice_space(s[q]))
                q++;
            if (dst != p)
                s[dst++] = ' ';
            memmove(s + dst, s + q, e - q);
            dst += e - q;
            q = newline < end ? newline + 1 : end;
        }
        notice_wrap_range(p, dst, N_NORMAL);
    }
}

static void layout_notice(const rl_notice *doc, float width, float size, float leading)
{
    bool font = rl_wu_has_font();
    if (g_wrap.doc == doc && g_wrap.width == width && g_wrap.size == size && g_wrap.font == font)
        return;
    rl_menu_notices_clear_layout();
    g_wrap.doc = doc;
    g_wrap.width = width;
    g_wrap.size = size;
    g_wrap.leading = leading;
    g_wrap.font = font;
    g_wrap.text = malloc(doc->body_len + 1);
    if (!g_wrap.text) {
        g_wrap.failed = true;
        return;
    }
    memcpy(g_wrap.text, doc->body, doc->body_len);
    g_wrap.text[doc->body_len] = 0;
    char *s = g_wrap.text;
    size_t start = 0, end = doc->body_len;
    while (start < end && (s[start] == '\n' || notice_space(s[start])))
        start++;
    while (end > start && (s[end - 1] == '\n' || notice_space(s[end - 1])))
        end--;
    for (size_t p = start, para = start; p <= end && !g_wrap.failed;) {
        size_t newline = notice_next(s, p, end);
        if (p == notice_trim(s, p, newline) || p == end) {
            if (p > para) {
                if (g_wrap.n)
                    notice_line_add(0, 0, N_GAP);
                notice_wrap_paragraph(para, p - (p != end || s[p - 1] == '\n'));
            }
            para = newline + 1;
        } else if (newline == end) {
            if (g_wrap.n)
                notice_line_add(0, 0, N_GAP);
            notice_wrap_paragraph(para, end);
            break;
        }
        p = newline + 1;
    }
}

static void license_chevron(const dc *d, float cx, float cy, bool left, uint32_t color)
{
    float k = d->k, x = cx + (left ? -4 : 4), x0 = 2 * cx - x;
    rl_tp_line(&M->cv, x0 * k, (cy - 7) * k, x * k, cy * k, 2 * k, rl_tp_rgb(color, 1));
    rl_tp_line(&M->cv, x * k, cy * k, x0 * k, (cy + 7) * k, 2 * k, rl_tp_rgb(color, 1));
}

static void license_fill(const dc *d, float x0, float y0, float x1, float y1, uint32_t color)
{
    float k = d->k;
    fill_px((int32_t)(x0 * k), (int32_t)(y0 * k), (int32_t)ceilf(x1 * k), (int32_t)ceilf(y1 * k), color, 1);
}

static void notice_viewport(const dc *d, float left, float right, float top, float bottom)
{
    M->notice_left = left * d->k;
    M->notice_right = right * d->k;
    M->notice_top = top * d->k;
    M->notice_bottom = bottom * d->k;
}

static float license_label(const dc *d, float x, float y, const char *s, float size, float width,
                           uint32_t color, bool bold)
{
    char buf[LINE_LEN * 2];
    size_t n = strlen(s);
    if (n >= sizeof buf - 4)
        n = sizeof buf - 4;
    while (n && ((unsigned char)s[n] & 0xc0) == 0x80)
        n--;
    memcpy(buf, s, n);
    buf[n] = 0;
    if (s[n] || tw(buf, size, bold, 1) > width) {
        do {
            if (n)
                while (((unsigned char)buf[--n] & 0xc0) == 0x80 && n) {}
            memcpy(buf + n, "...", 4);
        } while (n && tw(buf, size, bold, 1) > width);
    }
    return text(d, x, y, buf, size, color, AL, bold);
}

/* Capped to the fixed layout's metadata boxes; the document itself is unbounded. */
static int license_wrap(const char *s, float size, float width, bool bold, char lines[][LINE_LEN], int max)
{
    int n = 0;
    while (*s && n < max) {
        char *out = lines[n];
        size_t best = 0, split = 0, consumed = 0;
        while (s[consumed] && consumed < LINE_LEN - 5) {
            size_t i = consumed++;
            while (consumed < LINE_LEN - 1 && consumed - i < 4 && s[consumed] &&
                   ((unsigned char)s[consumed] & 0xc0) == 0x80)
                consumed++;
            memcpy(out + i, s + i, consumed - i);
            out[consumed] = 0;
            if (best && tw(out, size, bold, 1) > width)
                break;
            if (i && (s[i] == ' ' || s[i] == '-'))
                split = s[i] == '-' ? i + 1 : i;
            best = consumed;
        }
        if (s[best] && split)
            best = split;
        if (!best)
            break;
        size_t e = notice_trim(s, 0, best);
        out[e] = 0;
        n++;
        s += best;
        while (*s == ' ')
            s++;
    }
    return n;
}

static float clamp_px(float x, float lo, float hi) { return fminf(hi, fmaxf(lo, x)); }

static void notice_scrollbar(const dc *d, float x, float y, float view, float full, float offset)
{
    if (view <= 0 || full <= view)
        return;
    float h = fmaxf(18, view * view / full);
    float pos = (view - h) * (offset / (full - view));
    rect(d, x, y, 9, view, 5, d->c->track, 1, 0, 0);
    rect(d, x + 2, y + pos + 2, 5, h - 4, 3, d->c->acc, 1, 0, 0);
}

static float license_key(const dc *d, float x, float y, const char *key, float size)
{
    bool arrows = !strcmp(key, "arrows");
    float w = arrows ? 31 : fmaxf(22, tw(key, size * .94f, true, 1) + 11);
    rect(d, x, y - size * .75f, w, size * 1.5f, 4, 0, 0, d->c->sub, 1);
    if (arrows) {
        dc a = { .k = d->k * .51f, .c = d->c };
        arrow(&a, (x + 9) / .51f, y / .51f, true, d->c->sub);
        arrow(&a, (x + 22) / .51f, y / .51f, false, d->c->sub);
    } else {
        text(d, x + w / 2, y, key, size * .94f, d->c->sub, AC, true);
    }
    return x + w + 5;
}

static float license_hint(const dc *d, float x, float y, const char *key, const char *label, float size)
{
    x = license_key(d, x, y, key, size);
    return x + text(d, x, y, label, size, d->c->sub, AL, false) + 13;
}

static void license_footer(const dc *d, float foot, float w, float h, bool phone, bool reading, bool full)
{
    license_fill(d, 0, foot, w, h, d->c->bg);
    license_fill(d, 0, foot, w, foot + 1, d->c->line);
    float size = phone ? 12 : clamp_px(w * .0116f, 13, 22);
    float x = phone ? 12 : 25, y = foot + (h - foot) / 2;
    if (full) {
        x += text(d, x, y, "Keyboard", size, d->c->sub, AL, true) + 13;
        x = license_hint(d, x, y, reading ? "PgUp / PgDn" : "arrows", reading ? "Scroll" : "Move", size);
        x = license_hint(d, x, y, "Enter", "Choose", size);
        x = license_hint(d, x, y, "Esc", "Back", size) + 9;
        x += text(d, x, y, "Controller", size, d->c->sub, AL, true) + 13;
    }
    x = license_hint(d, x, y, reading ? "Right stick" : "D-pad", reading ? "Scroll text" : "Move", size);
    x = license_hint(d, x, y, "A", "Choose", size);
    x = license_hint(d, x, y, "B", "Back", size);
    if (full)
        text(d, x + 10, y, reading ? "Mouse wheel to scroll" : "Click to open", size, d->c->sub, AL, false);
}

static void license_chrome(const dc *d, float w, float head, float foot, float side, float size)
{
    const pal *c = d->c;
    icon(d, 25, (head - 48) / 2, 48);
    float pill_w = tw("Back to game", size * .91f, true, 1) + 36;
    float name_w = fmaxf(40, w - 111 - pill_w - 79);
    license_label(d, 86, 28, M->name, clamp_px(w * .0203f, 22, 40), name_w, c->text, true);
    license_label(d, 86, 55, "Settings", size * .86f, name_w, c->sub, false);
    button(d, w - pill_w - 25, (head - 44) / 2, pill_w, 44, "Back to game", true, false, size * .91f);
    add_hit(d, w - pill_w - 25, (head - 44) / 2, pill_w, 44, H_TOP, 0);
    if (M->keyboard) {
        const char *key = rl_menu_key_shortcut();
        float cap = tw(key, size * .67f, true, 1) + 11;
        float x = w - pill_w - 39 - cap;
        rect(d, x, (head - 24) / 2, cap, 24, 5, 0, 0, c->sub, 1);
        text(d, x + cap / 2, head / 2, key, size * .67f, c->sub, AC, true);
    }
    license_fill(d, 0, head - 1, w, head, c->line);
    license_fill(d, side - 1, head, side, foot, c->line);
    const char *names[PAGES_MAX];
    int n = pages(names, PAGES_MAX);
    float row_h = fmaxf(44, ceilf(14 + size * 1.22f + size * .71f * 1.22f));
    float top = head + 13;
    float pane_h = foot - top - 6;
    float offset = clamp_px((M->page + 1) * row_h - pane_h, 0, fmaxf(0, n * row_h - pane_h));
    for (int i = 0; i < n; i++) {
        float y = top + i * row_h - offset;
        if (y >= foot || y + row_h <= head)
            continue;
        if (i == M->page) {
            rect(d, 10, y, side - 20, row_h, 12, c->card2, 1, c->acc, M->sidebar ? 2 : 0);
            rect(d, 10, y + row_h * .23f, 4, row_h * .54f, 2, c->acc, 1, 0, 0);
        }
        license_label(d, 29, y + size * .61f + 6, page_title(names[i]), size, side - 44, c->text, i == M->page);
        license_label(d, 29, y + row_h - size * .43f - 6, sub_of(names[i]), size * .71f, side - 44, c->sub, false);
        float hit_y = fmaxf(y, head);
        add_hit(d, 10, hit_y, side - 20, fminf(y + row_h, foot) - hit_y, H_PAGE, i);
    }
}

static float license_row_layout(const rl_notice *item, float size, float fit, bool phone,
                                char title[][LINE_LEN], int *nt, char sub[][LINE_LEN], int *ns)
{
    *nt = license_wrap(item->title, size, fit, false, title, LINES_MAX);
    *ns = license_wrap(item->license, size * .77f, fit, false, sub, LINES_MAX);
    return ceilf(fmaxf(phone ? 59 : 56, 26 + *nt * size * 1.22f + (*ns ? 4 + *ns * size * .77f * 1.22f : 0)));
}

static void license_list(const dc *d, float x, float right, float top, float foot, float size, bool phone)
{
    const rl_notices *n = &M->notices;
    const pal *c = d->c;
    float list_x = x + 3, list_w = right - list_x - (phone ? 3 : 8) - 9;
    float group_h = ceilf(11 + size * .8f * 1.48f);
    float gap = phone ? 4 : 12, view = fmaxf(0, foot - top);
    float y = 4, focused = 0, focused_h = 0;
    float fit = list_w - (phone ? 54 : 64);
    char titles[LINES_MAX][LINE_LEN], subs[LINES_MAX][LINE_LEN];
    int nt, ns;
    int group = -1;
    notice_viewport(d, x, right, top, foot);
    if (!n->count) {
        const char *msg = n->invalid ? "The bundled license notices could not be read." : RL_NOTICE_MISSING;
        char lines[LINES_MAX][LINE_LEN];
        int count = wrap(msg, size, right - x - 8, 1, lines, LINES_MAX);
        for (int i = 0; i < count; i++)
            text(d, x + 3, top + 16 + size * 1.5f * i, lines[i], size, c->sub, AL, false);
        M->notice_max = M->notice_list_y = 0;
        return;
    }
    for (int i = 0; i < n->count; i++) {
        if (group != n->items[i].group) {
            y += group_h + (group >= 0 ? gap : 0);
            group = n->items[i].group;
        }
        float ch = license_row_layout(&n->items[i], size, fit, phone, titles, &nt, subs, &ns);
        if (i == M->notice_focus) {
            focused = y;
            focused_h = ch;
        }
        y += ch + 8;
    }
    float full = y + gap + 20;
    M->notice_max = fmaxf(0, full - view);
    if (M->notice_follow && !M->sidebar) {
        if (focused + focused_h > M->notice_list_y + view)
            M->notice_list_y = focused + focused_h - view;
        if (focused < M->notice_list_y)
            M->notice_list_y = fmaxf(0, focused - group_h);
    }
    M->notice_follow = false;
    M->notice_list_y = clamp_px(M->notice_list_y, 0, M->notice_max);
    y = top + 4 - M->notice_list_y;
    group = -1;
    for (int i = 0; i < n->count; i++) {
        const rl_notice *item = &n->items[i];
        if (group != item->group) {
            y += group >= 0 ? gap : 0;
            group = item->group;
            if (y + group_h > top && y < foot)
                text(d, list_x, y + group_h * .46f, rl_notice_groups[group], size * .8f, c->sub, AL, true);
            y += group_h;
        }
        if (y >= foot)
            break;
        float ch = license_row_layout(item, size, fit, phone, titles, &nt, subs, &ns);
        if (y + ch > top) {
            bool focus = !M->sidebar && i == M->notice_focus;
            rect(d, list_x, y, list_w, ch, 13, c->card, 1, c->acc, focus ? 2 : 0);
            float left = list_x + (phone ? 14 : 20), label_size = size * .77f;
            for (int j = 0; j < nt; j++)
                text(d, left, y + 13 + (j + .5f) * size * 1.22f, titles[j], size, c->text, AL, false);
            for (int j = 0; j < ns; j++)
                text(d, left, y + 17 + nt * size * 1.22f + (j + .5f) * label_size * 1.22f, subs[j],
                     label_size, c->sub, AL, false);
            license_chevron(d, list_x + list_w - 23, y + ch / 2, false, c->acc);
            float hit_y = fmaxf(y, top);
            add_hit(d, list_x, hit_y, list_w, fminf(y + ch, foot) - hit_y, H_NOTICE, i);
        }
        y += ch + 8;
    }
    notice_scrollbar(d, right - 9, top, view, full, M->notice_list_y);
}

static void license_document(const dc *d, const rl_notice *doc, float x, float right, float top, float foot, float size,
                             bool phone)
{
    const pal *c = d->c;
    float view = fmaxf(0, foot - top - (phone ? 10 : 14)), pad = phone ? 14 : 24;
    float length = fmaxf(20, fminf(right - x - 2 * pad - 11, size * 79 * .55f));
    layout_notice(doc, length, size, size * (phone ? 1.5f : 1.52f));
    float ptop = phone ? 14 : 19;
    float bottom_pad = phone ? 22 : 26;
    float full = g_wrap.height + ptop + bottom_pad;
    notice_viewport(d, x, right, top, top + view);
    M->notice_max = fmaxf(0, full - view);
    M->notice_y = clamp_px(M->notice_y, 0, M->notice_max);
    if (view <= 0)
        return;
    rect(d, x, top, right - x, view, 13, c->card, 1, 0, 0);
    if (g_wrap.failed) {
        license_label(d, x + pad, top + ptop + size / 2, "The notice could not be displayed.", size, length,
                      c->body, false);
        return;
    }
    size_t lo = 0, hi = g_wrap.n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_wrap.lines[mid].y + g_wrap.leading / 2 < M->notice_y + size * .70f)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (size_t i = lo; i < g_wrap.n; i++) {
        const notice_line *line = &g_wrap.lines[i];
        float y = top + ptop + line->y - M->notice_y;
        float cy = y + g_wrap.leading / 2;
        /* Leave room for the entire glyph box, not only the top of the line. */
        if (cy + size * .70f > top + view - bottom_pad)
            break;
        if (line->style == N_RULE) {
            if (y + g_wrap.leading / 2 >= top)
                rect(d, x + pad, y + g_wrap.leading / 2, length, 1, 0, c->track, 1, 0, 0);
        } else if (line->style != N_GAP) {
            char s[LINE_LEN * 2 + 4];
            size_t len = line->len < sizeof s ? line->len : sizeof s - 1;
            memcpy(s, g_wrap.text + line->start, len);
            s[len] = 0;
            bool center = line->style == N_CENTER;
            text(d, x + pad + (center ? length / 2 : 0), y + g_wrap.leading / 2, s, size, c->body,
                 center ? AC : AL, line->style == N_BOLD);
        }
    }
    /* The text scrolls, not the title, source links, or footer. */
    license_fill(d, x, top + view, right, foot, c->bg);
    notice_scrollbar(d, right - 9, top, view, full, M->notice_y);
    if (M->notice_link < 0)
        rect(d, x, top, right - x, view, 13, 0, 0, c->acc, 2);
}

void rl_menu_draw_notices(rl_menu_model *m)
{
    M = m;
    g_nhits = 0;
    memset(&g_info, 0, sizeof g_info);
    bool phone = m->w < m->h;
    /* Keep phone layout units physical-size independent on dense displays. On a wide screen the original
     * design grows through its CSS clamps; scale up the entire design again on a 4K TV. */
    float k = phone ? fmaxf(1, (float)m->w / 520) : fmaxf(1, (float)m->w / 1920);
    float w = (float)m->w / k, h = (float)m->h / k;
    m->notice_scale = k;
    bool reading = m->notice_reader;
    bool full_hints = !phone && w >= 1020 && m->keyboard;
    const pal *c = P();
    dc d = { k, 0, c };
    fill_px(0, 0, (int32_t)m->w, (int32_t)m->h, c->bg, 1);
    float head = phone ? 0 : 77, foot = h - (phone ? 39 : 43);
    float side = phone ? 0 : clamp_px(w * .1875f, 208, 360);
    float x = side + (phone ? 14 : 27), right = w - (phone ? 14 : 27);
    if (right - x < 50 || foot - head < 60)
        return;
    float size = clamp_px(w * .0158f, 18, 30), heading = phone ? 28 : clamp_px(w * .0255f, 28, 49);
    float y0 = head + (phone ? 13 : 17), y = y0;
    float left = x;
    const rl_notice *doc = reading ? &m->notices.items[m->notice_focus] : NULL;
    if (phone || reading)
        left += phone ? 32 : 41;
    const char *caption = reading ? doc->title : "Licenses";
    char title[LINES_MAX][LINE_LEN];
    int nt = license_wrap(caption, heading, right - left + (phone ? 2 : 0), true, title, LINES_MAX);
    float title_h = fmaxf(nt * heading * 1.19f, (phone || reading) ? 44 : 0);
    y += title_h;
    float sub_size = phone ? 15 : size * .86f;
    const char *sub = reading ? doc->license : "Third-party software, fonts and shaders. Not every game uses every component.";
    char standfirst[LINES_MAX][LINE_LEN];
    float sub_left = !reading && phone ? x + 40 : x;
    int ns = reading ? license_wrap(sub, sub_size, right - sub_left, false, standfirst, LINES_MAX)
                     : wrap(sub, sub_size, right - sub_left, 1, standfirst, LINES_MAX);
    float sub_y = y + 4;
    y = sub_y + ns * sub_size * 1.48f;
    float links_y = y + 2, links_x = x, linksize = phone ? 14 : size * .82f;
    if (doc && doc->nlinks) {
        for (size_t i = 0; i < doc->nlinks; i++) {
            const char *label = m->notices.links[doc->first_link + i].label;
            float width = fminf(right - x, tw(label, linksize, true, 1) + 22);
            if (links_x > x && links_x + width > right) {
                links_x = x;
                links_y += 44;
            }
            links_x += width + (phone ? 14 : 18);
        }
        y = links_y + 44 - 6;
    }
    float line_y = y + (phone ? 12 : 14);
    float top = line_y + (phone ? 11 : reading ? 1 : 0);
    if (reading)
        license_document(&d, doc, x, right - (phone ? 0 : 2), top, foot, phone ? 17 : size, phone);
    else
        license_list(&d, x, right, top, foot, size, phone);
    license_fill(&d, side, 0, w, top, c->bg);
    if (!phone)
        license_chrome(&d, w, head, foot, side, size);
    float mid = y0 + title_h / 2;
    for (int i = 0; i < nt; i++)
        text(&d, left, mid + (i - (nt - 1) / 2.0f) * heading * 1.19f, title[i], heading, c->text, AL, true);
    if (phone || reading) {
        license_chevron(&d, x + 10, mid, true, c->text);
        add_hit(&d, x - 8, y0, phone ? 36 : 40, title_h, H_BACKARROW, 0);
    }
    for (int i = 0; i < ns; i++)
        text(&d, sub_left, sub_y + (i + .5f) * sub_size * 1.48f, standfirst[i], sub_size, c->sub, AL, false);
    if (doc && doc->nlinks) {
        links_x = x;
        links_y = sub_y + ns * sub_size * 1.48f + 2;
        for (size_t i = 0; i < doc->nlinks; i++) {
            const char *label = m->notices.links[doc->first_link + i].label;
            float width = fminf(right - x, tw(label, linksize, true, 1) + 22);
            if (links_x > x && links_x + width > right) {
                links_x = x;
                links_y += 44;
            }
            if (m->notice_link == (int)i)
                rect(&d, links_x - 2, links_y, width + 4, 44, 5, 0, 0, c->acc, 2);
            float lw = license_label(&d, links_x, links_y + 22, label, linksize, width - 22, c->acc, true);
            rect(&d, links_x, links_y + 22 + linksize * .44f, lw, 1, 0, c->acc, 1, 0, 0);
            float ex = links_x + lw + 8, ey = links_y + 22;
            rl_tp_color a = rl_tp_rgb(c->acc, 1);
            rl_tp_line(&m->cv, ex * k, (ey + 4) * k, (ex + 8) * k, (ey - 4) * k, 1.3f * k, a);
            rl_tp_line(&m->cv, (ex + 3) * k, (ey - 4) * k, (ex + 8) * k, (ey - 4) * k, 1.3f * k, a);
            rl_tp_line(&m->cv, (ex + 8) * k, (ey - 4) * k, (ex + 8) * k, (ey + 1) * k, 1.3f * k, a);
            if (m->host && m->host->open_url)
                add_hit(&d, links_x, links_y, width, 44, H_NOTICE_LINK, (int)i);
            links_x += width + (phone ? 14 : 18);
        }
    }
    if (phone)
        rect(&d, x, line_y, right - x, 1, 0, c->line, 1, 0, 0);
    license_footer(&d, foot, w, h, phone, reading, full_hints);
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

static float g_settings_scale;

static void p_draw_settings(rl_menu_model *m, row *rows, int n, const char *title, bool two_ok)
{
    M = m;
    check_font();
    g_nhits = 0;
    memset(&g_info, 0, sizeof g_info);
    g_rows = rows;
    g_nrows = n;
    float uw, uh, k = unit(&uw, &uh);
    int preview = game_preview_row(rows, n);
    if (uw >= uh && preview >= 0) {
        const row *r = &rows[preview];
        float image = r->preview_w && !r->on ? 2.0f * r->preview_h : (float)r->preview_h;
        k = fminf(k, fmaxf(0.5f, ((float)M->h - image) / 1040));
        uw = (float)M->w / k;
        uh = (float)M->h / k;
    }
    g_settings_scale = k;
    if (M->graphics)
        draw_graphics(rows, n, title);
    else if (portrait())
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
    if (M->graphics && r->d && r->d->slider_min_label && r->d->slider_max_label) {
        bool phone = portrait() || M->w <= 760;
        float first, last, scale = graphics_scale(phone);
        graphics_track(r, phone, &first, &last);
        return (x / scale - first) / (last - first);
    }
    float k = g_settings_scale;
    float x0 = (r->x + 44) * k, x1 = (r->x + r->w - 44) * k;
    return (x - x0) / (x1 - x0);
}

static int p_pause_hint_lines(const rl_menu_model *m)
{
    (void)m;
    return g_pause_hint_lines;
}

static void p_reset(void)
{
    g_nhits = 0;
    memset(&g_info, 0, sizeof g_info);
}

static void p_test_controls(const rl_menu_model *m, rl_menu_controls_info *info)
{
    (void)m;
    *info = g_info;
}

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
    .test_controls = p_test_controls,
};
