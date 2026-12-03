/**
 * @file menu.c
 * @brief The pause sheet and the settings screen every guest and host shares (menu.h): the model built from the
 * settings registry on every drawing, keyboard, controller, mouse and touch navigation, and the drawing on the
 * compile screen's canvas in the approved mockups' units (.work/design/desktop-settings: two panes on a landscape
 * window, a list of pages on a portrait phone).
 */
#include <relift/appinfo.h>
#include <relift/menu.h>
#include <relift/settings.h>

#include "core.h"
#include "vkdev.h"
#include "warmup_int.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROWS_MAX 192
#define PAGES_MAX 16
#define CHOICES_MAX 48
#define HITS_MAX 256
#define PENDING_MAX 8
#define LINES_MAX 8
#define LINE_LEN 256

/* ---- look */

/** @brief The approved mockups' colors (gpu-driver widgets), dark and light. */
typedef struct pal {
    uint32_t bg, card, card2, sub, acc, line, text, amber, green, onacc, onamber, ongreen, dialog, body, track, pic;
} pal;

static const pal k_dark = { 0x14161a, 0x1e2127, 0x2b2e35, 0x9aa1ad, 0x8ab4ff, 0x2f333b, 0xffffff, 0xffc233,
                            0x7ddc9a, 0x0b1a33, 0x33260a, 0x0b2a17, 0x23262c, 0xd5d9e0, 0x3a3f48, 0x7d838e };
static const pal k_light = { 0xf4f5f7, 0xffffff, 0xe6e8ec, 0x5b6472, 0x1f5fcc, 0xd7dae0, 0x15181d, 0xb77800,
                             0x1f8a46, 0xffffff, 0xffffff, 0xffffff, 0xffffff, 0x2b313b, 0xd7dae0, 0x7d838e };

/* ---- model */

enum kind {
    K_ENUM,
    K_BOOL,
    K_SLIDER,
    K_STRCHOICE,
    K_PLAIN,
    K_EXTRA,
    K_SUBPAGE,
    K_PAGE,
    K_BIND,
    K_BINDHEAD,
    K_TABS,
    K_BUTTON,
    K_RADIO,
    K_ALLNAV,
    K_NOTE,
    K_LABEL,
    K_BANNER,
    K_HERO
};

enum pillkind { PL_NEXT, PL_ALL, PL_USE, PL_DEFAULT, PL_PENDING };

typedef struct row {
    int kind;
    const rl_setting_def *d;
    /** @brief An action or page id, or the value a radio saves ("" with null for "Same as all games"). */
    char id[128];
    bool null_value;
    /** @brief A radio of the all-games default saves with rl_settings_save_all. */
    bool to_all;
    char title[128], sub[LINE_LEN], sub2[LINE_LEN], value[96];
    int pills[3], npills;
    bool on, selected;
    float frac;
    /** @brief The column on a two-column page (-1: flow). */
    int col;
    /** @brief Layout in content units (before scrolling). */
    float x, y, w, h;
} row;

typedef struct hit {
    float x0, y0, x1, y1;
    int kind, index;
} hit;

enum { H_ROW, H_PAGE, H_TOP, H_PAUSE, H_DLG, H_TAB, H_BACKARROW };

typedef struct pending {
    char key[96];
    char val[256];
    bool null;
    bool all;
} pending;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    const rl_menu_host *host;
    const rl_menu_extra *extras;
    uint32_t nextras;
    uint32_t host_bit;
    bool keyboard, dark;
    char name[256], line[256];
    uint8_t *icon;
    uint32_t iw, ih;
    uint32_t w, h;
    float scale;
    int state;
    bool launcher, from_pause, changed_start;
    /* the settings screen's view */
    int page;
    bool home, sidebar;
    int focus;
    char sub[64];
    char choice_key[96];
    bool choice_all;
    int player;
    bool capture;
    char capture_key[96];
    float scroll;
    int pause_focus;
    /** @brief Hint lines the pause sheet drew under its card last (0 with no keyboard), for tests. */
    int pause_hint_lines;
    /* the message over the screen */
    bool dialog;
    char dlg_title[192], dlg_body[384];
    int dlg_focus, dlg_kind;
    /* the canvas */
    rl_tp_canvas cv;
    uint8_t *old_px;
    bool dirty;
    hit hits[HITS_MAX];
    int nhits;
    int down_kind, down_index;
    bool down;
    pending todo[PENDING_MAX];
    int ntodo;
    /* the row list of the last drawing, for navigation */
    int nrows;
    int focusable[ROWS_MAX];
    int nfocus;
} g = { .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER, .host_bit = RL_HOST_DESKTOP,
        .keyboard = true, .dark = true, .player = 1, .page = 0, .home = true };

enum { DLG_RESTART = 1, DLG_CAPTURE = 2 };

static const pal *P(void) { return g.dark ? &k_dark : &k_light; }

static void wake(void)
{
    g.dirty = true;
    pthread_cond_broadcast(&g.cond);
}

/** @brief Runs the host's wake with the lock released (callers hold it). */
static void after(void)
{
    const rl_menu_host *h = g.host;
    pthread_mutex_unlock(&g.lock);
    if (h && h->wake)
        h->wake();
}

/* ---- the registry, read for the screen */

/** @brief Whether the guest of this run is one of list's comma separated ids (an unknown guest matches none). */
static bool guest_in(const char *list)
{
    const char *me = rl_report_info_value("guest");
    if (!me)
        return false;
    size_t n = strlen(me);
    for (const char *id = list, *e; *id; id = *e ? e + 1 : e) {
        e = strchr(id, ',');
        if (!e)
            e = id + strlen(id);
        if ((size_t)(e - id) == n && !strncmp(id, me, n))
            return true;
    }
    return false;
}

/** @brief The key of the graphics card setting, a row only where there are 2 or more devices to choose from. */
#define CARD_KEY "vk.device"

static bool shown_here(const rl_setting_def *d)
{
    char names[2][128];
    if (d && !strcmp(d->key, CARD_KEY) && rl_vkdev_device_names(names, 2) < 2)
        return false;
    return d && (!d->hosts || (d->hosts & g.host_bit)) && (!d->guests || !*d->guests || guest_in(d->guests));
}

/** @brief The pages of the sidebar in the mockups' order; others the schema names come before Advanced. */
static const char *const k_order[] = { "Graphics", "Picture", "Screens", "Sound", "Controls", "Network", "Storage" };
/** @brief Pages a row of another page opens, not in the sidebar. */
static const char *parent_of(const char *page)
{
    return page && !strcmp(page, "On-screen controller") ? "Controls" : NULL;
}

static int page_rows(const char *page, struct row *rows, int max);

/** @brief A page's line in the list of pages: the labels of its first rows, from what this game shows there. */
static const char *sub_of(const char *page)
{
    static char out[160];
    static const struct {
        const char *p, *s;
    } fixed[] = { { "Controls", "Keys and controllers" }, { "About", "Version, licenses" },
                  { "Advanced", "For troubleshooting" } };
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        if (!strcmp(fixed[i].p, page))
            return fixed[i].s;
    static struct row rows[64];
    int n = page_rows(page, rows, 64), k = 0;
    out[0] = 0;
    for (int i = 0; i < n && k < 3; i++) {
        if (!rows[i].title[0])
            continue;
        char low[128];
        snprintf(low, sizeof low, "%s", rows[i].title);
        if (k && low[0] >= 'A' && low[0] <= 'Z' && !(low[1] >= 'A' && low[1] <= 'Z'))
            low[0] = (char)(low[0] - 'A' + 'a');
        size_t len = strlen(out);
        if (len + strlen(low) + 2 >= 34)
            break;
        snprintf(out + len, sizeof out - len, "%s%s", k ? ", " : "", low);
        k++;
    }
    return out;
}

/** @brief The page a setting shows on (NULL for none): the Advanced page for advanced ones. */
static const char *page_of(const rl_setting_def *d)
{
    if (!shown_here(d) || d->audience == RL_AUDIENCE_DEBUG)
        return NULL;
    if (d->audience == RL_AUDIENCE_ADVANCED)
        return "Advanced";
    if (!strncmp(d->key, "bind.", 5))
        return strncmp(d->key, "bind.touchpad.", 14) ? "Controls" : NULL;
    return d->page && *d->page ? d->page : NULL;
}

static bool has_page(const char *names[], int n, const char *p)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(names[i], p))
            return true;
    return false;
}

/** @brief The sidebar's pages: those with a row here, in the mockups' order, then Advanced and About. */
static int pages(const char *names[], int max)
{
    const char *seen[64];
    int ns = 0;
    size_t n = rl_settings_count();
    for (size_t i = 0; i < n; i++) {
        const char *p = page_of(rl_settings_def_at(i));
        if (p && ns < 64 && !has_page(seen, ns, p))
            seen[ns++] = p;
    }
    for (uint32_t i = 0; i < g.nextras; i++) {
        const char *p = g.extras[i].page;
        if (p && ns < 64 && !has_page(seen, ns, p))
            seen[ns++] = p;
    }
    int k = 0;
    for (size_t i = 0; i < sizeof k_order / sizeof k_order[0] && k < max; i++)
        if (has_page(seen, ns, k_order[i]))
            names[k++] = k_order[i];
    for (int i = 0; i < ns && k < max; i++) {
        bool fixed = false;
        for (size_t j = 0; j < sizeof k_order / sizeof k_order[0]; j++)
            fixed |= !strcmp(seen[i], k_order[j]);
        if (!fixed && strcmp(seen[i], "Advanced") && !parent_of(seen[i]))
            names[k++] = seen[i];
    }
    if (has_page(seen, ns, "Advanced") && k < max)
        names[k++] = "Advanced";
    if (k < max)
        names[k++] = "About";
    return k;
}

/** @brief The name a page shows: Android calls Storage Game data, as the approved Android pages do. */
static const char *page_title(const char *p)
{
    return g.host_bit == RL_HOST_ANDROID && !strcmp(p, "Storage") ? "Game data" : p;
}

static const char *choice_word(const rl_setting_def *d, uint32_t i)
{
    if (i >= d->nchoices)
        return "";
    return d->choice_labels && d->choice_labels[i] ? d->choice_labels[i] : d->choices[i];
}

static int choice_index(const rl_setting_def *d, const char *v)
{
    for (uint32_t i = 0; i < d->nchoices; i++)
        if (!strcmp(d->choices[i], v))
            return (int)i;
    return -1;
}

/** @brief The value each next-start setting had when the menu first looked (the value the running game started with,
 * since only the menu changes settings while a game runs). */
#define STARTS_MAX 96
static struct {
    const rl_setting_def *d;
    char v[128];
} g_starts[STARTS_MAX];
static int g_nstarts;

/** @brief Whether d (a next-start setting) now differs from what the game started with. */
static bool pending_change(const rl_setting_def *d)
{
    char now[128];
    rl_setting_text(d->key, RL_SOURCE_ENV, now, sizeof now);
    for (int i = 0; i < g_nstarts; i++)
        if (g_starts[i].d == d)
            return strcmp(g_starts[i].v, now) != 0;
    if (g_nstarts < STARTS_MAX) {
        g_starts[g_nstarts].d = d;
        snprintf(g_starts[g_nstarts].v, sizeof g_starts[0].v, "%s", now);
        g_nstarts++;
    }
    return false;
}

/** @brief Notes the start value of every next-start setting (before the menu changes any). */
static void note_starts(void)
{
    size_t n = rl_settings_count();
    for (size_t i = 0; i < n; i++) {
        const rl_setting_def *d = rl_settings_def_at(i);
        if (d && d->apply == RL_APPLY_START)
            pending_change(d);
    }
}

static bool all_layer(void)
{
    char p[4096];
    return rl_settings_all_file(p, sizeof p);
}

static void add_pill(row *r, int k)
{
    if (r->npills < 3)
        r->pills[r->npills++] = k;
}

static void sentence(char *out, size_t n, const char *s)
{
    snprintf(out, n, "%s", s ? s : "");
}

/** @brief The host's values for a string setting, with their words. */
static uint32_t host_choices(const char *key, char (*v)[128], char (*l)[128], uint32_t max)
{
    uint32_t n = g.host && g.host->choices ? g.host->choices(key, v, l, max) : 0;
    if (n || strcmp(key, CARD_KEY) || max < 2)
        return n;
    /* the graphics cards: Automatic (the first that can present), then each device by name */
    snprintf(v[0], 128, "%s", "");
    snprintf(l[0], 128, "%s", "Automatic");
    n = 1 + rl_vkdev_device_names(v + 1, max - 1);
    n = n > max ? max : n;
    for (uint32_t i = 1; i < n; i++)
        snprintf(l[i], 128, "%s", v[i]);
    return n;
}

/** @brief The key of the render resolution setting, whose choices are the running game's own sizes (rl_render_sizes). */
#define RENDER_KEY "video.render_resolution"

/**
 * @brief The choices of a setting whose list the guest gives at run time: values and words (the console's size has the
 * value "0"). Zero for any other setting, and for a game with no list.
 */
static uint32_t runtime_choices(const char *key, char (*v)[128], char (*l)[128], uint32_t max)
{
    if (strcmp(key, RENDER_KEY))
        return 0;
    rl_render_size sizes[CHOICES_MAX];
    size_t n = rl_render_sizes(sizes, max < CHOICES_MAX ? max : CHOICES_MAX);
    for (size_t i = 0; i < n; i++) {
        snprintf(v[i], 128, "%u", sizes[i].console ? 0u : sizes[i].lines);
        snprintf(l[i], 128, "%s", sizes[i].label ? sizes[i].label : "");
    }
    return (uint32_t)n;
}

/** @brief Which of n runtime choices the stored value v (lines) names: its own, else the largest size at or below it. */
static int runtime_choice_index(const char (*cv)[128], uint32_t n, const char *v)
{
    long want = atol(v), best = -1;
    int at = n ? 0 : -1;
    for (uint32_t i = 0; i < n; i++) {
        long lines = atol(cv[i]);
        if (lines == want)
            return (int)i;
        if (lines && lines <= want && lines > best) {
            best = lines;
            at = (int)i;
        }
    }
    return want ? at : 0;
}

/** @brief Fills r for the setting d on a page. */
static void setting_row(row *r, const rl_setting_def *d)
{
    memset(r, 0, sizeof *r);
    r->d = d;
    r->col = -1;
    sentence(r->title, sizeof r->title, d->label && *d->label ? d->label : d->key);
    char v[256];
    rl_setting_text(d->key, RL_SOURCE_ENV, v, sizeof v);
    char rv[CHOICES_MAX][128], rl[CHOICES_MAX][128];
    uint32_t rn = runtime_choices(d->key, rv, rl, CHOICES_MAX);
    if (rn) {
        r->kind = K_STRCHOICE;
        sentence(r->sub, sizeof r->sub, rl[runtime_choice_index((const char(*)[128])rv, rn, v)]);
        sentence(r->sub2, sizeof r->sub2, d->help);
        if (d->scope == RL_SCOPE_DEVICE && all_layer())
            add_pill(r, PL_ALL);
        if (d->apply == RL_APPLY_START && !g.launcher)
            add_pill(r, pending_change(d) ? PL_PENDING : PL_NEXT);
        return;
    }
    switch (d->type) {
    case RL_SETTING_ENUM: {
        r->kind = K_ENUM;
        int i = choice_index(d, v);
        const char *word = i >= 0 ? choice_word(d, (uint32_t)i) : v;
        sentence(r->sub, sizeof r->sub, word);
        sentence(r->sub2, sizeof r->sub2, d->help);
        break;
    }
    case RL_SETTING_ACTION:
        /* a button: choosing it presses it */
        r->kind = K_EXTRA;
        sentence(r->id, sizeof r->id, d->key);
        sentence(r->sub, sizeof r->sub, d->nchoices ? d->choices[0] : "Press");
        sentence(r->sub2, sizeof r->sub2, d->help);
        break;
    case RL_SETTING_BOOL:
        r->kind = K_BOOL;
        r->on = !strcmp(v, "true");
        sentence(r->sub, sizeof r->sub, d->help);
        break;
    case RL_SETTING_INT:
    case RL_SETTING_FLOAT: {
        r->kind = K_SLIDER;
        double lo = d->type == RL_SETTING_INT ? (double)d->min_int : d->min_float;
        double hi = d->type == RL_SETTING_INT ? (double)d->max_int : d->max_float;
        double x = atof(v);
        r->frac = hi > lo ? (float)((x - lo) / (hi - lo)) : 0;
        if (d->type == RL_SETTING_INT && lo == 0 && hi == 100)
            snprintf(r->value, sizeof r->value, "%d%%", (int)x);
        else if (d->type == RL_SETTING_FLOAT && lo == 0 && hi == 1)
            snprintf(r->value, sizeof r->value, "%d%%", (int)lround(x * 100));
        else if (d->type == RL_SETTING_INT && strlen(d->key) > 5 && !strcmp(d->key + strlen(d->key) - 5, "scale"))
            snprintf(r->value, sizeof r->value, "%dx", (int)x);
        else if (d->type == RL_SETTING_INT && lo >= 50 && hi <= 200)
            snprintf(r->value, sizeof r->value, "%d%%", (int)x);
        else
            snprintf(r->value, sizeof r->value, "%g", x);
        sentence(r->sub, sizeof r->sub, d->help);
        break;
    }
    default: {
        char cv[CHOICES_MAX][128], cl[CHOICES_MAX][128];
        uint32_t n = host_choices(d->key, cv, cl, CHOICES_MAX);
        if (g.host && g.host->opens && g.host->opens(d->key)) {
            r->kind = K_EXTRA;
            sentence(r->id, sizeof r->id, d->key);
            sentence(r->sub, sizeof r->sub, n ? cl[0] : *v ? v : "Automatic");
            sentence(r->sub2, sizeof r->sub2, n > 1 ? cl[1] : d->help);
            break;
        }
        const char *shown = *v ? v : "Automatic";
        for (uint32_t i = 0; i < n; i++)
            if (!strcmp(cv[i], v))
                shown = cl[i];
        r->kind = n ? K_STRCHOICE : K_PLAIN;
        sentence(r->sub, sizeof r->sub, shown);
        sentence(r->sub2, sizeof r->sub2, d->help);
        break;
    }
    }
    if (d->scope == RL_SCOPE_DEVICE && all_layer())
        add_pill(r, PL_ALL);
    if (d->apply == RL_APPLY_START && !g.launcher)
        add_pill(r, pending_change(d) ? PL_PENDING : PL_NEXT);
}

typedef struct entry {
    int32_t order;
    const rl_setting_def *d;
    const rl_menu_extra *x;
} entry;

static int by_order(const void *a, const void *b)
{
    const entry *x = a, *y = b;
    return (x->order > y->order) - (x->order < y->order);
}

/** @brief Whether d shows: a mod's own row only while its mod (the setting mod.<owner>) is on. */
static bool owner_on(const rl_setting_def *d)
{
    if (!d->owner || !*d->owner)
        return true;
    char key[160];
    snprintf(key, sizeof key, "mod.%s", d->owner);
    return rl_settings_def(key) && rl_setting_bool(key);
}

/** @brief The rows of a page (settings and host rows in order; a section's heading above its first row). */
static int page_rows(const char *page, row *rows, int max)
{
    entry e[ROWS_MAX];
    int n = 0;
    size_t count = rl_settings_count();
    for (size_t i = 0; i < count && n < ROWS_MAX; i++) {
        const rl_setting_def *d = rl_settings_def_at(i);
        const char *p = page_of(d);
        char sv[1][128], sl[1][128];
        if (p && !strcmp(p, page) && strncmp(d->key, "bind.", 5) &&
            (strcmp(d->key, RENDER_KEY) || runtime_choices(d->key, sv, sl, 1)) && owner_on(d))
            e[n++] = (entry){ d->order, d, NULL };
    }
    for (uint32_t i = 0; i < g.nextras && n < ROWS_MAX; i++)
        if (g.extras[i].page && !strcmp(g.extras[i].page, page))
            e[n++] = (entry){ g.extras[i].order, NULL, &g.extras[i] };
    qsort(e, (size_t)n, sizeof e[0], by_order);
    int k = 0;
    const char *section = NULL;
    for (int i = 0; i < n && k < max; i++) {
        const char *s = e[i].d && e[i].d->section && *e[i].d->section ? e[i].d->section : NULL;
        if (s && (!section || strcmp(s, section)) && k + 1 < max) {
            row *h = &rows[k++];
            memset(h, 0, sizeof *h);
            h->kind = K_LABEL;
            h->col = -1;
            sentence(h->title, sizeof h->title, s);
        }
        section = s;
        row *r = &rows[k++];
        if (e[i].d) {
            setting_row(r, e[i].d);
        } else {
            memset(r, 0, sizeof *r);
            r->kind = K_EXTRA;
            r->col = -1;
            sentence(r->id, sizeof r->id, e[i].x->id);
            sentence(r->title, sizeof r->title, e[i].x->title);
            sentence(r->sub, sizeof r->sub, e[i].x->sub);
            sentence(r->sub2, sizeof r->sub2, e[i].x->sub2);
            if (e[i].x->pill && !strcmp(e[i].x->pill, "Next start") && !g.launcher)
                add_pill(r, PL_NEXT);
        }
    }
    /* pages this one opens */
    const char *seen[8];
    int ns = 0;
    for (size_t i = 0; i < count && k < max; i++) {
        const char *p = page_of(rl_settings_def_at(i));
        const char *up = parent_of(p);
        if (up && !strcmp(up, page) && !has_page(seen, ns, p) && ns < 8) {
            seen[ns++] = p;
            row *r = &rows[k++];
            memset(r, 0, sizeof *r);
            r->kind = K_SUBPAGE;
            r->col = 1;
            sentence(r->id, sizeof r->id, p);
            sentence(r->title, sizeof r->title, p);
            sentence(r->sub, sizeof r->sub, "Opacity, size, layout");
        }
    }
    return k;
}

/* ---- bindings */

static const char *pad_word(const char *n, char *buf, size_t size)
{
    static const struct {
        const char *n, *w;
    } t[] = {
        { "south", "A (south)" },
        { "east", "B (east)" },
        { "west", "X (west)" },
        { "north", "Y (north)" },
        { "left_shoulder", "LB" },
        { "right_shoulder", "RB" },
        { "left_trigger", "LT" },
        { "right_trigger", "RT" },
        { "start", "Start" },
        { "back", "Back" },
        { "guide", "Home" },
        { "dpad_up", "D-pad up" },
        { "dpad_down", "D-pad down" },
        { "dpad_left", "D-pad left" },
        { "dpad_right", "D-pad right" },
        { "left_stick", "Left stick press" },
        { "right_stick", "Right stick press" },
        { "left_x", "Left stick" },
        { "left_y", "Left stick" },
        { "right_x", "Right stick" },
        { "right_y", "Right stick" },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strncmp(n, t[i].n, strlen(t[i].n)) && (!n[strlen(t[i].n)] || n[strlen(t[i].n)] == '+' ||
                                                    n[strlen(t[i].n)] == '-'))
            return t[i].w;
    snprintf(buf, size, "%s", n);
    return buf;
}

static void key_word(const char *n, char *out, size_t size)
{
    static const struct {
        const char *n, *w;
    } t[] = {
        { "escape", "Esc" },   { "return", "Enter" },   { "enter", "Enter" },  { "backspace", "Backspace" },
        { "space", "Space" },  { "up", "Up" }, { "down", "Down" }, { "left", "Left" },
        { "right", "Right" }, { "tab", "Tab" },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(n, t[i].n)) {
            snprintf(out, size, "%s", t[i].w);
            return;
        }
    snprintf(out, size, "%s", n);
    if (out[0] >= 'a' && out[0] <= 'z')
        out[0] = (char)(out[0] - 'a' + 'A');
    for (char *c = out; *c; c++)
        if (*c == '_')
            *c = ' ';
}

/** @brief Splits a binding into its keyboard words and its controller words. */
static void binding_words(const char *b, char *keys, size_t kn, char *pads, size_t pn)
{
    keys[0] = pads[0] = 0;
    const char *s = b ? b : "";
    while (*s) {
        const char *e = strchr(s, ',');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        char tok[96];
        snprintf(tok, sizeof tok, "%.*s", (int)(n < sizeof tok ? n : sizeof tok - 1), s);
        char w[96];
        char *colon = strchr(tok, ':');
        if (colon) {
            *colon = 0;
            const char *name = colon + 1;
            if (!strcmp(tok, "key")) {
                key_word(name, w, sizeof w);
                if (!strstr(keys, w))
                    snprintf(keys + strlen(keys), kn - strlen(keys), "%s%s", *keys ? ", " : "", w);
            } else if (!strncmp(tok, "gamepad", 7)) {
                char buf[96];
                const char *pw = pad_word(name, buf, sizeof buf);
                if (!strstr(pads, pw))
                    snprintf(pads + strlen(pads), pn - strlen(pads), "%s%s", *pads ? ", " : "", pw);
            }
        }
        s = e ? e + 1 : s + n;
    }
}

static void control_word(const char *id, char *out, size_t n)
{
    static const struct {
        const char *id, *w;
    } t[] = { { "zl", "ZL" }, { "zr", "ZR" }, { "plus", "Plus" }, { "minus", "Minus" }, { "l", "L" },
              { "r", "R" },   { "a", "A" },   { "b", "B" },       { "x", "X" },         { "y", "Y" },
              { "lstick", "Left stick" }, { "rstick", "Right stick" } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(id, t[i].id)) {
            snprintf(out, n, "%s", t[i].w);
            return;
        }
    key_word(id, out, n);
}

static int controls_rows(row *rows, int max)
{
    int k = 0;
    row *t = &rows[k++];
    memset(t, 0, sizeof *t);
    t->kind = K_TABS;
    t->col = 0;
    size_t count = rl_settings_count();
    char prefix[32];
    snprintf(prefix, sizeof prefix, "bind.p%d.", g.player);
    for (uint32_t i = 0; i < g.nextras && k < max; i++)
        if (g.extras[i].page && !strcmp(g.extras[i].page, "Controls") && g.extras[i].order < 0) {
            row *r = &rows[k++];
            memset(r, 0, sizeof *r);
            r->kind = K_PLAIN;
            r->col = 0;
            sentence(r->title, sizeof r->title, g.extras[i].title);
            sentence(r->sub, sizeof r->sub, g.extras[i].sub);
            sentence(r->sub2, sizeof r->sub2, g.extras[i].sub2);
        }
    row *h = &rows[k++];
    memset(h, 0, sizeof *h);
    h->kind = K_BINDHEAD;
    h->col = 0;
    for (size_t i = 0; i < count && k < max; i++) {
        const rl_setting_def *d = rl_settings_def_at(i);
        if (!d || strncmp(d->key, prefix, strlen(prefix)))
            continue;
        const char *id = d->key + strlen(prefix);
        /* one row for an axis's two halves */
        size_t idn = strlen(id);
        if (idn > 2 && (id[idn - 1] == '-' || id[idn - 1] == '+'))
            continue;
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_BIND;
        r->d = d;
        r->col = 0;
        control_word(id, r->title, sizeof r->title);
        binding_words(rl_setting_binding(d->key), r->sub, sizeof r->sub, r->sub2, sizeof r->sub2);
    }
    if (k < max) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_PLAIN;
        r->col = 1;
        sentence(r->title, sizeof r->title, "Settings button");
        sentence(r->sub, sizeof r->sub,
                 g.host_bit == RL_HOST_DESKTOP ? "F1, or the controller's Home button" : "The controller's Home button");
        sentence(r->sub2, sizeof r->sub2, "Hold Minus and Plus for 1 second on pads with no Home button");
    }
    if (k < max && rl_settings_def("system.console_mode") && g.host_bit == RL_HOST_DESKTOP) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_PLAIN;
        r->col = 1;
        sentence(r->title, sizeof r->title, "Console mode button");
        sentence(r->sub, sizeof r->sub, "F2 docks or undocks the console");
    }
    if (k < max) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_BUTTON;
        r->col = 1;
        snprintf(r->id, sizeof r->id, "reset_player");
        snprintf(r->title, sizeof r->title, "Reset player %d", g.player);
    }
    int base = k;
    k += page_rows("Controls", rows + k, max - k);
    for (int i = base; i < k; i++)
        if (rows[i].col < 0)
            rows[i].col = 1;
    return k;
}

/* ---- the views */

static void note_row(row *r, int kind, const char *text, const char *body)
{
    memset(r, 0, sizeof *r);
    r->kind = kind;
    r->col = -1;
    sentence(r->title, sizeof r->title, text);
    sentence(r->sub, sizeof r->sub, body);
}

static int choice_rows(const rl_setting_def *d, bool to_all, row *rows, int max, char *title, size_t tn)
{
    int k = 0;
    bool layer = all_layer() && d->scope == RL_SCOPE_GAME && !to_all;
    char v[256], allv[256];
    rl_setting_text(d->key, RL_SOURCE_ENV, v, sizeof v);
    rl_setting_text(d->key, RL_SOURCE_ALL_GAMES, allv, sizeof allv);
    rl_setting_source src = rl_setting_source_of(d->key);
    const char *picked = to_all ? allv : v;
    char cv[CHOICES_MAX][128], cl[CHOICES_MAX][128];
    uint32_t n = 0;
    if (d->type == RL_SETTING_ENUM) {
        n = d->nchoices < CHOICES_MAX ? d->nchoices : CHOICES_MAX;
        for (uint32_t i = 0; i < n; i++) {
            snprintf(cv[i], sizeof cv[i], "%s", d->choices[i]);
            snprintf(cl[i], sizeof cl[i], "%s", choice_word(d, i));
        }
    } else if (!(n = runtime_choices(d->key, cv, cl, CHOICES_MAX))) {
        n = host_choices(d->key, cv, cl, CHOICES_MAX);
    }
    snprintf(title, tn, "%s", to_all ? "Default for all games" : d->label);
    char intro[LINE_LEN];
    if (to_all)
        snprintf(intro, sizeof intro, "Used by every game that doesn't choose its own.");
    else
        snprintf(intro, sizeof intro, "%s%s", d->help ? d->help : "", d->help && *d->help ? "." : "");
    if (*intro && k < max)
        note_row(&rows[k++], K_NOTE, intro, NULL);
    const char *allword = allv;
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(cv[i], allv))
            allword = cl[i];
    if (layer && k < max) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_RADIO;
        r->col = -1;
        r->null_value = true;
        sentence(r->title, sizeof r->title, "Same as all games");
        snprintf(r->sub, sizeof r->sub, "%s, the default for all games", allword);
        r->selected = src != RL_SOURCE_GAME && src != RL_SOURCE_ENV;
    }
    int def = d->type == RL_SETTING_ENUM ? (int)d->def_int : !strcmp(d->key, RENDER_KEY) ? 0 : -1;
    for (uint32_t i = 0; i < n && k < max; i++) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_RADIO;
        r->col = -1;
        r->to_all = to_all;
        sentence(r->id, sizeof r->id, cv[i]);
        sentence(r->title, sizeof r->title, cl[i]);
        if (d->choice_help && d->type == RL_SETTING_ENUM && i < d->nchoices && d->choice_help[i])
            sentence(r->sub, sizeof r->sub, d->choice_help[i]);
        bool runtime = !strcmp(d->key, RENDER_KEY);
        bool mine = runtime ? (int)i == runtime_choice_index((const char(*)[128])cv, n, picked) : !strcmp(cv[i], picked);
        r->selected = mine && (to_all || !layer || src == RL_SOURCE_GAME || src == RL_SOURCE_ENV);
        if (!to_all && !strcmp(cv[i], v))
            add_pill(r, PL_USE);
        else if ((int)i == def)
            add_pill(r, PL_DEFAULT);
    }
    if (layer && k < max) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_ALLNAV;
        r->col = -1;
        sentence(r->title, sizeof r->title, "Default for all games");
        snprintf(r->sub, sizeof r->sub, "%s. Used by every game that doesn't choose its own", allword);
    }
    if (k < max && !g.launcher)
        note_row(&rows[k++], K_NOTE,
                 d->apply == RL_APPLY_LIVE ? "Changes right away." : "Takes effect next start.", NULL);
    return k;
}

static int about_rows(row *rows, int max)
{
    int k = 0;
    row *r = &rows[k++];
    memset(r, 0, sizeof *r);
    r->kind = K_HERO;
    r->col = -1;
    const char *id = rl_settings_game();
    if (id && k < max) {
        r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_PLAIN;
        r->col = -1;
        sentence(r->title, sizeof r->title, "Game ID");
        sentence(r->sub, sizeof r->sub, id);
    }
    const char *v = rl_report_info_value("relift");
    if (v && k < max) {
        r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_PLAIN;
        r->col = -1;
        sentence(r->title, sizeof r->title, "Built with relift");
        sentence(r->sub, sizeof r->sub, v);
    }
    if (k < max) {
        r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_PLAIN;
        r->col = -1;
        sentence(r->title, sizeof r->title, "Licenses");
        sentence(r->sub, sizeof r->sub, "relift and the open source it uses");
    }
    if (k < max && g.host && g.host->action) {
        r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_BUTTON;
        r->col = -1;
        sentence(r->id, sizeof r->id, "copy_details");
        sentence(r->title, sizeof r->title, "Copy details for a bug report");
    }
    return k;
}

/** @brief The rows of the view that shows now, and its title. */
static int build(row *rows, int max, char *title, size_t tn, bool *two_col_ok)
{
    const char *names[PAGES_MAX];
    int np = pages(names, PAGES_MAX);
    if (g.page >= np)
        g.page = np - 1;
    if (g.page < 0)
        g.page = 0;
    *two_col_ok = false;
    if (*g.choice_key) {
        const rl_setting_def *d = rl_settings_def(g.choice_key);
        if (d)
            return choice_rows(d, g.choice_all, rows, max, title, tn);
        g.choice_key[0] = 0;
    }
    if (*g.sub) {
        snprintf(title, tn, "%s", g.sub);
        return page_rows(g.sub, rows, max);
    }
    const char *p = names[g.page];
    snprintf(title, tn, "%s", page_title(p));
    *two_col_ok = true;
    if (!strcmp(p, "Controls"))
        return controls_rows(rows, max);
    if (!strcmp(p, "About"))
        return about_rows(rows, max);
    int k = 0;
    if (!strcmp(p, "Advanced"))
        note_row(&rows[k++], K_BANNER, "For troubleshooting",
                 "These change how the game runs. Leave them on Automatic unless a guide or a bug report asks you to "
                 "change one.");
    k += page_rows(p, rows + k, max - k);
    return k;
}

static bool focusable(const row *r)
{
    return r->kind != K_NOTE && r->kind != K_LABEL && r->kind != K_BANNER && r->kind != K_HERO &&
           r->kind != K_BINDHEAD && !(r->kind == K_PLAIN && !r->d);
}

/* ---- actions (lock held; settings are written after it is released) */

static void queue(const char *key, const char *val, bool all)
{
    if (g.ntodo >= PENDING_MAX)
        return;
    pending *p = &g.todo[g.ntodo++];
    snprintf(p->key, sizeof p->key, "%s", key);
    snprintf(p->val, sizeof p->val, "%s", val ? val : "");
    p->null = val == NULL;
    p->all = all;
}

static void close_screen(int next)
{
    g.state = RL_MENU_CLOSED;
    g.dialog = false;
    g.capture = false;
    g.choice_key[0] = g.sub[0] = 0;
    g.scroll = 0;
    if (next == RL_MENU_NEXT_PAUSE)
        g.state = RL_MENU_PAUSE;
    wake();
}

static void leave_screen(void)
{
    const rl_menu_host *h = g.host;
    if (g.launcher) {
        bool restart = g.changed_start && h && h->restart;
        g.launcher = false;
        close_screen(RL_MENU_NEXT_START);
        pthread_mutex_unlock(&g.lock);
        if (restart)
            h->restart();
        else if (h && h->closed)
            h->closed(RL_MENU_NEXT_START);
        pthread_mutex_lock(&g.lock);
        return;
    }
    bool to_pause = g.from_pause;
    close_screen(RL_MENU_NEXT_RESUME);
    pthread_mutex_unlock(&g.lock);
    if (h && h->closed)
        h->closed(to_pause ? RL_MENU_NEXT_RESUME : RL_MENU_NEXT_RESUME);
    pthread_mutex_lock(&g.lock);
}

static void host_action(const char *id)
{
    const rl_menu_host *h = g.host;
    pthread_mutex_unlock(&g.lock);
    if (h && h->action)
        h->action(id);
    pthread_mutex_lock(&g.lock);
}

static void slider_step(const rl_setting_def *d, int dir, float frac)
{
    char v[64];
    if (d->type == RL_SETTING_INT) {
        int64_t lo = d->min_int, hi = d->max_int;
        int64_t step = (hi - lo) / 20;
        if (d->step_int > step)
            step = d->step_int;
        if (step < 1)
            step = 1;
        char cur[64];
        rl_setting_text(d->key, RL_SOURCE_ENV, cur, sizeof cur);
        int64_t x = dir ? atoll(cur) + dir * step : lo + (int64_t)llround((double)frac * (double)(hi - lo));
        if (d->step_int > 1)
            x = lo + (x - lo) / d->step_int * d->step_int;
        x = x < lo ? lo : x > hi ? hi : x;
        snprintf(v, sizeof v, "%lld", (long long)x);
    } else {
        double lo = d->min_float, hi = d->max_float;
        char cur[64];
        rl_setting_text(d->key, RL_SOURCE_ENV, cur, sizeof cur);
        double x = dir ? atof(cur) + dir * (hi - lo) / 20 : lo + frac * (hi - lo);
        if (d->step_float > 0)
            x = lo + round((x - lo) / d->step_float) * d->step_float;
        x = x < lo ? lo : x > hi ? hi : x;
        snprintf(v, sizeof v, "%g", x);
    }
    queue(d->key, v, false);
}

static void open_choice(const char *key, bool all)
{
    snprintf(g.choice_key, sizeof g.choice_key, "%s", key);
    g.choice_all = all;
    g.focus = 0;
    g.scroll = 0;
    g.sidebar = false;
}

static void activate(const row *r, int index)
{
    switch (r->kind) {
    case K_ENUM:
    case K_STRCHOICE:
        open_choice(r->d->key, false);
        break;
    case K_BOOL:
        queue(r->d->key, r->on ? "false" : "true", false);
        break;
    case K_SLIDER:
        break;
    case K_EXTRA:
    case K_BUTTON:
        if (r->d && r->d->type == RL_SETTING_ACTION) {
            queue(r->d->key, "press", false);
        } else if (!strcmp(r->id, "reset_player")) {
            char prefix[32];
            snprintf(prefix, sizeof prefix, "bind.p%d.", g.player);
            size_t n = rl_settings_count();
            for (size_t i = 0; i < n; i++) {
                const rl_setting_def *d = rl_settings_def_at(i);
                if (d && !strncmp(d->key, prefix, strlen(prefix)))
                    queue(d->key, NULL, false);
                if (g.ntodo == PENDING_MAX) {
                    pthread_mutex_unlock(&g.lock);
                    for (int k = 0; k < g.ntodo; k++)
                        rl_settings_save(g.todo[k].key, NULL);
                    pthread_mutex_lock(&g.lock);
                    g.ntodo = 0;
                }
            }
        } else {
            host_action(r->id);
        }
        break;
    case K_SUBPAGE:
        snprintf(g.sub, sizeof g.sub, "%s", r->id);
        g.focus = 0;
        g.scroll = 0;
        break;
    case K_PAGE: {
        const char *names[PAGES_MAX];
        int np = pages(names, PAGES_MAX);
        for (int i = 0; i < np; i++)
            if (!strcmp(page_title(names[i]), r->title))
                g.page = i;
        g.home = false;
        g.focus = 0;
        g.scroll = 0;
        break;
    }
    case K_BIND:
        g.capture = true;
        snprintf(g.capture_key, sizeof g.capture_key, "%s", r->d->key);
        g.dialog = true;
        g.dlg_kind = DLG_CAPTURE;
        g.dlg_focus = 0;
        {
            char keys[256], pads[256], all[600];
            binding_words(rl_setting_binding(r->d->key), keys, sizeof keys, pads, sizeof pads);
            snprintf(all, sizeof all, "%s%s%s", keys, *keys && *pads ? ", " : "", pads);
            snprintf(g.dlg_title, sizeof g.dlg_title, "Press a key or button for %s", r->title);
            snprintf(g.dlg_body, sizeof g.dlg_body, "Player %d. It adds to what %s already has%s%s.%s", g.player,
                     r->title, *all ? ": " : "", *all ? all : " (nothing)",
                     g.keyboard ? " Esc cancels, Delete clears it." : " B cancels.");
        }
        break;
    case K_RADIO: {
        const char *key = g.choice_key;
        if (r->null_value)
            queue(key, NULL, false);
        else
            queue(key, r->id, r->to_all);
        break;
    }
    case K_ALLNAV:
        g.choice_all = true;
        g.focus = 0;
        g.scroll = 0;
        break;
    default:
        break;
    }
    (void)index;
}

/** @brief Writes the queued settings with the lock released, then asks for a restart where one is needed. */
static void flush(void)
{
    pending todo[PENDING_MAX];
    int n = g.ntodo;
    memcpy(todo, g.todo, sizeof todo);
    g.ntodo = 0;
    if (!n)
        return;
    pthread_mutex_unlock(&g.lock);
    const rl_setting_def *restart = NULL;
    char word[128] = "";
    for (int i = 0; i < n; i++) {
        char before[256], now[256];
        rl_setting_text(todo[i].key, RL_SOURCE_ENV, before, sizeof before);
        bool ok = todo[i].all ? rl_settings_save_all(todo[i].key, todo[i].null ? NULL : todo[i].val)
                              : rl_settings_save(todo[i].key, todo[i].null ? NULL : todo[i].val);
        rl_setting_text(todo[i].key, RL_SOURCE_ENV, now, sizeof now);
        const rl_setting_def *d = rl_settings_def(todo[i].key);
        if (ok && d && d->apply == RL_APPLY_START && strcmp(before, now)) {
            restart = d;
            int c = d->type == RL_SETTING_ENUM ? choice_index(d, now) : -1;
            snprintf(word, sizeof word, "%s", c >= 0 ? choice_word(d, (uint32_t)c) : "the new setting");
        }
    }
    pthread_mutex_lock(&g.lock);
    if (restart && g.launcher)
        g.changed_start = true;
    else if (restart && g.state == RL_MENU_SETTINGS) {
        g.dialog = true;
        g.dlg_kind = DLG_RESTART;
        g.dlg_focus = g.host && g.host->restart ? 1 : 0;
        snprintf(g.dlg_title, sizeof g.dlg_title, "Restart to use %s", word);
        char lower[128];
        snprintf(lower, sizeof lower, "%s", restart->label ? restart->label : restart->key);
        for (char *c = lower; *c; c++)
            if (*c >= 'A' && *c <= 'Z')
                *c = (char)(*c - 'A' + 'a');
        snprintf(g.dlg_body, sizeof g.dlg_body,
                 "The game picks its %s when it starts.%s", lower,
                 g.host && g.host->restart ? " Progress you haven't saved in the game is lost." : " It applies the next time you start the game.");
    }
    wake();
}

/* ---- the pause sheet */

typedef struct pitem {
    const char *label, *key;
    int id;
} pitem;

enum { PI_RESUME, PI_SETTINGS, PI_CONSOLE, PI_FULL, PI_LEAVE };

static int pause_items(pitem *it)
{
    int n = 0;
    it[n++] = (pitem){ "Resume", "Esc", PI_RESUME };
    it[n++] = (pitem){ "Settings", "F1", PI_SETTINGS };
    if (rl_settings_def("system.console_mode"))
        it[n++] = (pitem){ rl_setting_enum("system.console_mode") == 1 ? "Switch to Handheld mode" : "Switch to TV mode",
                           "F2", PI_CONSOLE };
    if (g.host_bit == RL_HOST_DESKTOP && rl_settings_def("video.fullscreen"))
        it[n++] = (pitem){ rl_setting_bool("video.fullscreen") ? "Leave fullscreen" : "Fullscreen", "F11", PI_FULL };
    it[n++] = (pitem){ "Leave game", "", PI_LEAVE };
    if (!g.keyboard)
        for (int i = 0; i < n; i++)
            it[i].key = "";
    return n;
}

static void pause_choose(int id)
{
    switch (id) {
    case PI_RESUME:
        close_screen(RL_MENU_NEXT_RESUME);
        break;
    case PI_SETTINGS:
        g.state = RL_MENU_SETTINGS;
        g.from_pause = true;
        g.sidebar = false;
        g.focus = 0;
        g.home = true;
        wake();
        break;
    case PI_CONSOLE:
        queue("system.console_mode", rl_setting_enum("system.console_mode") == 1 ? "handheld" : "docked", false);
        close_screen(RL_MENU_NEXT_RESUME);
        break;
    case PI_FULL:
        queue("video.fullscreen", rl_setting_bool("video.fullscreen") ? "false" : "true", false);
        break;
    case PI_LEAVE: {
        const rl_menu_host *h = g.host;
        close_screen(RL_MENU_NEXT_RESUME);
        pthread_mutex_unlock(&g.lock);
        if (h && h->leave)
            h->leave();
        pthread_mutex_lock(&g.lock);
        break;
    }
    default:
        break;
    }
}

/* ---- layout */

/** @brief The size of the screen in units, and the unit's pixels. */
static float unit(float *uw, float *uh)
{
    float k = g.scale;
    if (k <= 0) {
        k = (float)g.h / 1800.0f;
        if (k < 0.5f)
            k = 0.5f;
    }
    *uw = (float)g.w / k;
    *uh = (float)g.h / k;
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
    rl_tp_canvas *c = &g.cv;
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
    rl_tp_rrect(&g.cv, x * k, (y + d->dy) * k, (x + w) * k, (y + h + d->dy) * k, r * k, rl_tp_rgb(fill, fa),
                rl_tp_rgb(stroke, sw > 0 ? 1.0f : 0), sw * k, 1.0f);
}

static void circle(const dc *d, float cx, float cy, float r, uint32_t fill, float fa, uint32_t stroke, float sw)
{
    float k = d->k;
    rl_tp_circle(&g.cv, cx * k, (cy + d->dy) * k, r * k, rl_tp_rgb(fill, fa), rl_tp_rgb(stroke, sw > 0 ? 1.0f : 0),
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
    rl_wu_text(&g.cv, x * k, (cy + d->dy - size * 0.70f) * k, size * 1.40f * k, s, size * k, bold, color);
    return w;
}

/** @brief The mockups' chevron (a "›" of size 56) whose right edge is at x, middle at cy. */
static void chevron(const dc *d, float x, float cy, uint32_t color, bool left)
{
    float k = d->k, w = 13, h = 15, t = 4.5f;
    float tip = left ? x - w : x, base = left ? x : x - w;
    rl_tp_line(&g.cv, base * k, (cy - h + d->dy) * k, tip * k, (cy + d->dy) * k, t * k, rl_tp_rgb(color, 1));
    rl_tp_line(&g.cv, tip * k, (cy + d->dy) * k, base * k, (cy + h + d->dy) * k, t * k, rl_tp_rgb(color, 1));
}

/** @brief A small up or down arrow centered at (cx, cy). */
static void arrow(const dc *d, float cx, float cy, bool up, uint32_t color)
{
    float k = d->k, s = up ? -1 : 1;
    rl_tp_line(&g.cv, cx * k, (cy - 10 * s) * k, cx * k, (cy + 10 * s) * k, 3 * k, rl_tp_rgb(color, 1));
    rl_tp_line(&g.cv, (cx - 7) * k, (cy + 3 * s) * k, cx * k, (cy + 10 * s) * k, 3 * k, rl_tp_rgb(color, 1));
    rl_tp_line(&g.cv, (cx + 7) * k, (cy + 3 * s) * k, cx * k, (cy + 10 * s) * k, 3 * k, rl_tp_rgb(color, 1));
}

static void add_hit(const dc *d, float x, float y, float w, float h, int kind, int index)
{
    if (g.nhits >= HITS_MAX)
        return;
    g.hits[g.nhits++] = (hit){ x * d->k, (y + d->dy) * d->k, (x + w) * d->k, (y + h + d->dy) * d->k, kind, index };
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
    if (!g.icon || !g.iw || !g.ih) {
        rect(d, x, y, side, side, side * 0.18f, d->c->pic, 1, 0, 0);
        return;
    }
    int32_t X0 = (int32_t)(x * k), Y0 = (int32_t)((y + d->dy) * k), S = (int32_t)(side * k);
    float rad = side * 0.18f * k;
    for (int32_t j = 0; j < S; j++) {
        int32_t Y = Y0 + j;
        if (Y < 0 || Y >= (int32_t)g.cv.h)
            continue;
        for (int32_t i = 0; i < S; i++) {
            int32_t X = X0 + i;
            if (X < 0 || X >= (int32_t)g.cv.w)
                continue;
            float cx = (float)i < rad ? rad : (float)i > S - rad ? S - rad : (float)i;
            float cy = (float)j < rad ? rad : (float)j > S - rad ? S - rad : (float)j;
            float dd = hypotf((float)i - cx, (float)j - cy);
            if (dd > rad)
                continue;
            const uint8_t *s = g.icon + ((size_t)((uint32_t)j * g.ih / (uint32_t)S) * g.iw +
                                         (size_t)((uint32_t)i * g.iw / (uint32_t)S)) * 4;
            uint8_t *p = g.cv.px + ((size_t)Y * g.cv.w + (size_t)X) * 4;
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
            bool on = p == g.player;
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
        float hx = g.icon ? x + 240 : x + 44;
        if (g.icon)
            icon(d, x + 40, y + 40, 160);
        text(d, hx, y + 80, g.name, 44, c->text, AL, true);
        if (*g.line)
            text(d, hx, y + 140, g.line, 30, c->sub, AL, false);
        text(d, hx, y + 186, g.icon ? "Name and icon from the game's own data" : "Name from the game's own data", 28,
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
    fill_px(0, 0, (int32_t)g.w, (int32_t)g.h, 0, 0.55f);
    float w = uw < uh ? uw - 80 : (uw < 1500 ? uw - 120 : 1300);
    char tl[LINES_MAX][LINE_LEN], bl[LINES_MAX][LINE_LEN];
    int nt = wrap(g.dlg_title, 44, w - 100, d->k, tl, LINES_MAX), nb = wrap(g.dlg_body, 33, w - 100, d->k, bl, LINES_MAX);
    const char *btns[2];
    int nbtn = 0;
    if (g.dlg_kind == DLG_CAPTURE) {
        btns[nbtn++] = "Cancel";
    } else if (g.host && g.host->restart) {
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
        bool primary = i == nbtn - 1 && g.dlg_kind == DLG_RESTART && nbtn > 1;
        button(d, bx, by, bw, bh, btns[i], primary, i == g.dlg_focus, 34);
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
    float hint_h = g.keyboard ? (one ? 40 : 90) : 0;
    float h = 230 + (float)n * 140 + 40;
    float total = h + (g.keyboard ? 40 + hint_h : 0);
    float need = total + 80;
    if (need * k > (float)g.h) {
        k = (float)g.h / need;
        uw = (float)g.w / k;
        uh = (float)g.h / k;
        one = l1 + 40 + l2 <= uw - 80;
        hint_h = g.keyboard ? (one ? 40 : 90) : 0;
    }
    g.pause_hint_lines = g.keyboard ? (one ? 1 : 2) : 0;
    dc d = { k, 0, P() };
    fill_px(0, 0, (int32_t)g.w, (int32_t)g.h, 0, 0.6f);
    total = h + (g.keyboard ? 40 + hint_h : 0);
    float x = uw / 2 - w / 2, y = uh / 2 - total / 2;
    rect(&d, x, y, w, h, 36, g.dark ? 0x1b1d22 : 0xffffff, 1, 0x555555, 4);
    text(&d, uw / 2, y + 90, "Paused", 52, d.c->text, AC, false);
    for (int i = 0; i < n; i++) {
        float yy = y + 220 + (float)i * 140;
        bool f = i == g.pause_focus;
        rect(&d, x + 80, yy - 55, w - 160, 110, 26, d.c->card2, 1, d.c->acc, f ? 5 : 0);
        text(&d, uw / 2, yy, it[i].label, 40, d.c->text, AC, false);
        if (*it[i].key)
            keycap(&d, x + w - 80 - 30 - tw(it[i].key, 28, true, k) - 28, yy, it[i].key);
        add_hit(&d, x + 80, yy - 55, w - 160, 110, H_PAUSE, i);
    }
    if (g.keyboard) {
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
    fill_px(0, 0, (int32_t)g.w, (int32_t)g.h, c->bg, 1);
    float sw = uw >= 1600 ? 600 : 420;
    float cx = sw + 70, cw = uw - cx - 70, foot = uh - 96;
    int ncols = two_ok && cw >= 2200 ? 2 : 1;
    /* the page's note: when its changes apply */
    float ty = 290;
    bool any_next = false;
    for (int i = 0; i < n; i++)
        for (int p = 0; p < rows[i].npills; p++)
            any_next |= rows[i].pills[p] == PL_NEXT || rows[i].pills[p] == PL_PENDING;
    const char *msg = g.launcher ? "Changes apply when the game starts."
                      : any_next ? "Next start: applies the next time you start the game. Everything else changes right away."
                                 : "Changes apply right away.";
    if (*g.choice_key)
        msg = NULL;
    char ml[LINES_MAX][LINE_LEN];
    int nm = msg ? wrap(msg, 30, cw - 20, k, ml, LINES_MAX) : 0;
    ty += (float)nm * 42 + (nm ? 20 : 0);
    float bottom = layout(rows, n, cx, ty, cw, ncols, k);
    /* keep the focused row in sight */
    float view = foot - 20 - ty;
    if (!g.sidebar && g.focus >= 0 && g.focus < n) {
        const row *r = &rows[g.focus];
        if (r->y + r->h - g.scroll > ty + view)
            g.scroll = r->y + r->h - ty - view;
        if (r->y - g.scroll < ty)
            g.scroll = r->y - ty;
    }
    float most = bottom - ty - view;
    if (g.scroll > most)
        g.scroll = most;
    if (g.scroll < 0)
        g.scroll = 0;
    d.dy = -g.scroll;
    for (int i = 0; i < n; i++)
        if (rows[i].y + rows[i].h - g.scroll > ty - 10 && rows[i].y - g.scroll < foot)
            draw_row(&d, &rows[i], i, !g.sidebar && !g.dialog && i == g.focus);
    /* what lies outside the content is drawn over it */
    d.dy = 0;
    fill_px(0, 0, (int32_t)g.w, (int32_t)((ty - 12) * k), c->bg, 1);
    fill_px(0, (int32_t)(foot * k), (int32_t)g.w, (int32_t)g.h, c->bg, 1);
    fill_px(0, 0, (int32_t)(sw * k), (int32_t)g.h, c->bg, 1);
    if (bottom - g.scroll > foot)
        for (int i = 0; i < 12; i++)
            fill_px((int32_t)((sw + 2) * k), (int32_t)((foot - 120 + (float)i * 10) * k), (int32_t)g.w,
                    (int32_t)((foot - 110 + (float)i * 10) * k), c->bg, (float)(i + 1) / 13.0f);
    /* top bar: the game's icon and name from its own data, and the way back */
    float nx = g.icon ? 160 : 40;
    if (g.icon)
        icon(&d, 40, 30, 90);
    text(&d, nx, 58, g.name, 42, c->text, AL, true);
    text(&d, nx, 104, "Settings", 30, c->sub, AL, false);
    const char *back = g.launcher ? "Start game" : "Back to game";
    float bw = tw(back, 34, true, k) + 80;
    button(&d, uw - 40 - bw, 35, bw, 80, back, true, false, 34);
    add_hit(&d, uw - 40 - bw, 35, bw, 80, H_TOP, 0);
    if (g.keyboard && !g.launcher)
        keycap(&d, uw - 40 - bw - 40 - 60, 75, "F1");
    fill_px(0, (int32_t)(150 * k), (int32_t)g.w, (int32_t)(152 * k), c->line, 1);
    /* the pages */
    const char *names[PAGES_MAX];
    int np = pages(names, PAGES_MAX);
    float room = foot - 10 - 190;
    float step = 128 * (float)np <= room ? 128 : 96 * (float)np <= room ? 96 : room / (float)np, y = 190;
    for (int i = 0; i < np; i++) {
        bool sel = i == g.page;
        float bh = step - 12;
        if (sel)
            rect(&d, 24, y, sw - 48, bh, 24, c->card2, 1, c->acc, g.sidebar && !g.dialog ? 4 : 0);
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
    if (*g.choice_key || *g.sub) {
        chevron(&d, cx + 18, 225, c->text, true);
        text(&d, cx + 44, 225, title, 52, c->text, AL, true);
        add_hit(&d, cx, 190, tw(title, 52, true, k) + 44, 70, H_BACKARROW, 0);
    } else {
        text(&d, cx, 225, title, 52, c->text, AL, true);
    }
    for (int i = 0; i < nm; i++)
        text(&d, cx + 4, 290 + (float)i * 42, ml[i], 30, c->sub, AL, false);
    /* the hints */
    fill_px(0, (int32_t)(foot * k), (int32_t)g.w, (int32_t)((foot + 2) * k), c->line, 1);
    float kbw = 0;
    if (g.keyboard) {
        static const char *const kb0[] = { "updown", "Move", "Enter", "Choose", "Esc", "Back", "Tab", "Pages" };
        static const char *const pad0[] = { "A", "Choose", "B", "Back", "L / R", "Pages" };
        kbw = 40 + tw("Keyboard", 28, true, k) + 20 + 20 + tw("Controller", 28, true, k) + 20;
        for (int i = 0; i < 8; i += 2)
            kbw += (!strcmp(kb0[i], "updown") ? 56 : tw(kb0[i], 28, true, k) + 28) + 12 + tw(kb0[i + 1], 28, false, k) + 40;
        for (int i = 0; i < 6; i += 2)
            kbw += tw(pad0[i], 28, true, k) + 28 + 12 + tw(pad0[i + 1], 28, false, k) + 40;
    }
    if (g.keyboard && kbw > uw) {
        static const char *const kb[] = { "updown", "Move", "Enter", "Choose", "Esc", "Back", "Tab", "Pages" };
        hints(&d, 40, foot + 50, kb, 8);
    } else if (g.keyboard) {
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
    if (g.dialog)
        draw_dialog(&d, uw, uh);
}

/** @brief The settings screen on a portrait phone: a list of pages, then one page at a time. */
static void draw_portrait(float k, float uw, float uh, row *rows, int n, const char *title)
{
    const pal *c = P();
    dc d = { k, 0, c };
    fill_px(0, 0, (int32_t)g.w, (int32_t)g.h, c->bg, 1);
    float top = 70, cy0 = top + 170, foot = uh - 40;
    float bottom = layout(rows, n, 40, cy0, uw - 80, 1, k);
    float view = foot - cy0;
    if (g.focus >= 0 && g.focus < n) {
        const row *r = &rows[g.focus];
        if (r->y + r->h - g.scroll > cy0 + view)
            g.scroll = r->y + r->h - cy0 - view;
        if (r->y - g.scroll < cy0)
            g.scroll = r->y - cy0;
    }
    if (g.scroll > bottom - cy0 - view)
        g.scroll = bottom - cy0 - view;
    if (g.scroll < 0)
        g.scroll = 0;
    d.dy = -g.scroll;
    for (int i = 0; i < n; i++)
        if (rows[i].y + rows[i].h - g.scroll > cy0 - 10 && rows[i].y - g.scroll < uh)
            draw_row(&d, &rows[i], i, !g.dialog && i == g.focus);
    d.dy = 0;
    fill_px(0, 0, (int32_t)g.w, (int32_t)((cy0 - 12) * k), c->bg, 1);
    bool back = !g.home || *g.choice_key || *g.sub;
    if (back) {
        chevron(&d, 44, top + 70, c->text, true);
        add_hit(&d, 0, top, 100, 130, H_BACKARROW, 0);
    }
    text(&d, back ? 100 : 50, top + 70, title, 52, c->text, AL, true);
    fill_px(0, (int32_t)((top + 130) * k), (int32_t)g.w, (int32_t)((top + 132) * k), c->line, 1);
    if (g.dialog)
        draw_dialog(&d, uw, uh);
}

/** @brief The rows of the portrait list of pages. */
static int home_rows(row *rows, int max)
{
    const char *names[PAGES_MAX];
    int np = pages(names, PAGES_MAX), k = 0;
    row *h = &rows[k++];
    memset(h, 0, sizeof *h);
    h->kind = K_HERO;
    h->col = -1;
    for (int i = 0; i < np && k < max; i++) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_PAGE;
        r->col = -1;
        sentence(r->title, sizeof r->title, page_title(names[i]));
        sentence(r->sub, sizeof r->sub, sub_of(names[i]));
    }
    return k;
}

/** @brief Builds the view's rows (lock held). */
static int view_rows(row *rows, char *title, size_t tn, bool *two_ok)
{
    *two_ok = false;
    if (portrait() && g.home && !*g.choice_key && !*g.sub) {
        snprintf(title, tn, "Settings");
        return home_rows(rows, ROWS_MAX);
    }
    return build(rows, ROWS_MAX, title, tn, two_ok);
}

static void remember_focus(row *rows, int n)
{
    g.nrows = n;
    g.nfocus = 0;
    for (int i = 0; i < n && g.nfocus < ROWS_MAX; i++)
        if (focusable(&rows[i]))
            g.focusable[g.nfocus++] = i;
    bool ok = false;
    for (int i = 0; i < g.nfocus; i++)
        ok |= g.focusable[i] == g.focus;
    if (!ok)
        g.focus = g.nfocus ? g.focusable[0] : -1;
}

static void render(void)
{
    static bool warned;
    if (!warned && !rl_wu_has_font()) {
        warned = true;
        rl_log(RL_LOG_WARN, "menu",
               "no shipped font (fonts/0.ttf beside the program): the settings screen draws ASCII only, and game "
               "names in other scripts show as '?'");
    }
    rl_tp_canvas *cv = &g.cv;
    g.nhits = 0;
    float uw, uh, k = unit(&uw, &uh);
    if (g.state == RL_MENU_PAUSE) {
        memset(cv->px, 0, (size_t)cv->w * cv->h * 4);
        draw_pause(k, uw, uh);
    } else {
        static row rows[ROWS_MAX];
        char title[192];
        bool two;
        int n = view_rows(rows, title, sizeof title, &two);
        remember_focus(rows, n);
        if (portrait())
            draw_portrait(k, uw, uh, rows, n, title);
        else
            draw_two_pane(k, uw, uh, rows, n, title, two);
    }
    cv->x0 = cv->y0 = 0;
    cv->x1 = (int32_t)cv->w;
    cv->y1 = (int32_t)cv->h;
}

/* ---- public */

void rl_menu_set_host(const rl_menu_host *h)
{
    pthread_mutex_lock(&g.lock);
    g.host = h;
    pthread_mutex_unlock(&g.lock);
}

void rl_menu_set_extras(const rl_menu_extra *rows, uint32_t count)
{
    pthread_mutex_lock(&g.lock);
    g.extras = rows;
    g.nextras = rows ? count : 0;
    wake();
    after();
}

void rl_menu_set_host_kind(uint32_t host_bit, bool keyboard)
{
    pthread_mutex_lock(&g.lock);
    g.host_bit = host_bit ? host_bit : RL_HOST_DESKTOP;
    g.keyboard = keyboard;
    wake();
    pthread_mutex_unlock(&g.lock);
}

void rl_menu_set_game(const char *name, const char *line, const uint8_t *rgba, uint32_t width, uint32_t height)
{
    pthread_mutex_lock(&g.lock);
    snprintf(g.name, sizeof g.name, "%s", name && *name ? name : "This game");
    snprintf(g.line, sizeof g.line, "%s", line ? line : "");
    free(g.icon);
    g.icon = NULL;
    g.iw = g.ih = 0;
    if (rgba && width && height && (g.icon = malloc((size_t)width * height * 4))) {
        memcpy(g.icon, rgba, (size_t)width * height * 4);
        g.iw = width;
        g.ih = height;
    }
    wake();
    pthread_mutex_unlock(&g.lock);
}

void rl_menu_set_dark(bool dark)
{
    pthread_mutex_lock(&g.lock);
    g.dark = dark;
    wake();
    pthread_mutex_unlock(&g.lock);
}

void rl_menu_view(uint32_t width, uint32_t height, float scale)
{
    pthread_mutex_lock(&g.lock);
    if (width != g.w || height != g.h || scale != g.scale) {
        g.w = width;
        g.h = height;
        g.scale = scale;
        wake();
    }
    pthread_mutex_unlock(&g.lock);
}

void rl_menu_open(int what, bool launcher)
{
    pthread_mutex_lock(&g.lock);
    note_starts();
    if (!*g.name)
        snprintf(g.name, sizeof g.name, "This game");
    g.state = what == RL_MENU_PAUSE ? RL_MENU_PAUSE : RL_MENU_SETTINGS;
    g.launcher = launcher;
    g.from_pause = false;
    g.changed_start = false;
    g.pause_focus = PI_SETTINGS;
    g.focus = 0;
    g.sidebar = false;
    g.home = true;
    g.dialog = g.capture = false;
    g.choice_key[0] = g.sub[0] = 0;
    g.scroll = 0;
    wake();
    after();
}

void rl_menu_close(void)
{
    pthread_mutex_lock(&g.lock);
    close_screen(RL_MENU_NEXT_RESUME);
    after();
}

int rl_menu_state(void)
{
    pthread_mutex_lock(&g.lock);
    int s = g.state;
    pthread_mutex_unlock(&g.lock);
    return s;
}

bool rl_menu_launcher(void)
{
    pthread_mutex_lock(&g.lock);
    bool l = g.state != RL_MENU_CLOSED && g.launcher;
    pthread_mutex_unlock(&g.lock);
    return l;
}

/** @brief The row list of the view now (lock held): rebuilt, as a drawing would. */
static int current_rows(row *rows, bool *two)
{
    char title[192];
    int n = view_rows(rows, title, sizeof title, two);
    remember_focus(rows, n);
    return n;
}

static void back(void)
{
    if (g.dialog) {
        if (g.dlg_kind == DLG_CAPTURE)
            g.capture = false;
        g.dialog = false;
    } else if (*g.choice_key) {
        if (g.choice_all) {
            g.choice_all = false;
        } else {
            g.choice_key[0] = 0;
        }
        g.focus = 0;
        g.scroll = 0;
    } else if (*g.sub) {
        g.sub[0] = 0;
        g.focus = 0;
        g.scroll = 0;
    } else if (portrait() && !g.home) {
        g.home = true;
        g.focus = 0;
        g.scroll = 0;
    } else if (!portrait() && !g.sidebar) {
        g.sidebar = true;
    } else if (g.from_pause) {
        g.state = RL_MENU_PAUSE;
        g.from_pause = false;
        g.pause_focus = 1;
    } else {
        leave_screen();
    }
    wake();
}

static void dialog_choose(int i)
{
    if (g.dlg_kind == DLG_CAPTURE) {
        g.capture = false;
        g.dialog = false;
    } else {
        g.dialog = false;
        bool restart = i == 1 && g.host && g.host->restart;
        if (restart) {
            const rl_menu_host *h = g.host;
            pthread_mutex_unlock(&g.lock);
            h->restart();
            pthread_mutex_lock(&g.lock);
        }
    }
    wake();
}

static void move_focus(int dir)
{
    int at = -1;
    for (int i = 0; i < g.nfocus; i++)
        if (g.focusable[i] == g.focus)
            at = i;
    at += dir;
    if (at < 0)
        at = 0;
    if (at >= g.nfocus)
        at = g.nfocus - 1;
    if (at >= 0)
        g.focus = g.focusable[at];
}

static void change_page(int dir)
{
    const char *names[PAGES_MAX];
    int np = pages(names, PAGES_MAX);
    g.page = (g.page + dir + np) % np;
    g.choice_key[0] = g.sub[0] = 0;
    g.focus = 0;
    g.scroll = 0;
    if (portrait())
        g.home = false;
}

void rl_menu_nav(int nav)
{
    pthread_mutex_lock(&g.lock);
    if (g.state == RL_MENU_PAUSE) {
        pitem it[6];
        int n = pause_items(it);
        if (nav == RL_MENU_UP)
            g.pause_focus = g.pause_focus > 0 ? g.pause_focus - 1 : 0;
        else if (nav == RL_MENU_DOWN)
            g.pause_focus = g.pause_focus < n - 1 ? g.pause_focus + 1 : n - 1;
        else if (nav == RL_MENU_ACCEPT && g.pause_focus < n)
            pause_choose(it[g.pause_focus].id);
        else if (nav == RL_MENU_BACK)
            close_screen(RL_MENU_NEXT_RESUME);
        wake();
    } else if (g.state == RL_MENU_SETTINGS) {
        static row rows[ROWS_MAX];
        bool two;
        int n = current_rows(rows, &two);
        if (g.dialog) {
            int nb = g.dlg_kind == DLG_RESTART && g.host && g.host->restart ? 2 : 1;
            if (nav == RL_MENU_LEFT || nav == RL_MENU_UP)
                g.dlg_focus = 0;
            else if (nav == RL_MENU_RIGHT || nav == RL_MENU_DOWN)
                g.dlg_focus = nb - 1;
            else if (nav == RL_MENU_ACCEPT)
                dialog_choose(g.dlg_focus);
            else if (nav == RL_MENU_BACK)
                back();
            else if (nav == RL_MENU_CLEAR && g.capture) {
                queue(g.capture_key, "", false);
                g.capture = g.dialog = false;
            }
            wake();
        } else if (nav == RL_MENU_BACK) {
            back();
        } else if (nav == RL_MENU_NEXT || nav == RL_MENU_PREV) {
            change_page(nav == RL_MENU_NEXT ? 1 : -1);
            wake();
        } else if (g.sidebar && !portrait()) {
            const char *names[PAGES_MAX];
            int np = pages(names, PAGES_MAX);
            if (nav == RL_MENU_UP && g.page > 0)
                g.page--;
            else if (nav == RL_MENU_DOWN && g.page < np - 1)
                g.page++;
            else if (nav == RL_MENU_RIGHT || nav == RL_MENU_ACCEPT)
                g.sidebar = false;
            g.focus = 0;
            g.scroll = 0;
            g.choice_key[0] = g.sub[0] = 0;
            wake();
        } else {
            const row *r = g.focus >= 0 && g.focus < n ? &rows[g.focus] : NULL;
            if (nav == RL_MENU_UP)
                move_focus(-1);
            else if (nav == RL_MENU_DOWN)
                move_focus(1);
            else if ((nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) && r && r->kind == K_SLIDER)
                slider_step(r->d, nav == RL_MENU_LEFT ? -1 : 1, 0);
            else if ((nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) && r && r->kind == K_TABS) {
                int p = g.player + (nav == RL_MENU_LEFT ? -1 : 1);
                char key[32];
                snprintf(key, sizeof key, "bind.p%d.", p);
                size_t cnt = rl_settings_count();
                for (size_t i = 0; i < cnt; i++) {
                    const rl_setting_def *s = rl_settings_def_at(i);
                    if (s && !strncmp(s->key, key, strlen(key))) {
                        g.player = p;
                        break;
                    }
                }
            } else if (nav == RL_MENU_LEFT && !portrait()) {
                /* the left column, then the pages */
                if (r && two && r->x > rows[0].x + 10) {
                    for (int i = 0; i < g.nfocus; i++) {
                        const row *o = &rows[g.focusable[i]];
                        if (o->x < r->x - 10 && o->y <= r->y + 10)
                            g.focus = g.focusable[i];
                    }
                } else {
                    g.sidebar = true;
                }
            } else if (nav == RL_MENU_RIGHT && r && two) {
                for (int i = 0; i < g.nfocus; i++) {
                    const row *o = &rows[g.focusable[i]];
                    if (o->x > r->x + 10) {
                        g.focus = g.focusable[i];
                        if (o->y + o->h >= r->y)
                            break;
                    }
                }
            } else if (nav == RL_MENU_ACCEPT && r) {
                activate(r, g.focus);
            }
            wake();
        }
    }
    flush();
    after();
}

static int hit_at(float x, float y, int *index)
{
    for (int i = g.nhits - 1; i >= 0; i--)
        if (x >= g.hits[i].x0 && x < g.hits[i].x1 && y >= g.hits[i].y0 && y < g.hits[i].y1) {
            *index = g.hits[i].index;
            return g.hits[i].kind;
        }
    return -1;
}

void rl_menu_pointer(int phase, float x, float y)
{
    pthread_mutex_lock(&g.lock);
    if (g.state == RL_MENU_CLOSED) {
        pthread_mutex_unlock(&g.lock);
        return;
    }
    int index = 0, kind = hit_at(x, y, &index);
    static row rows[ROWS_MAX];
    bool two;
    int n = g.state == RL_MENU_SETTINGS ? current_rows(rows, &two) : 0;
    if (phase == 0) {
        g.down = true;
        g.down_kind = kind;
        g.down_index = index;
    }
    bool slide = g.down && g.down_kind == H_ROW && g.down_index < n && rows[g.down_index].kind == K_SLIDER;
    if (slide && phase <= 2) {
        const row *r = &rows[g.down_index];
        float k = unit(&(float){ 0 }, &(float){ 0 });
        float x0 = (r->x + 44) * k, x1 = (r->x + r->w - 44) * k;
        float f = (x - x0) / (x1 - x0);
        slider_step(r->d, 0, f < 0 ? 0 : f > 1 ? 1 : f);
        g.focus = g.down_index;
        g.sidebar = false;
    } else if (phase == 2 && g.down && kind == g.down_kind && index == g.down_index && kind >= 0) {
        if (g.state == RL_MENU_PAUSE && kind == H_PAUSE) {
            pitem it[6];
            int np = pause_items(it);
            if (index < np)
                pause_choose(it[index].id);
        } else if (kind == H_DLG) {
            dialog_choose(index);
        } else if (kind == H_TOP) {
            leave_screen();
        } else if (kind == H_BACKARROW) {
            back();
        } else if (kind == H_PAGE) {
            g.page = index;
            g.sidebar = false;
            g.focus = 0;
            g.scroll = 0;
            g.choice_key[0] = g.sub[0] = 0;
        } else if (kind == H_TAB) {
            g.player = index;
        } else if (kind == H_ROW && index < n && !g.dialog) {
            g.focus = index;
            g.sidebar = false;
            activate(&rows[index], index);
        }
    }
    if (phase >= 2)
        g.down = false;
    wake();
    flush();
    after();
}

void rl_menu_wheel(float dy)
{
    pthread_mutex_lock(&g.lock);
    if (g.state == RL_MENU_SETTINGS) {
        g.scroll += dy * 120;
        if (g.scroll < 0)
            g.scroll = 0;
        wake();
    }
    after();
}

bool rl_menu_capturing(void)
{
    pthread_mutex_lock(&g.lock);
    bool c = g.state == RL_MENU_SETTINGS && g.capture;
    pthread_mutex_unlock(&g.lock);
    return c;
}

void rl_menu_capture(const char *token)
{
    pthread_mutex_lock(&g.lock);
    if (g.capture && token && *token) {
        const char *cur = rl_setting_binding(g.capture_key);
        char v[512];
        bool have = false;
        const char *s = cur ? cur : "";
        size_t tn = strlen(token);
        for (const char *p = s; *p;) {
            const char *e = strchr(p, ',');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            have |= n == tn && !strncmp(p, token, n);
            p = e ? e + 1 : p + n;
        }
        snprintf(v, sizeof v, "%s%s%s", s, *s && !have ? "," : "", have ? "" : token);
        queue(g.capture_key, v, false);
        g.capture = false;
        g.dialog = false;
        wake();
    }
    flush();
    after();
}

const uint8_t *rl_menu_pixels(uint32_t *width, uint32_t *height, int32_t dirty[4])
{
    pthread_mutex_lock(&g.lock);
    dirty[0] = dirty[1] = dirty[2] = dirty[3] = 0;
    *width = g.w;
    *height = g.h;
    if (g.state == RL_MENU_CLOSED || !g.w || !g.h) {
        pthread_mutex_unlock(&g.lock);
        return NULL;
    }
    if (g.cv.w != g.w || g.cv.h != g.h) {
        /* the presenter may still copy from the last pixels it was given: they live until the next resize */
        free(g.old_px);
        g.old_px = g.cv.px;
        g.cv.px = calloc((size_t)g.w * g.h, 4);
        g.cv.w = g.cv.px ? g.w : 0;
        g.cv.h = g.cv.px ? g.h : 0;
        g.dirty = true;
    }
    if (!g.cv.px) {
        pthread_mutex_unlock(&g.lock);
        return NULL;
    }
    if (g.dirty) {
        render();
        g.dirty = false;
        dirty[2] = (int32_t)g.w;
        dirty[3] = (int32_t)g.h;
    }
    const uint8_t *px = g.cv.px;
    pthread_mutex_unlock(&g.lock);
    return px;
}

bool rl_menu_hold(uint32_t ms)
{
    pthread_mutex_lock(&g.lock);
    if (g.state != RL_MENU_CLOSED && !g.dirty) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        uint64_t ns = (uint64_t)t.tv_nsec + (uint64_t)ms * 1000000ull;
        t.tv_sec += (time_t)(ns / 1000000000ull);
        t.tv_nsec = (long)(ns % 1000000000ull);
        pthread_cond_timedwait(&g.cond, &g.lock, &t);
    }
    bool open = g.state != RL_MENU_CLOSED;
    pthread_mutex_unlock(&g.lock);
    return open;
}

bool rl_menu_show_page(const char *title)
{
    pthread_mutex_lock(&g.lock);
    const char *names[PAGES_MAX];
    int np = pages(names, PAGES_MAX), at = -1;
    for (int i = 0; i < np; i++)
        if (!strcmp(page_title(names[i]), title) || !strcmp(names[i], title))
            at = i;
    if (at >= 0) {
        g.state = RL_MENU_SETTINGS;
        g.page = at;
        g.home = false;
        g.sidebar = false;
        g.focus = 0;
        g.scroll = 0;
        g.choice_key[0] = g.sub[0] = 0;
        g.dialog = false;
        wake();
    }
    after();
    return at >= 0;
}

bool rl_menu_toggle_console_mode(void)
{
    if (!rl_settings_def("system.console_mode"))
        return false;
    bool docked = rl_setting_enum("system.console_mode") == 1;
    rl_settings_save("system.console_mode", docked ? "handheld" : "docked");
    pthread_mutex_lock(&g.lock);
    wake();
    after();
    return true;
}

uint32_t rl_menu_test_rows(char *title, size_t title_size, char (*out)[128], uint32_t max)
{
    pthread_mutex_lock(&g.lock);
    uint32_t k = 0;
    if (g.state == RL_MENU_PAUSE) {
        pitem it[6];
        int n = pause_items(it);
        snprintf(title, title_size, "Paused");
        for (int i = 0; i < n && k < max; i++)
            snprintf(out[k++], 128, "%s", it[i].label);
    } else if (g.state == RL_MENU_SETTINGS) {
        static row rows[ROWS_MAX];
        bool two;
        int n = view_rows(rows, title, title_size, &two);
        remember_focus(rows, n);
        for (int i = 0; i < n && k < max; i++)
            snprintf(out[k++], 128, "%s", rows[i].title);
    } else {
        snprintf(title, title_size, "%s", "");
    }
    pthread_mutex_unlock(&g.lock);
    return k;
}

int rl_menu_test_next_start(const char *title)
{
    pthread_mutex_lock(&g.lock);
    static row rows[ROWS_MAX];
    char t[192];
    bool two;
    int n = g.state == RL_MENU_SETTINGS ? view_rows(rows, t, sizeof t, &two) : 0, r = -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(rows[i].title, title))
            for (int p = 0; p < rows[i].npills; p++)
                if (rows[i].pills[p] == PL_NEXT || rows[i].pills[p] == PL_PENDING)
                    r = rows[i].pills[p] == PL_PENDING;
    pthread_mutex_unlock(&g.lock);
    return r;
}

static rl_menu_window_shot_fn g_window_shot;

void rl_menu_set_window_shot(rl_menu_window_shot_fn fn) { __atomic_store_n(&g_window_shot, fn, __ATOMIC_RELEASE); }

bool rl_menu_window_shot(const char *path, uint32_t timeout_ms)
{
    rl_menu_window_shot_fn fn = __atomic_load_n(&g_window_shot, __ATOMIC_ACQUIRE);
    return fn && fn(path, timeout_ms);
}

int rl_menu_test_pause_hint_lines(void)
{
    uint32_t w, h;
    int32_t d[4];
    rl_menu_pixels(&w, &h, d);
    pthread_mutex_lock(&g.lock);
    int lines = g.state == RL_MENU_PAUSE ? g.pause_hint_lines : -1;
    pthread_mutex_unlock(&g.lock);
    return lines;
}

int rl_menu_test_values_at_right(void)
{
    pthread_mutex_lock(&g.lock);
    static row rows[ROWS_MAX];
    char t[192];
    bool two;
    int n = g.state == RL_MENU_SETTINGS ? view_rows(rows, t, sizeof t, &two) : 0, at_right = 0;
    for (int i = 0; i < n; i++)
        at_right += rows[i].kind != K_SLIDER && rows[i].value[0];
    pthread_mutex_unlock(&g.lock);
    return at_right;
}

int rl_menu_test_focus(void)
{
    pthread_mutex_lock(&g.lock);
    int f = g.state == RL_MENU_PAUSE ? g.pause_focus : g.sidebar ? -1 : g.focus;
    pthread_mutex_unlock(&g.lock);
    return f;
}

void rl_menu_reset(void)
{
    pthread_mutex_lock(&g.lock);
    free(g.cv.px);
    free(g.old_px);
    g.old_px = NULL;
    free(g.icon);
    memset(&g.cv, 0, sizeof g.cv);
    g.icon = NULL;
    g.iw = g.ih = 0;
    g.host = NULL;
    g.extras = NULL;
    g.nextras = 0;
    g.host_bit = RL_HOST_DESKTOP;
    g.keyboard = true;
    g.dark = true;
    g.name[0] = g.line[0] = 0;
    g.w = g.h = 0;
    g.scale = 0;
    g.state = RL_MENU_CLOSED;
    g.launcher = g.from_pause = g.changed_start = false;
    g.page = 0;
    g.home = true;
    g.sidebar = false;
    g.focus = 0;
    g.sub[0] = g.choice_key[0] = 0;
    g.player = 1;
    g.capture = g.dialog = false;
    g.scroll = 0;
    g.ntodo = 0;
    g.nhits = 0;
    g.dirty = false;
    g_nstarts = 0;
    pthread_mutex_unlock(&g.lock);
}
