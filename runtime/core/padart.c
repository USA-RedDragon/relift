/**
 * @file padart.c
 * @brief The controller pictures (padart.h): the embedded SVGs, their controls read from the `ctl-*` and `anchor-*`
 * ids (anchor circle, and the bounding box of the control's paths as its hit area), the family and device to model
 * maps, the role table, and the theme and replacement hooks.
 */
#include <relift/input.h>
#include <relift/padart.h>

#include "padart_data.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define THEME_MAX 64
#define TOKEN_LEN 64

typedef struct picture {
    const char *svg;
    size_t len;
    char *owned;
    rl_pad_info info;
    rl_pad_control *controls;
    bool parsed;
} picture;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static picture g_pic[RL_PAD_MODEL_COUNT];
static char g_theme[THEME_MAX][2][TOKEN_LEN];
static unsigned g_theme_n;

static const char *const g_names[RL_PAD_MODEL_COUNT] = { "kbm",       "xbox360",   "xboxone",   "ds4",       "dualsense",
                                                         "switchpro", "steam2015", "steam2026", "steamdeck",
                                                         "xboxseries" };

static const char *builtin(unsigned model, size_t *len)
{
    const char *s;
    switch (model) {
    case RL_PAD_KBM: s = g_padart_kbm; break;
    case RL_PAD_XBOX360: s = g_padart_xbox360; break;
    case RL_PAD_XBOXONE: s = g_padart_xboxone; break;
    case RL_PAD_DS4: s = g_padart_ds4; break;
    case RL_PAD_DUALSENSE: s = g_padart_dualsense; break;
    case RL_PAD_SWITCHPRO: s = g_padart_switchpro; break;
    case RL_PAD_STEAM2015: s = g_padart_steam2015; break;
    case RL_PAD_STEAM2026: s = g_padart_steam2026; break;
    case RL_PAD_STEAMDECK: s = g_padart_steamdeck; break;
    default: s = g_padart_xboxseries; break;
    }
    *len = strlen(s);
    return s;
}

const char *rl_pad_model_name(unsigned model) { return model < RL_PAD_MODEL_COUNT ? g_names[model] : "unknown"; }

int rl_pad_model_by_name(const char *name)
{
    for (int i = 0; name && i < RL_PAD_MODEL_COUNT; i++)
        if (!strcmp(name, g_names[i]))
            return i;
    return -1;
}

unsigned rl_pad_model_for_family(unsigned family)
{
    switch (family) {
    case RL_FAMILY_KEYBOARD: return RL_PAD_KBM;
    case RL_FAMILY_PLAYSTATION4: return RL_PAD_DS4;
    case RL_FAMILY_PLAYSTATION5: return RL_PAD_DUALSENSE;
    case RL_FAMILY_SWITCH: return RL_PAD_SWITCHPRO;
    case RL_FAMILY_STEAM: return RL_PAD_STEAM2026;
    default: return RL_PAD_XBOXONE;
    }
}

unsigned rl_pad_model_family(unsigned model)
{
    switch (model) {
    case RL_PAD_KBM: return RL_FAMILY_KEYBOARD;
    case RL_PAD_DS4: return RL_FAMILY_PLAYSTATION4;
    case RL_PAD_DUALSENSE: return RL_FAMILY_PLAYSTATION5;
    case RL_PAD_SWITCHPRO: return RL_FAMILY_SWITCH;
    case RL_PAD_STEAM2015:
    case RL_PAD_STEAM2026:
    case RL_PAD_STEAMDECK: return RL_FAMILY_STEAM;
    default: return RL_FAMILY_XBOX;
    }
}

static bool has_word(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; hay && *hay; hay++)
        if (!strncasecmp(hay, needle, n))
            return true;
    return false;
}

/* docgen:region detect */
/* The Series controller: Microsoft's USB ids of its wired and Bluetooth forms, or "Series" in the product name. The Xbox One
 * family, the Elite and the Adaptive Controller keep the One picture. */
static bool is_series(const rl_pad_ident *id)
{
    if (id->kind == RL_PAD_KIND_XBOX360 || id->vendor == 0x28de)
        return false;
    if (id->vendor == 0x045e && (id->product == 0x0b12 || id->product == 0x0b13))
        return true;
    return has_word(id->name, "xbox series") && !has_word(id->name, "elite");
}

unsigned rl_pad_model_detect(const rl_pad_ident *id)
{
    if (!id)
        return RL_PAD_XBOXONE;
    if (is_series(id))
        return RL_PAD_XBOXSERIES;
    if (has_word(id->name, "steam deck") || (id->vendor == 0x28de && id->product == 0x1205))
        return RL_PAD_STEAMDECK;
    if (has_word(id->name, "steam controller") || id->kind == RL_PAD_KIND_STEAM || id->vendor == 0x28de) {
        bool first = id->vendor == 0x28de && (id->product == 0x1102 || id->product == 0x1142 || id->product == 0x1106);
        return first ? RL_PAD_STEAM2015 : RL_PAD_STEAM2026;
    }
    switch (id->kind) {
    case RL_PAD_KIND_XBOX360: return RL_PAD_XBOX360;
    case RL_PAD_KIND_PS3:
    case RL_PAD_KIND_PS4: return RL_PAD_DS4;
    case RL_PAD_KIND_PS5: return RL_PAD_DUALSENSE;
    case RL_PAD_KIND_SWITCH_PRO:
    case RL_PAD_KIND_SWITCH_JOYCON: return RL_PAD_SWITCHPRO;
    default: return RL_PAD_XBOXONE;
    }
}
/* docgen:end */

unsigned rl_pad_model_in_use(void)
{
    unsigned f = rl_input_family();
    rl_input_snapshot s;
    rl_input_sample(&s);
    for (int i = 0; i < RL_INPUT_PADS; i++)
        if (s.pads[i].connected && s.pads[i].family == f && s.pads[i].model < RL_PAD_MODEL_COUNT && s.pads[i].model != RL_PAD_KBM)
            return s.pads[i].model;
    return rl_pad_model_for_family(f);
}

/* ---- roles */

/* docgen:region roles */
static const char *const g_roles[RL_PAD_MODEL_COUNT][RL_PAD_ROLE_COUNT] = {
    [RL_PAD_KBM] = { 0 },
    [RL_PAD_XBOX360] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "back", "start", "guide" },
    [RL_PAD_XBOXONE] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "guide" },
    [RL_PAD_DS4] = { "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "lstick", "rstick", "dpad", "share",
                     "options", "ps" },
    [RL_PAD_DUALSENSE] = { "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "lstick", "rstick", "dpad",
                           "create", "options", "ps" },
    [RL_PAD_SWITCHPRO] = { "b", "a", "y", "x", "l", "r", "zl", "zr", "lstick", "rstick", "dpad", "minus", "plus", "home" },
    [RL_PAD_STEAM2015] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", 0, 0, "back", "start", "steam" },
    [RL_PAD_STEAM2026] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "steam" },
    [RL_PAD_STEAMDECK] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "steam" },
    [RL_PAD_XBOXSERIES] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "lstick", "rstick", "dpad", "view", "menu", "guide" },
};
/* docgen:end */

const char *rl_pad_role_id(unsigned model, unsigned role)
{
    return model < RL_PAD_MODEL_COUNT && role < RL_PAD_ROLE_COUNT ? g_roles[model][role] : NULL;
}

/* ---- reading the controls */

typedef struct bbox {
    double x0, y0, x1, y1;
    bool any;
} bbox;

static void bb_add(bbox *b, double x, double y)
{
    if (!b->any) {
        b->x0 = b->x1 = x;
        b->y0 = b->y1 = y;
        b->any = true;
        return;
    }
    b->x0 = fmin(b->x0, x);
    b->x1 = fmax(b->x1, x);
    b->y0 = fmin(b->y0, y);
    b->y1 = fmax(b->y1, y);
}

static const char *skip_sep(const char *s)
{
    while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r')
        s++;
    return s;
}

static bool next_num(const char **s, double *v)
{
    const char *p = skip_sep(*s);
    char *e;
    double d = strtod(p, &e);
    if (e == p)
        return false;
    *v = d;
    *s = e;
    return true;
}

static bool next_flag(const char **s, int *v)
{
    const char *p = skip_sep(*s);
    if (*p != '0' && *p != '1')
        return false;
    *v = *p - '0';
    *s = p + 1;
    return true;
}

/** @brief Adds the arc from (x0, y0) to (x, y) by sampling it (SVG implementation note F.6.5). */
static void arc_add(bbox *b, double x0, double y0, double rx, double ry, double rot, int large, int sweep, double x, double y)
{
    bb_add(b, x, y);
    if (rx == 0 || ry == 0 || (x0 == x && y0 == y))
        return;
    rx = fabs(rx);
    ry = fabs(ry);
    double phi = rot * M_PI / 180, cp = cos(phi), sp = sin(phi);
    double dx = (x0 - x) / 2, dy = (y0 - y) / 2;
    double x1p = cp * dx + sp * dy, y1p = -sp * dx + cp * dy;
    double lam = x1p * x1p / (rx * rx) + y1p * y1p / (ry * ry);
    if (lam > 1) {
        rx *= sqrt(lam);
        ry *= sqrt(lam);
    }
    double num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
    double den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
    double co = den > 0 ? sqrt(fmax(0, num / den)) : 0;
    if (large == sweep)
        co = -co;
    double cxp = co * rx * y1p / ry, cyp = -co * ry * x1p / rx;
    double cx = cp * cxp - sp * cyp + (x0 + x) / 2, cy = sp * cxp + cp * cyp + (y0 + y) / 2;
    double a0 = atan2((y1p - cyp) / ry, (x1p - cxp) / rx);
    double a1 = atan2((-y1p - cyp) / ry, (-x1p - cxp) / rx);
    double da = a1 - a0;
    if (!sweep && da > 0)
        da -= 2 * M_PI;
    else if (sweep && da < 0)
        da += 2 * M_PI;
    for (int i = 1; i < 96; i++) {
        double a = a0 + da * i / 96;
        bb_add(b, cx + rx * cos(a) * cp - ry * sin(a) * sp, cy + rx * cos(a) * sp + ry * sin(a) * cp);
    }
}

/** @brief The bounding box of the path data d (all of M L H V C S Q T A Z, absolute and relative); control points of curves count. */
static void path_bbox(const char *d, bbox *b)
{
    double cx = 0, cy = 0, sx = 0, sy = 0;
    char cmd = 0;
    const char *s = d;
    for (;;) {
        s = skip_sep(s);
        if (!*s || *s == '"')
            return;
        if (isalpha((unsigned char)*s))
            cmd = *s++;
        else if (!cmd)
            return;
        bool rel = islower((unsigned char)cmd);
        double v[7];
        int need = 0;
        switch (toupper((unsigned char)cmd)) {
        case 'M': case 'L': case 'T': need = 2; break;
        case 'H': case 'V': need = 1; break;
        case 'C': need = 6; break;
        case 'S': case 'Q': need = 4; break;
        case 'A': need = 7; break;
        case 'Z':
            cx = sx;
            cy = sy;
            continue;
        default: return;
        }
        for (int i = 0; i < need; i++) {
            if (toupper((unsigned char)cmd) == 'A' && (i == 3 || i == 4)) {
                int fl;
                if (!next_flag(&s, &fl))
                    return;
                v[i] = fl;
            } else if (!next_num(&s, &v[i]))
                return;
        }
        double ox = rel ? cx : 0, oy = rel ? cy : 0;
        switch (toupper((unsigned char)cmd)) {
        case 'M':
            cx = v[0] + ox;
            cy = v[1] + oy;
            sx = cx;
            sy = cy;
            bb_add(b, cx, cy);
            cmd = rel ? 'l' : 'L';
            break;
        case 'L':
        case 'T':
            cx = v[0] + ox;
            cy = v[1] + oy;
            bb_add(b, cx, cy);
            break;
        case 'H':
            cx = v[0] + ox;
            bb_add(b, cx, cy);
            break;
        case 'V':
            cy = v[0] + oy;
            bb_add(b, cx, cy);
            break;
        case 'C':
            bb_add(b, v[0] + ox, v[1] + oy);
            bb_add(b, v[2] + ox, v[3] + oy);
            cx = v[4] + ox;
            cy = v[5] + oy;
            bb_add(b, cx, cy);
            break;
        case 'S':
        case 'Q':
            bb_add(b, v[0] + ox, v[1] + oy);
            cx = v[2] + ox;
            cy = v[3] + oy;
            bb_add(b, cx, cy);
            break;
        case 'A': {
            double x = v[5] + ox, y = v[6] + oy;
            arc_add(b, cx, cy, v[0], v[1], v[2], (int)v[3], (int)v[4], x, y);
            cx = x;
            cy = y;
            break;
        }
        }
    }
}

/** @brief The value of attribute name inside the tag starting at tag (up to its `>`); NULL when absent. */
static const char *attr_at(const char *tag, const char *end, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = tag; p + n + 2 < end; p++)
        if ((p == tag || p[-1] == ' ') && !strncmp(p, name, n) && p[n] == '=' && p[n + 1] == '"')
            return p + n + 2;
    return NULL;
}

static bool attr_num(const char *tag, const char *end, const char *name, double *v)
{
    const char *p = attr_at(tag, end, name);
    if (!p)
        return false;
    char *e;
    *v = strtod(p, &e);
    return e != p;
}

static rl_pad_control *control_for(rl_pad_control **arr, uint32_t *n, uint32_t *cap, const char *id, size_t idn)
{
    if (idn == 0 || idn >= sizeof (*arr)[0].id)
        return NULL;
    for (uint32_t i = 0; i < *n; i++)
        if (!strncmp((*arr)[i].id, id, idn) && !(*arr)[i].id[idn])
            return &(*arr)[i];
    if (*n == *cap) {
        uint32_t nc = *cap ? *cap * 2 : 32;
        rl_pad_control *g = realloc(*arr, nc * sizeof *g);
        if (!g)
            return NULL;
        *arr = g;
        *cap = nc;
    }
    rl_pad_control *c = &(*arr)[(*n)++];
    memset(c, 0, sizeof *c);
    memcpy(c->id, id, idn);
    return c;
}

static bool parse_picture(picture *p)
{
    const char *s = p->svg, *end = p->svg + p->len;
    const char *root = strstr(s, "<svg");
    if (!root)
        return false;
    const char *rend = strchr(root, '>');
    const char *vb = rend ? attr_at(root, rend, "viewBox") : NULL;
    double v[4];
    if (!vb)
        return false;
    const char *q = vb;
    for (int i = 0; i < 4; i++)
        if (!next_num(&q, &v[i]))
            return false;
    uint32_t n = 0, cap = 0;
    rl_pad_control *arr = NULL;
    for (const char *t = s; (t = strstr(t, "<circle id=\"anchor-")) != NULL; t += 5) {
        const char *te = strchr(t, '>');
        const char *id = t + strlen("<circle id=\"anchor-");
        const char *idend = strchr(id, '"');
        double cx, cy, r;
        if (!te || !idend || !attr_num(t, te, "cx", &cx) || !attr_num(t, te, "cy", &cy) || !attr_num(t, te, "r", &r))
            continue;
        rl_pad_control *c = control_for(&arr, &n, &cap, id, (size_t)(idend - id));
        if (c) {
            c->has_anchor = true;
            c->ax = (float)cx;
            c->ay = (float)cy;
            c->ar = (float)r;
        }
    }
    for (const char *t = s; (t = strstr(t, "<g id=\"ctl-")) != NULL; t += 5) {
        const char *id = t + strlen("<g id=\"ctl-");
        const char *idend = strchr(id, '"');
        const char *close = strstr(t, "</g>");
        if (!idend || !close || close > end)
            continue;
        bbox b = { 0 };
        for (const char *pp = t; (pp = strstr(pp, "<path")) != NULL && pp < close; pp += 5) {
            const char *pe = strchr(pp, '>');
            if (!pe || pe > close || attr_at(pp, pe, "transform"))
                continue;
            const char *d = attr_at(pp, pe, "d");
            if (d)
                path_bbox(d, &b);
        }
        rl_pad_control *c = control_for(&arr, &n, &cap, id, (size_t)(idend - id));
        if (c && b.any) {
            c->has_hit = true;
            c->x0 = (float)b.x0;
            c->y0 = (float)b.y0;
            c->x1 = (float)b.x1;
            c->y1 = (float)b.y1;
        }
    }
    if (!n) {
        free(arr);
        return false;
    }
    p->controls = arr;
    p->info = (rl_pad_info){ (float)v[0], (float)v[1], (float)v[2], (float)v[3], n, arr };
    return true;
}

static picture *picture_of(unsigned model)
{
    if (model >= RL_PAD_MODEL_COUNT)
        return NULL;
    picture *p = &g_pic[model];
    if (!p->svg)
        p->svg = builtin(model, &p->len);
    if (!p->parsed) {
        if (!parse_picture(p))
            return NULL;
        p->parsed = true;
    }
    return p;
}

const char *rl_pad_picture(unsigned model, size_t *len)
{
    pthread_mutex_lock(&g_lock);
    picture *p = model < RL_PAD_MODEL_COUNT ? &g_pic[model] : NULL;
    const char *s = NULL;
    if (p) {
        if (!p->svg)
            p->svg = builtin(model, &p->len);
        s = p->svg;
        if (len)
            *len = p->len;
    }
    pthread_mutex_unlock(&g_lock);
    return s;
}

const rl_pad_info *rl_pad_info_of(unsigned model)
{
    pthread_mutex_lock(&g_lock);
    picture *p = picture_of(model);
    const rl_pad_info *i = p ? &p->info : NULL;
    pthread_mutex_unlock(&g_lock);
    return i;
}

const rl_pad_control *rl_pad_control_find(unsigned model, const char *id)
{
    const rl_pad_info *i = rl_pad_info_of(model);
    for (uint32_t k = 0; i && id && k < i->ncontrols; k++)
        if (!strcmp(i->controls[k].id, id))
            return &i->controls[k];
    return NULL;
}

static unsigned g_serial;

unsigned rl_pad_art_serial(void) { return __atomic_load_n(&g_serial, __ATOMIC_ACQUIRE); }

bool rl_pad_replace(unsigned model, const char *svg, size_t len)
{
    if (model >= RL_PAD_MODEL_COUNT)
        return false;
    picture next = { 0 };
    if (svg) {
        next.owned = malloc(len + 1);
        if (!next.owned)
            return false;
        memcpy(next.owned, svg, len);
        next.owned[len] = 0;
        next.svg = next.owned;
        next.len = strlen(next.owned);
        if (!parse_picture(&next)) {
            free(next.owned);
            return false;
        }
        next.parsed = true;
    }
    pthread_mutex_lock(&g_lock);
    picture *p = &g_pic[model];
    free(p->owned);
    free(p->controls);
    *p = next;
    __atomic_add_fetch(&g_serial, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    return true;
}

/* ---- themes */

static bool token_ok(const char *name, const char *value)
{
    if (!name || !value || !*name || strlen(name) >= TOKEN_LEN || strlen(value) >= TOKEN_LEN)
        return false;
    for (const char *c = name; *c; c++)
        if (!isalnum((unsigned char)*c) && *c != '-')
            return false;
    for (const char *c = value; *c; c++)
        if (!isalnum((unsigned char)*c) && !strchr("-#(),.% ", *c))
            return false;
    return true;
}

unsigned rl_pad_theme_set(const rl_pad_token *tokens, unsigned n)
{
    unsigned kept = 0;
    pthread_mutex_lock(&g_lock);
    for (unsigned i = 0; tokens && i < n && kept < THEME_MAX; i++)
        if (token_ok(tokens[i].name, tokens[i].value)) {
            snprintf(g_theme[kept][0], TOKEN_LEN, "%s", tokens[i].name);
            snprintf(g_theme[kept][1], TOKEN_LEN, "%s", tokens[i].value);
            kept++;
        }
    g_theme_n = kept;
    __atomic_add_fetch(&g_serial, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    return kept;
}

static const char *token_value(const char *name, size_t n, const rl_pad_token *tokens, unsigned nt)
{
    for (unsigned i = nt; i-- > 0;)
        if (token_ok(tokens[i].name, tokens[i].value) && strlen(tokens[i].name) == n && !strncmp(tokens[i].name, name, n))
            return tokens[i].value;
    for (unsigned i = g_theme_n; i-- > 0;)
        if (strlen(g_theme[i][0]) == n && !strncmp(g_theme[i][0], name, n))
            return g_theme[i][1];
    return NULL;
}

/** @brief Writes the picture with every `var(--rl-<name>, fallback)` whose name a token sets replaced by the token's value. */
char *rl_pad_svg(unsigned model, const rl_pad_token *tokens, unsigned n, size_t *len)
{
    static const char open[] = "var(--rl-";
    pthread_mutex_lock(&g_lock);
    picture *p = picture_of(model);
    char *out = p ? malloc(p->len + 1 + p->len / 4) : NULL;
    size_t cap = p ? p->len + 1 + p->len / 4 : 0, k = 0;
    for (const char *s = p ? p->svg : NULL; out && *s;) {
        const char *v = NULL;
        size_t used = 1;
        if (!strncmp(s, open, sizeof open - 1)) {
            const char *name = s + sizeof open - 1, *comma = strchr(name, ',');
            if (comma && (v = token_value(name, (size_t)(comma - name), tokens, n)) != NULL) {
                int depth = 1;
                const char *e = comma;
                for (; *e && depth; e++)
                    depth += (*e == '(') - (*e == ')');
                used = (size_t)(e - s);
            }
        }
        size_t add = v ? strlen(v) : 1;
        if (k + add + 1 > cap) {
            cap = (k + add + 1) * 2;
            char *g = realloc(out, cap);
            if (!g) {
                free(out);
                out = NULL;
                break;
            }
            out = g;
        }
        if (v)
            memcpy(out + k, v, add);
        else
            out[k] = *s;
        k += add;
        s += used;
    }
    if (out) {
        out[k] = 0;
        if (len)
            *len = k;
    }
    pthread_mutex_unlock(&g_lock);
    return out;
}
