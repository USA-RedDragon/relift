/**
 * @file hud.c
 * @brief The HUD planner (relift/hud.h): a table of the panes the game placed, keyed by the pane, and the plan made
 * from it once a presented frame.
 */
#include "core.h"

#include <relift/frame.h>
#include <relift/hud.h>

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/** @brief Slots in the pane table (a power of two). */
#define SLOTS (1u << 16)
/** @brief Slots probed from a pane's home slot before giving up. */
#define PROBE 64u
/** @brief Deepest tree the plan walks. */
#define DEPTH 48
/** @brief A pane within this of an edge of the canvas is anchored to it. */
#define NEAR 150.0f
/** @brief A pane within this of both edges spans the canvas. */
#define SPAN_TOL 40.0f
/** @brief Panes reaching across the middle by less than this share of their width belong to one side. */
#define CROSS 0.25f
/** @brief A side group centred further out than this share of the canvas's half width sits at that side. */
#define SIDE_SHARE (1100.0f / 1920.0f)
/** @brief The same up and down, of the half height. */
#define SIDE_SHARE_Y (620.0f / 1080.0f)
/** @brief Drawn panes wider than this share of the canvas's half width count by their origin only (glows, backdrops). */
#define WIDE_SHARE 0.5f
/** @brief Layouts at most marked as shown as menus at once (RL_HUD_MARK). */
#define MARKS 16

/** @brief A noted pane. */
typedef struct node {
    /** @brief The pane; 0 for an empty slot. Written once by compare and swap. */
    uint64_t key;
    /** @brief Its parent when last placed (0: a root) and its layout (0: let go). */
    uint64_t parent, group;
    /** @brief Its origin and rectangle on the canvas without the plan's moves. */
    float ox, oy, x0, x1, y0, y1;
    /** @brief Its parent's ox when it was placed; NAN when its parent was not noted. */
    float from;
    /** @brief The plan for it: its own move across and up, and its drawn size's factors. */
    float dx, dy, wide, tall;
    /** @brief The moves in its stored translation, its own and its ancestors' together. */
    float moved_x, moved_y;
    /** @brief The part of moved_x and moved_y the plan's side moves made (a pane under a moved one is not moved again). */
    float pushed_x, pushed_y;
    /** @brief The placement group's move and size for it when it heads one (rl_hud_set_place): scale, then add. */
    float gs, gx, gy;
    /** @brief The placement moves in its stored transform, its ancestors' and its own: the transform is scaled by ps
     * about the canvas's origin, then moved by px and py. The panes made from it carry them. */
    float ps, px, py;
    /** @brief What it is (rl_hud_class). */
    uint8_t kind, rule, flags, place;
    /** @brief It draws itself; it holds a nested layout. */
    uint8_t drawn, part;
    /** @brief The panes made from it are noted (a HUD tree's, a held or a fill layout's). */
    uint8_t tree;
    /** @brief Its root is a HUD layout shown as a menu (RL_HUD_MARK at the origin), as the plan last saw it. */
    uint8_t menu;
    /** @brief Its root is a menu's planned by the menus' extra width (rl_hud_shape.menus), as the plan last saw it. */
    uint8_t in_menu;
    /** @brief It clips what is in it; what is in it is cut off at its own width (rl_hud_pane). */
    uint8_t clip, own_width;
    /** @brief How far its page moves along a strip (RL_HUD_STRIP), its own and with it what is made from it. */
    float space;
    /** @brief An own_width pane's width as the game stores it, and the wider one stored over it (0: none). */
    float size_game, size_set;
    /** @brief Its layout let it go: its slot goes to the next new pane. */
    uint32_t dead;
} node;

/** @brief The plan's scratch for a slot. */
typedef struct scratch {
    int32_t parent, child, sibling;
    float lo, hi, ylo, yhi, rest;
    float dx, dy, wide, tall;
    float gs, gx, gy;
    float space, clip_dx;
    uint8_t ext, exty, rested, menu, hud, placed, in_menu, clip_mixed;
} scratch;

/** @brief The scales and moves a shape gives (set_shape). */
typedef struct plan_shape {
    float qx, qy, ex, ey, wx, fit, fill_x, fill_y;
    int on, fill, fill_hud;
    float half_w, half_h;
    /** @brief The menus planned (rl_hud_shape.menus on a wider picture): how far their side panes move, their spanning
     * panes' width factor, the strips' page stride. */
    int menus;
    float mex, mwx, stride;
} plan_shape;

static rl_hud_game g_game;
static node *g_nodes;
static scratch *g_scr;
static int32_t *g_used;
static int g_used_n;
static uint64_t g_bits[SLOTS / 64];
static int g_count;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_plan_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_hud_shape g_in;
static plan_shape g_sh;
static int g_have_shape;
static uint32_t g_force;
/** @brief rl_frame_count plus 1 at the last plan (0: none yet). */
static uint64_t g_planned_frame;
static int g_log_each, g_log_left, g_log_read;
static uint64_t g_marks[MARKS];
static int g_mark_n;
static _Thread_local uint64_t t_parent;
/** @brief The player's place and size per placement group (rl_hud_set_place): share across, share up, scale. */
static float g_place[RL_HUD_PLACES][3];
/** @brief A placement group's rectangle at rest as the game half gives it (rl_hud_set_place_box): x0, x1, y0, y1. */
static float g_box[RL_HUD_PLACES][4];
/** @brief Some placement group was ever given a place: the plan runs at the design shape too. */
static int g_place_on;

static int on(void) { return __atomic_load_n(&g_sh.on, __ATOMIC_ACQUIRE); }

/** @brief The plan runs: the shape differs from the design's, or the player placed a group. */
static int active(void) { return on() || __atomic_load_n(&g_place_on, __ATOMIC_ACQUIRE); }

static uint32_t home(uint64_t key) { return (uint32_t)((key >> 4) * 0x9E3779B1u) & (SLOTS - 1); }

static node *find(uint64_t key)
{
    if (!g_nodes || !key)
        return NULL;
    for (uint32_t i = home(key), n = 0; n < PROBE; i = (i + 1) & (SLOTS - 1), n++) {
        uint64_t k = __atomic_load_n(&g_nodes[i].key, __ATOMIC_ACQUIRE);
        if (k == key)
            return &g_nodes[i];
        if (!k)
            return NULL;
    }
    return NULL;
}

static void fresh(node *n)
{
    memset((char *)n + sizeof n->key, 0, sizeof *n - sizeof n->key);
    n->gs = n->ps = 1.0f;
}

/** @brief Empties the table; every pane is noted again when next placed. Called with g_lock held or before any use. */
static void forget(void)
{
    if (g_nodes)
        memset(g_nodes, 0, sizeof *g_nodes * SLOTS);
    memset(g_bits, 0, sizeof g_bits);
    __atomic_store_n(&g_count, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_force, 3, __ATOMIC_RELAXED);
}

/** @brief A pane let go: drawn as the game makes it, its slot free for another. */
static void drop(node *n)
{
    n->dx = n->dy = 0.0f;
    n->wide = n->tall = 1.0f;
    n->gs = n->ps = 1.0f;
    n->gx = n->gy = n->px = n->py = 0.0f;
    n->group = 0;
    __atomic_store_n(&n->dead, 1, __ATOMIC_RELEASE);
}

/** @brief The pane's slot: its own, an empty one, or one a let-go pane had. NULL when the table is full there. */
static node *take(uint64_t key)
{
    node *own = find(key);
    if (own) {
        if (__atomic_load_n(&own->dead, __ATOMIC_ACQUIRE))
            fresh(own);
        return own;
    }
    for (uint32_t i = home(key), n = 0; n < PROBE; i = (i + 1) & (SLOTS - 1), n++) {
        uint64_t k = __atomic_load_n(&g_nodes[i].key, __ATOMIC_ACQUIRE);
        if (!k && __atomic_compare_exchange_n(&g_nodes[i].key, &k, key, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_fetch_or(&g_bits[i / 64], 1ull << (i % 64), __ATOMIC_RELEASE);
            if (__atomic_add_fetch(&g_count, 1, __ATOMIC_RELAXED) > (int)(SLOTS * 3 / 4)) {
                rl_log(RL_LOG_INFO, "hud", "%u panes noted: noting afresh", SLOTS * 3 / 4);
                pthread_mutex_lock(&g_lock);
                forget();
                pthread_mutex_unlock(&g_lock);
                return NULL;
            }
            return &g_nodes[i];
        }
        if (k && __atomic_load_n(&g_nodes[i].dead, __ATOMIC_ACQUIRE) &&
            __atomic_compare_exchange_n(&g_nodes[i].key, &k, key, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            fresh(&g_nodes[i]);
            return &g_nodes[i];
        }
    }
    static int told;
    if (!__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED))
        rl_log(RL_LOG_WARN, "hud", "no slot for pane %llx (%u taken in a row)", (unsigned long long)key, PROBE);
    return NULL;
}

void rl_hud_setup(const rl_hud_game *g)
{
    pthread_mutex_lock(&g_lock);
    if (!g_nodes) {
        g_nodes = calloc(SLOTS, sizeof *g_nodes);
        g_scr = calloc(SLOTS, sizeof *g_scr);
        g_used = calloc(SLOTS, sizeof *g_used);
    }
    g_game = *g;
    forget();
    pthread_mutex_unlock(&g_lock);
}

void rl_hud_reset(void)
{
    pthread_mutex_lock(&g_lock);
    memset(&g_game, 0, sizeof g_game);
    memset(&g_in, 0, sizeof g_in);
    memset(&g_sh, 0, sizeof g_sh);
    g_have_shape = 0;
    forget();
    __atomic_store_n(&g_force, 0, __ATOMIC_RELAXED);
    g_planned_frame = 0;
    g_log_read = 0;
    g_mark_n = 0;
    memset(g_place, 0, sizeof g_place);
    memset(g_box, 0, sizeof g_box);
    __atomic_store_n(&g_place_on, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
}

void rl_hud_set_place(int place, float x, float y, float scale)
{
    if (place < 1 || place > RL_HUD_PLACES || !isfinite(x) || !isfinite(y) || !(scale > 0.0f))
        return;
    pthread_mutex_lock(&g_lock);
    float *g = g_place[place - 1];
    const float s = g[2] > 0.0f ? g[2] : 1.0f;
    if (g[0] != x || g[1] != y || s != scale) {
        g[0] = x;
        g[1] = y;
        g[2] = scale;
        if (x != 0.0f || y != 0.0f || scale != 1.0f)
            __atomic_store_n(&g_place_on, 1, __ATOMIC_RELEASE);
        uint32_t f = __atomic_load_n(&g_force, __ATOMIC_RELAXED);
        while (f < 2 && !__atomic_compare_exchange_n(&g_force, &f, 2, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            ;
    }
    pthread_mutex_unlock(&g_lock);
}

void rl_hud_set_place_box(int place, float x0, float x1, float y0, float y1)
{
    if (place < 1 || place > RL_HUD_PLACES || !isfinite(x0) || !isfinite(x1) || !isfinite(y0) || !isfinite(y1))
        return;
    pthread_mutex_lock(&g_lock);
    float *b = g_box[place - 1];
    b[0] = x0;
    b[1] = x1;
    b[2] = y0;
    b[3] = y1;
    pthread_mutex_unlock(&g_lock);
}

/** @brief How far the HUD's sides reach, as a ratio, on a picture of ratio r. */
static float reach_of(const rl_hud_shape *s, float r)
{
    if (s->surround > 0.0f && r >= s->surround * 0.99f)
        return s->design;
    if (s->reach > 0.0f && r > s->reach)
        return s->reach > s->design ? s->reach : s->design;
    return r;
}

/** @brief The scales and moves of shape s. */
static plan_shape shape_of(const rl_hud_shape *s)
{
    plan_shape p = { 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0, 0, 0, s->half_w, s->half_h, 0, 0.0f, 1.0f, 0.0f };
    const float g = s->design, r = s->ratio;
    if (!(g > 0.0f) || !(s->half_w > 0.0f) || !(s->half_h > 0.0f))
        return p;
    if (r > g * 1.001f) {
        p.qx = g / r;
        if (s->edges)
            p.ex = s->half_w * (reach_of(s, r) / g - 1.0f);
    } else if (r > 0.0f && r < g * 0.999f) {
        const float k = s->edges ? (s->full > 0.0f && r < s->full ? r / s->full : 1.0f) : r / g;
        p.qx = k * g / r;
        p.qy = k;
        p.fit = r / (g * k);
        if (s->edges) {
            p.ex = s->half_w * (r / (k * g) - 1.0f);
            p.ey = s->half_h * (1.0f / k - 1.0f);
        }
        p.fill_hud = s->fill;
    }
    p.wx = 1.0f + p.ex / s->half_w;
    p.fill = s->fill;
    p.fill_x = p.qx < 1.0f ? 1.0f / p.qx : 1.0f;
    p.fill_y = p.qy < 1.0f ? 1.0f / p.qy : 1.0f;
    if (s->menus && r > g * 1.001f) {
        p.menus = 1;
        p.mex = s->half_w * (r / g - 1.0f);
        p.mwx = 1.0f + p.mex / s->half_w;
        p.stride = s->page_stride > 0.0f ? s->page_stride : 0.0f;
    }
    p.on = p.ex != 0.0f || p.ey != 0.0f || p.fit != 1.0f || (p.fill && (p.fill_x != 1.0f || p.fill_y != 1.0f)) ||
           p.menus;
    return p;
}

int rl_hud_set_shape(const rl_hud_shape *s)
{
    pthread_mutex_lock(&g_lock);
    if (!g_log_read) {
        const char *e = getenv("RELIFT_HUD_LOG");
        g_log_each = e ? atoi(e) : 0;
        g_log_read = 1;
    }
    if (!g_have_shape || memcmp(s, &g_in, sizeof *s)) {
        plan_shape p = shape_of(s);
        g_in = *s;
        g_have_shape = 1;
        __atomic_store_n(&g_sh.on, 0, __ATOMIC_RELEASE);
        forget();
        g_sh = p;
        __atomic_store_n(&g_sh.on, p.on, __ATOMIC_RELEASE);
        g_log_left = g_log_each;
        rl_log(RL_LOG_INFO, "hud",
               "picture %.4f: HUD at %.0f%% of its design size, sides moved %.0f and top and bottom %.0f canvas units, "
               "menus at %.0f%%%s",
               (double)s->ratio, (double)(p.qy * 100.0f), (double)p.ex, (double)p.ey, (double)(p.qy * p.fit * 100.0f),
               p.menus ? ", their sides moved too" : "");
    }
    int r = g_sh.on;
    pthread_mutex_unlock(&g_lock);
    return r;
}

void rl_hud_scale(float *qx, float *qy)
{
    pthread_mutex_lock(&g_lock);
    *qx = g_sh.qx > 0.0f ? g_sh.qx : 1.0f;
    *qy = g_sh.qy > 0.0f ? g_sh.qy : 1.0f;
    pthread_mutex_unlock(&g_lock);
}

uint32_t rl_hud_force(void) { return __atomic_load_n(&g_force, __ATOMIC_RELAXED); }

void rl_hud_parent(uint64_t parent) { t_parent = parent; }

/** @brief Logs a pane's change of plan, while RELIFT_HUD_LOG has some left. */
static void told(const node *n, const scratch *s)
{
    if (g_log_left <= 0)
        return;
    g_log_left--;
    char name[96] = "?";
    if (g_game.name)
        g_game.name(n->key, n->group, name, sizeof name);
    rl_log(RL_LOG_INFO, "hud", "%s (pane %llx parent %llx) x %.1f [%.1f %.1f] y %.1f [%.1f %.1f] rule %u: across %.1f up %.1f width x%.3f",
           name, (unsigned long long)n->key, (unsigned long long)n->parent, (double)n->ox, (double)n->x0,
           (double)n->x1, (double)n->oy, (double)n->y0, (double)n->y1, n->rule, (double)s->dx, (double)s->dy,
           (double)s->wide);
}

/** @brief The width an own_width pane goes back to (the game's), when the plan stored a wider one; 0 otherwise. */
static float give_back_width(node *n, const rl_hud_pane *p)
{
    float w = n->size_set != 0.0f && p->stored_w == n->size_set ? n->size_game : 0.0f;
    n->size_set = 0.0f;
    return w;
}

void rl_hud_placed(const rl_hud_pane *p, rl_hud_move *move)
{
    const uint64_t parent = t_parent;
    t_parent = 0;
    move->dx = move->dy = 0.0f;
    move->fit = move->wide = move->tall = 1.0f;
    move->place_scale = 1.0f;
    move->place_x = move->place_y = 0.0f;
    move->set_width = 0.0f;
    if (!active() || !g_nodes || !g_game.classify)
        return;
    const node *pn = parent ? find(parent) : NULL;
    if (parent && !(pn && pn->group && !__atomic_load_n(&pn->dead, __ATOMIC_ACQUIRE) && pn->tree)) {
        node *old = find(p->key);
        if (old && old->group) {
            if (p->own_width)
                move->set_width = give_back_width(old, p);
            drop(old);
        }
        return;
    }
    node *n = take(p->key);
    if (!n)
        return;
    if (n->group != p->group) {
        rl_hud_class c = g_game.classify(p->key, p->group);
        n->kind = c.kind;
        n->rule = c.rule;
        n->flags = c.flags;
        n->place = c.place <= RL_HUD_PLACES ? c.place : 0;
        if (!parent && g_log_each > 0 && g_game.name) {
            char name[96];
            g_game.name(p->key, p->group, name, sizeof name);
            rl_log(RL_LOG_INFO, "hud", "root %s: %s", name,
                   (c.flags & RL_HUD_IS_HUD)    ? "the HUD's"
                   : (c.flags & RL_HUD_IS_FULL) ? "over the whole picture"
                   : c.kind == RL_HUD_HELD      ? "held at the HUD's size"
                   : (c.flags & RL_HUD_IS_PLACED) ? "placed with the HUD's"
                                                : "a menu's");
        }
    }
    const int planned_kind = n->kind == RL_HUD_PLAIN || n->kind == RL_HUD_PAGE || n->kind == RL_HUD_CANVAS;
    n->tree = (uint8_t)((planned_kind && (parent || (n->flags & (RL_HUD_IS_HUD | RL_HUD_IS_FILL | RL_HUD_IS_PLACED)) ||
                                          g_sh.menus)) ||
                        n->kind == RL_HUD_HELD);
    n->clip = p->clip;
    n->own_width = p->own_width;
    const float in_x = pn ? pn->moved_x : 0.0f, in_y = pn ? pn->moved_y : 0.0f;
    const float push_x = pn ? pn->pushed_x : 0.0f, push_y = pn ? pn->pushed_y : 0.0f;
    const float ps = pn && pn->ps > 0.0f ? pn->ps : 1.0f, ppx = pn ? pn->px : 0.0f, ppy = pn ? pn->py : 0.0f;
    const float x = (p->x - ppx) / ps - in_x, y = (p->y - ppy) / ps - in_y;
    const float pw = p->w / ps, ph = p->h / ps;
    n->parent = parent;
    n->group = p->group;
    n->drawn = p->drawn;
    n->part = p->part;
    n->ox = x;
    n->oy = y;
    n->from = pn ? pn->ox : NAN;
    n->x0 = x - (p->anchor_x == 1 ? pw * 0.5f : p->anchor_x == 2 ? pw : 0.0f);
    n->x1 = n->x0 + pw;
    n->y1 = y + (p->anchor_y == 1 ? ph * 0.5f : p->anchor_y == 2 ? ph : 0.0f);
    n->y0 = n->y1 - ph;
    const float side_x = push_x != 0.0f ? 0.0f : n->dx, side_y = push_y != 0.0f ? 0.0f : n->dy;
    float own_x = side_x + n->space;
    if (n->rule == RL_HUD_STRIP && pn && g_sh.menus && g_sh.stride > 0.0f)
        own_x += (x + in_x - (pn->ox + pn->moved_x)) * (2.0f * g_sh.mex / g_sh.stride);
    n->moved_x = in_x + own_x;
    n->pushed_x = push_x + side_x;
    n->moved_y = in_y + side_y;
    n->pushed_y = push_y + side_y;
    move->dx = own_x * ps;
    move->dy = side_y * ps;
    n->ps = ps;
    n->px = ppx;
    n->py = ppy;
    if (n->place && n->gs > 0.0f && (n->gs != 1.0f || n->gx != 0.0f || n->gy != 0.0f)) {
        move->place_scale = n->gs;
        move->place_x = n->gx;
        move->place_y = n->gy;
        n->ps = ps * n->gs;
        n->px = ppx * n->gs + n->gx;
        n->py = ppy * n->gs + n->gy;
    }
    move->wide = n->wide > 0.0f ? n->wide : 1.0f;
    move->tall = n->tall > 0.0f ? n->tall : 1.0f;
    if (n->own_width && n->in_menu && n->wide > 1.0f) {
        if (p->stored_w != n->size_set)
            n->size_game = p->stored_w;
        n->size_set = n->size_game * n->wide;
        if (p->stored_w != n->size_set)
            move->set_width = n->size_set;
        move->wide = 1.0f;
    } else if (n->own_width) {
        move->set_width = give_back_width(n, p);
    }
    const float fit = g_sh.fit;
    if (!parent && (!(n->flags & RL_HUD_IS_HUD) || n->menu) && !(n->flags & RL_HUD_IS_FULL) && n->kind != RL_HUD_HELD &&
        n->kind != RL_HUD_WHOLE && fit != 1.0f)
        move->fit = fit;
}

void rl_hud_size(uint64_t key, float *w, float *h)
{
    if (!on())
        return;
    const node *n = find(key);
    if (!n || __atomic_load_n(&n->dead, __ATOMIC_ACQUIRE) || !n->group)
        return;
    if (n->wide > 0.0f && n->wide != 1.0f && !(n->own_width && n->in_menu && n->wide > 1.0f))
        *w *= n->wide;
    if (n->tall > 0.0f && n->tall != 1.0f)
        *h *= n->tall;
}

float rl_hud_split(uint64_t key)
{
    if (!on())
        return 0.0f;
    const node *n = find(key);
    if (!n || __atomic_load_n(&n->dead, __ATOMIC_ACQUIRE) || !n->group || n->rule != RL_HUD_SPLIT || !n->in_menu ||
        !(n->space > 0.0f))
        return 0.0f;
    return g_sh.mex;
}

float rl_hud_built(uint64_t key, uint64_t group, float stored_w)
{
    if (!on() || !g_sh.menus || !g_nodes || !g_game.classify || !(stored_w > 0.0f))
        return 0.0f;
    rl_hud_class c = g_game.classify(key, group);
    if (c.rule != RL_HUD_KEEP_WIDE)
        return 0.0f;
    node *n = take(key);
    if (!n)
        return 0.0f;
    n->kind = c.kind;
    n->rule = c.rule;
    n->flags = c.flags;
    n->place = c.place <= RL_HUD_PLACES ? c.place : 0;
    n->group = group;
    n->own_width = 1;
    n->in_menu = 1;
    n->wide = g_sh.mwx;
    n->size_game = stored_w;
    n->size_set = stored_w * g_sh.mwx;
    return n->size_set;
}

/**
 * @brief How far slot i is from its place at rest: a sliding pane counts at its parent's origin, a page's own canvas
 * at the canvas's origin, their children with them.
 */
static float rest_of(int i, int depth)
{
    scratch *s = &g_scr[i];
    if (s->rested || depth > 64)
        return s->rest;
    const node *n = &g_nodes[i];
    float at = n->ox;
    if (n->kind == RL_HUD_CANVAS && s->parent >= 0 && g_nodes[s->parent].group != n->group) {
        at = 0.0f;
    } else if (s->parent >= 0) {
        const node *p = &g_nodes[s->parent];
        const float up = p->ox - rest_of(s->parent, depth + 1);
        at = n->rule == RL_HUD_SLIDE ? up : up + n->ox - (isnan(n->from) ? p->ox : n->from);
    }
    s->rest = n->ox - at;
    s->rested = 1;
    return s->rest;
}

/** @brief How far slot i and its children reach across, at rest. */
static void reach_x(int i, int depth)
{
    scratch *s = &g_scr[i];
    if (s->ext)
        return;
    const node *n = &g_nodes[i];
    float lo = n->ox - s->rest, hi = lo;
    if (n->drawn && n->x1 - n->x0 < WIDE_SHARE * g_sh.half_w) {
        lo = fminf(lo, n->x0 - s->rest);
        hi = fmaxf(hi, n->x1 - s->rest);
    }
    if (depth < DEPTH)
        for (int c = s->child; c >= 0; c = g_scr[c].sibling) {
            reach_x(c, depth + 1);
            lo = fminf(lo, g_scr[c].lo);
            hi = fmaxf(hi, g_scr[c].hi);
        }
    s->lo = lo;
    s->hi = hi;
    s->ext = 1;
}

/** @brief How far slot i and its children reach up and down. */
static void reach_y(int i, int depth)
{
    scratch *s = &g_scr[i];
    if (s->exty)
        return;
    const node *n = &g_nodes[i];
    float lo = n->oy, hi = lo;
    if (n->drawn && n->y1 - n->y0 < WIDE_SHARE * g_sh.half_w) {
        lo = fminf(lo, n->y0);
        hi = fmaxf(hi, n->y1);
    }
    if (depth < DEPTH)
        for (int c = s->child; c >= 0; c = g_scr[c].sibling) {
            reach_y(c, depth + 1);
            lo = fminf(lo, g_scr[c].ylo);
            hi = fmaxf(hi, g_scr[c].yhi);
        }
    s->ylo = lo;
    s->yhi = hi;
    s->exty = 1;
}

static void plan_x(int p, int depth);
static int marked(uint64_t group);

/** @brief Moves slot i to a side (-1 left, 1 right): by the HUD's move, or a planned menu's by the menus' own. */
static void to_side(int i, int side) { g_scr[i].dx = (float)side * (g_scr[i].in_menu ? g_sh.mex : g_sh.ex); }

/** @brief Slot i spans the canvas: drawn the screen's width when centred; its children planned. */
static void span(int i, int depth)
{
    const node *n = &g_nodes[i];
    const float mid = (n->x0 + n->x1) * 0.5f - g_scr[i].rest;
    if (n->drawn && fabsf(mid) < 1.0f)
        g_scr[i].wide = g_scr[i].in_menu ? g_sh.mwx : g_sh.wx;
    plan_x(i, depth + 1);
}

/** @brief Plans the children of slot p across, by how far each and its children reach. */
static void plan_x(int p, int depth)
{
    if (depth > DEPTH)
        return;
    const float e = g_sh.half_w;
    int side[2][64], count[2] = { 0, 0 };
    float side_lo[2] = { INFINITY, INFINITY }, side_hi[2] = { -INFINITY, -INFINITY };
    for (int c = g_scr[p].child; c >= 0; c = g_scr[c].sibling) {
        const node *n = &g_nodes[c];
        const float r = g_scr[c].rest, ox = n->ox - r, x0 = n->x0 - r, x1 = n->x1 - r;
        if (n->rule == RL_HUD_KEEP_WIDE && g_scr[c].in_menu)
            g_scr[c].wide = g_sh.mwx;
        if (n->rule == RL_HUD_KEEP_TAB && marked(n->group))
            continue;
        if ((n->kind != RL_HUD_PLAIN && n->kind != RL_HUD_CANVAS) || n->rule == RL_HUD_KEEP || n->rule == RL_HUD_LEFT ||
            n->rule == RL_HUD_RIGHT || n->rule == RL_HUD_MARK || n->rule == RL_HUD_KEEP_WIDE || n->rule == RL_HUD_GROW ||
            n->rule == RL_HUD_STRIP || n->rule == RL_HUD_PAGES || n->rule == RL_HUD_SPLIT)
            continue;
        if (n->rule == RL_HUD_LOOK) {
            plan_x(c, depth + 1);
            continue;
        }
        if (n->rule == RL_HUD_WIDEN) {
            span(c, depth);
            continue;
        }
        if (n->part && fabsf(ox) < 1.0f) {
            plan_x(c, depth + 1);
            continue;
        }
        reach_x(c, 0);
        float lo = g_scr[c].lo, hi = g_scr[c].hi;
        const int leaf = g_scr[c].child < 0;
        if (n->drawn) {
            if (x0 <= -e + SPAN_TOL && x1 >= e - SPAN_TOL) {
                span(c, depth);
                continue;
            }
            if (leaf) {
                lo = fminf(lo, x0);
                hi = fmaxf(hi, x1);
            }
        }
        if (lo >= e || hi <= -e || (hi - lo > 2.5f * e && fabsf(ox) > 1.0f))
            continue;
        lo = fmaxf(lo, -e - NEAR);
        hi = fminf(hi, e + NEAR);
        if (lo <= -e + SPAN_TOL && hi >= e - SPAN_TOL) {
            plan_x(c, depth + 1);
            continue;
        }
        if (lo < 0.0f && hi > 0.0f && fminf(-lo, hi) > CROSS * (hi - lo)) {
            const int at_hi = hi >= e - NEAR, at_lo = lo <= -e + NEAR;
            if (at_hi != at_lo && (leaf || hi - lo < e))
                to_side(c, at_hi ? 1 : -1);
            else
                plan_x(c, depth + 1);
            continue;
        }
        if (lo == 0.0f || hi == 0.0f || (lo < 0.0f && hi > 0.0f && (fabsf(lo + hi) * 0.5f < NEAR || (!leaf && fabsf(ox) < 1.0f)))) {
            plan_x(c, depth + 1);
            continue;
        }
        const int s = lo + hi >= 0.0f;
        if (count[s] < 64)
            side[s][count[s]++] = c;
        side_lo[s] = fminf(side_lo[s], lo);
        side_hi[s] = fmaxf(side_hi[s], hi);
    }
    for (int s = 0; s < 2; s++) {
        if (!count[s])
            continue;
        const float outer = s ? side_hi[s] : -side_lo[s];
        const int out = outer >= e - NEAR || fabsf(side_lo[s] + side_hi[s]) * 0.5f >= SIDE_SHARE * e;
        for (int k = 0; k < count[s]; k++) {
            if (out)
                to_side(side[s][k], s ? 1 : -1);
            else
                plan_x(side[s][k], depth + 1);
        }
    }
}

/** @brief Plans the children of slot p up and down, for a HUD drawn smaller than its design size. */
static void plan_y(int p, int depth)
{
    if (depth > DEPTH)
        return;
    const float e = g_sh.half_h;
    for (int c = g_scr[p].child; c >= 0; c = g_scr[c].sibling) {
        const node *n = &g_nodes[c];
        if (n->kind != RL_HUD_PLAIN || n->rule == RL_HUD_KEEP || n->rule == RL_HUD_MARK)
            continue;
        if (n->part && fabsf(n->oy) < 1.0f) {
            plan_y(c, depth + 1);
            continue;
        }
        reach_y(c, 0);
        if (g_scr[c].ylo >= e || g_scr[c].yhi <= -e)
            continue;
        const float lo = fmaxf(g_scr[c].ylo, -e - NEAR), hi = fminf(g_scr[c].yhi, e + NEAR);
        if ((lo <= -e + SPAN_TOL && hi >= e - SPAN_TOL) || (lo < 0.0f && hi > 0.0f && fminf(-lo, hi) > CROSS * (hi - lo))) {
            plan_y(c, depth + 1);
            continue;
        }
        const int up = lo + hi >= 0.0f;
        if ((up ? hi : -lo) >= e - NEAR || fabsf(lo + hi) * 0.5f >= SIDE_SHARE_Y * e)
            g_scr[c].dy = (up ? 1.0f : -1.0f) * g_sh.ey;
        else
            plan_y(c, depth + 1);
    }
}

static int marked(uint64_t group)
{
    for (int i = 0; i < g_mark_n; i++)
        if (g_marks[i] == group)
            return 1;
    return 0;
}

/** @brief The slots in use now, into g_used. */
static void gather(void)
{
    g_used_n = 0;
    for (uint32_t w = 0; w < SLOTS / 64; w++)
        for (uint64_t b = __atomic_load_n(&g_bits[w], __ATOMIC_ACQUIRE); b; b &= b - 1) {
            const int i = (int)(w * 64 + (uint32_t)__builtin_ctzll(b));
            if (__atomic_load_n(&g_nodes[i].key, __ATOMIC_ACQUIRE))
                g_used[g_used_n++] = i;
        }
}

#define EACH(i) for (int u_ = 0, i = 0; u_ < g_used_n && ((i = g_used[u_]), 1); u_++)

/** @brief Live and still its layout's. */
static int live(const node *n) { return n->key && n->group && !__atomic_load_n(&n->dead, __ATOMIC_ACQUIRE); }

/**
 * @brief One axis of a placement group spanning lo to hi: the move, after scaling by s about the canvas's origin, that
 * puts its middle share of the picture (half extent `half`, canvas units) from where it was, kept on the picture.
 */
static float place_axis(float lo, float hi, float share, float s, float half)
{
    const float mid = (lo + hi) * 0.5f, reach = (hi - lo) * 0.5f * s;
    const float room = fmaxf(0.0f, half * 0.99f - reach);
    return fminf(room, fmaxf(-room, mid + 2.0f * half * share)) - s * mid;
}

/** @brief The placement groups' moves and sizes, from where their heads and what is in them reach after the plan. */
static void place_groups(void)
{
    float place[RL_HUD_PLACES][3], box[RL_HUD_PLACES][4];
    pthread_mutex_lock(&g_lock);
    memcpy(place, g_place, sizeof place);
    memcpy(box, g_box, sizeof box);
    pthread_mutex_unlock(&g_lock);
    float lo[RL_HUD_PLACES], hi[RL_HUD_PLACES], ylo[RL_HUD_PLACES], yhi[RL_HUD_PLACES];
    for (int g = 0; g < RL_HUD_PLACES; g++) {
        lo[g] = ylo[g] = INFINITY;
        hi[g] = yhi[g] = -INFINITY;
    }
    EACH(i)
    {
        const node *n = &g_nodes[i];
        if (!live(n) || !n->place || !g_scr[i].placed)
            continue;
        const int g = n->place - 1;
        reach_x(i, 0);
        reach_y(i, 0);
        float dx = 0.0f, dy = 0.0f;
        for (int a = i, d = 0; a >= 0 && d < 64; a = g_scr[a].parent, d++) {
            if (dx == 0.0f)
                dx = g_scr[a].dx;
            if (dy == 0.0f)
                dy = g_scr[a].dy;
        }
        if (box[g][1] > box[g][0] && box[g][3] > box[g][2]) {
            const float bx = box[g][0] + box[g][1], by = box[g][2] + box[g][3];
            dx = bx > 0.0f ? g_sh.ex : bx < 0.0f ? -g_sh.ex : 0.0f;
            dy = by > 0.0f ? g_sh.ey : by < 0.0f ? -g_sh.ey : 0.0f;
            lo[g] = box[g][0] + dx;
            hi[g] = box[g][1] + dx;
            ylo[g] = box[g][2] + dy;
            yhi[g] = box[g][3] + dy;
            continue;
        }
        lo[g] = fminf(lo[g], g_scr[i].lo + dx);
        hi[g] = fmaxf(hi[g], g_scr[i].hi + dx);
        ylo[g] = fminf(ylo[g], g_scr[i].ylo + dy);
        yhi[g] = fmaxf(yhi[g], g_scr[i].yhi + dy);
    }
    const float hx = g_sh.half_w / (g_sh.qx > 0.0f ? g_sh.qx : 1.0f);
    const float hy = g_sh.half_h / (g_sh.qy > 0.0f ? g_sh.qy : 1.0f);
    EACH(i)
    {
        const node *n = &g_nodes[i];
        if (!live(n) || !n->place || !g_scr[i].placed)
            continue;
        const int g = n->place - 1;
        const float s = place[g][2] > 0.0f ? place[g][2] : 1.0f;
        if ((place[g][0] == 0.0f && place[g][1] == 0.0f && s == 1.0f) || !(hi[g] >= lo[g]) || !(yhi[g] >= ylo[g]))
            continue;
        g_scr[i].gs = s;
        g_scr[i].gx = place_axis(lo[g], hi[g], place[g][0], s, hx);
        g_scr[i].gy = place_axis(ylo[g], yhi[g], place[g][1], s, hy);
    }
}

/** @brief The plan from the noted panes; with the shape off, every pane goes back to the game's. */
static void plan(void)
{
    gather();
    EACH(i)
    {
        scratch *s = &g_scr[i];
        memset(s, 0, sizeof *s);
        s->parent = s->child = s->sibling = -1;
        s->wide = s->tall = 1.0f;
        s->gs = 1.0f;
    }
    if (active()) {
        EACH(i)
        {
            node *n = &g_nodes[i];
            if (!live(n))
                continue;
            if (!g_game.alive || !g_game.alive(n->key, n->group)) {
                n->group = 0;
                __atomic_store_n(&n->dead, 1, __ATOMIC_RELEASE);
                continue;
            }
            const node *pn = n->parent ? find(n->parent) : NULL;
            const int p = pn && pn->group ? (int)(pn - g_nodes) : -1;
            if (p < 0 || p == i)
                continue;
            g_scr[i].parent = p;
            g_scr[i].sibling = g_scr[p].child;
            g_scr[p].child = i;
        }
        EACH(i)
        if (live(&g_nodes[i]))
            rest_of(i, 0);
        g_mark_n = 0;
        EACH(i)
        {
            const node *n = &g_nodes[i];
            if (live(n) && n->rule == RL_HUD_MARK && fabsf(n->ox - g_scr[i].rest) < 1.0f && !marked(n->group) &&
                g_mark_n < MARKS)
                g_marks[g_mark_n++] = n->group;
        }
        EACH(i)
        {
            const node *n = &g_nodes[i];
            if (!live(n))
                continue;
            int top = i;
            for (int d = 0; g_scr[top].parent >= 0 && d < 64; d++)
                top = g_scr[top].parent;
            const node *t = &g_nodes[top];
            g_scr[top].menu = (uint8_t)((t->flags & RL_HUD_IS_HUD) && marked(t->group));
            g_scr[i].hud = (uint8_t)(((t->flags & RL_HUD_IS_HUD) && !g_scr[top].menu) ||
                                     ((t->flags & RL_HUD_IS_FILL) && g_sh.fill_hud));
            g_scr[i].placed = (uint8_t)(((t->flags & RL_HUD_IS_HUD) && !g_scr[top].menu) ||
                                        ((t->flags & RL_HUD_IS_PLACED) && t->kind == RL_HUD_PLAIN));
            g_scr[i].in_menu = (uint8_t)(g_sh.menus && !g_scr[i].hud && t->kind != RL_HUD_HELD &&
                                         t->kind != RL_HUD_FIXED && t->kind != RL_HUD_WHOLE &&
                                         (!(t->flags & RL_HUD_IS_HUD) || g_scr[top].menu));
        }
        EACH(i)
        {
            const node *n = &g_nodes[i];
            if (live(n) && (g_scr[i].hud || g_scr[i].in_menu) && g_scr[i].parent < 0 && n->kind == RL_HUD_PLAIN) {
                plan_x(i, 0);
                if (g_sh.ey != 0.0f && g_scr[i].hud)
                    plan_y(i, 0);
            }
        }
        if (g_sh.menus)
            EACH(i)
            {
                const node *n = &g_nodes[i];
                const int p = g_scr[i].parent;
                if (live(n) && g_scr[i].in_menu && n->kind == RL_HUD_CANVAS && p >= 0 && g_nodes[p].group != n->group)
                    plan_x(i, 0);
            }
        EACH(i)
        {
            const node *n = &g_nodes[i];
            if (!live(n) || !(g_scr[i].hud || g_scr[i].in_menu))
                continue;
            if (n->rule == RL_HUD_GROW && g_scr[i].in_menu && n->x1 > n->x0)
                g_scr[i].wide = (n->x1 - n->x0 + 2.0f * g_sh.mex) / (n->x1 - n->x0);
            if (n->rule != RL_HUD_LEFT && n->rule != RL_HUD_RIGHT)
                continue;
            int above = 0;
            for (int a = g_scr[i].parent, d = 0; a >= 0 && d < 64 && !above; a = g_scr[a].parent, d++)
                above = g_scr[a].dx != 0.0f;
            if (!above)
                to_side(i, n->rule == RL_HUD_LEFT ? -1 : 1);
        }
        EACH(i)
        {
            if (g_scr[i].dx == 0.0f)
                continue;
            for (int a = g_scr[i].parent, d = 0; a >= 0 && d < 64; a = g_scr[a].parent, d++) {
                if (g_scr[a].dx != 0.0f)
                    break;
                if (!g_nodes[a].clip)
                    continue;
                if (g_scr[a].clip_dx == 0.0f)
                    g_scr[a].clip_dx = g_scr[i].dx;
                else if (g_scr[a].clip_dx != g_scr[i].dx)
                    g_scr[a].clip_mixed = 1;
                break;
            }
        }
        EACH(i)
        {
            if (g_scr[i].clip_dx != 0.0f && !g_scr[i].clip_mixed && live(&g_nodes[i]) &&
                (g_scr[i].hud || g_scr[i].in_menu))
                g_scr[i].dx = g_scr[i].clip_dx;
        }
        if (g_sh.menus && g_sh.stride > 0.0f)
            EACH(i)
            {
                const node *n = &g_nodes[i];
                const int p = g_scr[i].parent;
                if (!live(n) || !g_scr[i].in_menu || p < 0)
                    continue;
                const int pp = g_scr[p].parent;
                const int strip = g_nodes[p].rule == RL_HUD_STRIP                                   ? p
                                  : g_nodes[p].rule == RL_HUD_PAGES && pp >= 0 &&
                                          g_nodes[pp].rule == RL_HUD_STRIP ? pp
                                                                           : -1;
                if (strip >= 0)
                    g_scr[i].space = roundf((n->ox - g_nodes[strip].ox) / g_sh.stride) * 2.0f * g_sh.mex;
            }
        if (g_sh.ex < 0.0f)
            EACH(i)
            {
                const node *n = &g_nodes[i];
                if (live(n) && n->kind == RL_HUD_HELD && n->rule == RL_HUD_IN_RIGHT)
                    to_side(i, 1);
            }
        if (g_sh.fill)
            EACH(i)
            {
                const node *n = &g_nodes[i];
                if (live(n) && (n->flags & RL_HUD_IS_FILL) && n->drawn && n->x0 <= -g_sh.half_w + SPAN_TOL &&
                    n->x1 >= g_sh.half_w - SPAN_TOL) {
                    g_scr[i].wide = g_sh.fill_x;
                    g_scr[i].tall = g_sh.fill_y;
                }
            }
        if (__atomic_load_n(&g_place_on, __ATOMIC_ACQUIRE))
            place_groups();
    }
    int changed = 0;
    EACH(i)
    {
        node *n = &g_nodes[i];
        const scratch *s = &g_scr[i];
        if (!n->key || (n->dx == s->dx && n->dy == s->dy && n->wide == s->wide && n->tall == s->tall &&
                        n->menu == s->menu && n->gs == s->gs && fabsf(n->gx - s->gx) < 0.5f &&
                        fabsf(n->gy - s->gy) < 0.5f && n->space == s->space && n->in_menu == s->in_menu))
            continue;
        told(n, s);
        n->dx = s->dx;
        n->dy = s->dy;
        n->wide = s->wide;
        n->tall = s->tall;
        n->menu = s->menu;
        n->gs = s->gs;
        n->gx = s->gx;
        n->gy = s->gy;
        n->space = s->space;
        n->in_menu = s->in_menu;
        changed = 1;
    }
    if (changed) {
        uint32_t f = __atomic_load_n(&g_force, __ATOMIC_RELAXED);
        while (f < 2 && !__atomic_compare_exchange_n(&g_force, &f, 2, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            ;
    }
}

void rl_hud_tick(void)
{
    if (!g_nodes)
        return;
    const uint64_t mark = rl_frame_count() + 1;
    if (__atomic_load_n(&g_planned_frame, __ATOMIC_RELAXED) == mark)
        return;
    if (pthread_mutex_trylock(&g_plan_lock))
        return;
    if (__atomic_load_n(&g_planned_frame, __ATOMIC_RELAXED) != mark) {
        __atomic_store_n(&g_planned_frame, mark, __ATOMIC_RELAXED);
        uint32_t f = __atomic_load_n(&g_force, __ATOMIC_RELAXED);
        if (f)
            __atomic_compare_exchange_n(&g_force, &f, f - 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        if (active())
            plan();
    }
    pthread_mutex_unlock(&g_plan_lock);
}
