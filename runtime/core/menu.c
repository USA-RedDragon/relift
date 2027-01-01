/**
 * @file menu.c
 * @brief The pause sheet and the settings screen every guest and host shares (menu.h): the model built from the
 * settings registry on every drawing, and keyboard, controller, mouse and touch navigation. A presenter
 * (menu_int.h) draws it: by default the approved mockups (menu_draw.c).
 */
#include <relift/appinfo.h>
#include <relift/frame.h>
#include <relift/framegen.h>
#include "framegen.h"
#include "vendorup.h"
#include <relift/audio.h>
#include <relift/menu.h>
#include <relift/post.h>
#include <relift/hwprofile.h>
#include <relift/upscale.h>
#include <relift/padart.h>
#include <relift/padview.h>
#include <relift/ports.h>
#include <relift/input.h>
#include <relift/settings.h>
#include "metalfx.h"
#include <relift/upscale.h>
#include <relift/window.h>

#include "core.h"
#include "menu_int.h"
#include "menu_input.h"
#include <relift/textentry.h>
#include "png.h"
#include "present.h"
#if RL_HAVE_SCREENFX
#include <rlsfx.h>
#endif

#define SCREENFX_PRESET "picture.screen_shader"
#define SCREENFX_STRENGTH "picture.screen_shader_strength"
#include "gpucaps.h"
#include "warmup_int.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef rl_menu_row row;
typedef rl_menu_pending pending;
typedef rl_menu_pitem pitem;

/* ---- model */

static rl_menu_model g = { .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER,
        .host_bit = RL_HOST_DESKTOP, .caps = RL_CAP_ALL, .keyboard = true, .dark = true, .player = 1,
        .page = 0, .home = true, .notice_page = -1, .notice_link = -1 };

/** @brief What draws the menu. */
static const rl_menu_presenter *pr = &rl_menu_default_presenter;

static uint64_t screen_open_ns, screen_total_ns;

static void set_screen(int state)
{
    if (g.state == RL_MENU_CLOSED && state != RL_MENU_CLOSED)
        screen_open_ns = rl_clock_ns();
    else if (g.state != RL_MENU_CLOSED && state == RL_MENU_CLOSED)
        screen_total_ns += rl_clock_ns() - screen_open_ns;
    g.state = state;
}

uint64_t rl_menu_game_clock_ns(void)
{
    pthread_mutex_lock(&g.lock);
    uint64_t now = g.state == RL_MENU_CLOSED ? rl_clock_ns() : screen_open_ns;
    uint64_t active = now - screen_total_ns;
    pthread_mutex_unlock(&g.lock);
    return active;
}

static bool portrait(void) { return pr->portrait(&g); }

static void wake(void);
static void after(void);

/** @brief The choice setting the presenter steps in place on row r (a spinner), or NULL. */
static const rl_setting_def *spun(const row *r)
{
    const rl_setting_def *d = pr->spins ? pr->spins(&g, r) : NULL;
    return d && ((d->type == RL_SETTING_ENUM && d->nchoices) || d->type == RL_SETTING_BOOL) ? d : NULL;
}

void rl_menu_set_presenter(const rl_menu_presenter *p)
{
    pthread_mutex_lock(&g.lock);
    pr->reset();
    pr = p ? p : &rl_menu_default_presenter;
    wake();
    after();
}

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

/** @brief The key of the sound device setting, a choice of the audio backend's outputs. */
#define OUTPUT_KEY "audio.output"

static bool shown_here(const rl_setting_def *d)
{
    char names[2][128];
    if (d && !strcmp(d->key, CARD_KEY) && rl_gpu_names(names, 2) < 2)
        return false;
    return d && (!d->hosts || (d->hosts & g.host_bit)) && (d->needs & ~g.caps) == 0 && (!d->guests || !*d->guests || guest_in(d->guests));
}

/** @brief The pages of the sidebar in the mockups' order; others the schema names come before Advanced. */
static const char *const k_order[] = { "Graphics", "Picture", "Screens", "Sound", "Controls", "Network", "Storage" };
/** @brief Pages a row of another page opens, not in the sidebar. */
static const char *parent_of(const char *page)
{
    return page && !strcmp(page, "On-screen controller") ? "Controls" : NULL;
}

static int page_rows(const char *page, row *rows, int max);

/** @brief A page's line in the list of pages: the labels of its first rows, from what this game shows there. */
static const char *sub_of(const char *page)
{
    static char out[160];
    static const struct {
        const char *p, *s;
    } fixed[] = { { "Graphics", "Upscaling, anti-aliasing" }, { "Picture", "Color, FPS counter" },
                  { "Sound", "Volume, audio output" }, { "Network", "Local play" }, { "Storage", "Save data" },
                  { "Controls", "Keys and controllers" }, { "About", "Version, build details" },
                  { "Licenses", "Third-party notices" },
                  { "Advanced", "For troubleshooting" } };
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        if (!strcmp(fixed[i].p, page))
            return fixed[i].s;
    static row rows[64];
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
    if ((g.launcher && d->game_only) || !shown_here(d) || d->audience == RL_AUDIENCE_DEBUG)
        return NULL;
    if (d->audience == RL_AUDIENCE_ADVANCED)
        return "Advanced";
    if (!strncmp(d->key, "bind.", 5))
        return strncmp(d->key, "bind.touchpad.", 14) ? "Controls" : NULL;
    return d->page && *d->page ? d->page : NULL;
}

/** @brief True when an action row opens page p (its def_str names it): the page is no tab of its own. */
static bool opened_by_action(const char *p)
{
    size_t n = rl_settings_count();
    for (size_t i = 0; i < n; i++) {
        const rl_setting_def *d = rl_settings_def_at(i);
        if (d && d->type == RL_SETTING_ACTION && d->def_str && !strcmp(d->def_str, p))
            return true;
    }
    return false;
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
        if (p && ns < 64 && !has_page(seen, ns, p) && !opened_by_action(p))
            seen[ns++] = p;
    }
    for (uint32_t i = 0; i < g.nextras; i++) {
        const char *p = g.extras[i].page;
        if (p && ns < 64 && !has_page(seen, ns, p))
            seen[ns++] = p;
    }
    const char *ordered[PAGES_MAX];
    bool advanced = has_page(seen, ns, "Advanced");
    /* Built-in trailing pages remain reachable even if a mod registers many pages. */
    int room = PAGES_MAX - 2 - advanced, k = 0;
    for (size_t i = 0; i < sizeof k_order / sizeof k_order[0] && k < room; i++)
        if (has_page(seen, ns, k_order[i]))
            ordered[k++] = k_order[i];
    for (int i = 0; i < ns && k < room; i++) {
        bool fixed = false;
        for (size_t j = 0; j < sizeof k_order / sizeof k_order[0]; j++)
            fixed |= !strcmp(seen[i], k_order[j]);
        if (!fixed && strcmp(seen[i], "Advanced") && strcmp(seen[i], "About") && strcmp(seen[i], "Licenses") &&
            !parent_of(seen[i]))
            ordered[k++] = seen[i];
    }
    if (advanced)
        ordered[k++] = "Advanced";
    ordered[k++] = "About";
    g.notice_page = k;
    ordered[k++] = "Licenses";
    int nshow = k < max ? k : max;
    for (int i = 0; i < nshow; i++)
        names[i] = ordered[i];
    return nshow;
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

static bool in_frame_stage(void)
{
    rl_scene_upscale scene;
    return rl_upscale_window_off() || rl_upscale_has_network() || rl_scene_upscale_asked(&scene);
}

/** @brief Keep every radio visible. A saved value can outlive its GPU or library. */
const char *rl_menu_choice_unavailable(const rl_setting_def *d, uint32_t i, char *why, size_t size)
{
    if (!d || i >= d->nchoices)
        return "unknown choice";
    if (!strcmp(d->key, "video.frame_generation_method")) {
        const char *method = d->choices[i];
#ifndef RL_HAS_FSR3_FG
        if (!strcmp(method, "fsr3"))
            return "FidelityFX interpolation is not built in";
#endif
        if (!strcmp(method, "fsr4"))
            return rl_vendor_ready(RL_VENDOR_FSR4FG, 0, why, size) ? NULL : why;
        if (!strcmp(method, "dlssg"))
            return rl_vendor_ready(RL_VENDOR_DLSSGFG, 0, why, size) ? NULL : why;
        if (!strcmp(method, "adreno")) {
#ifdef RL_HAS_ADRENO_FG
            return rl_adreno_fg_available(why, size) ? NULL : why;
#else
            return "requires Adreno frame extrapolation on Android";
#endif
        }
        return NULL;
    }
#ifndef RL_HAS_HDR10
    if (!strcmp(d->key, "picture.hdr") && i)
        return "HDR10 output is not built in";
#endif
#ifndef RL_HAS_ANISOTROPY
    if (!strcmp(d->key, "video.anisotropy") && i)
        return "this renderer has no filtering override";
#endif
#ifndef RL_HAS_DLSS_J
    if (!strcmp(d->key, "picture.dlss_model") && !strcmp(d->choices[i], "j"))
        return "DLSS preset J is not built in";
#endif
#ifdef __wasm__
    if (!strcmp(d->key, "picture.sharpening") && i)
        return "window sharpening is not built in";
#endif
    bool aa = !strcmp(d->key, "picture.aa");
    if (aa && i >= RL_POST_AA_SSAA15 && i <= RL_POST_AA_SSAA4)
        return rl_post_ssaa_supported() ? NULL : "this renderer cannot supersample geometry";
    if (aa && i >= RL_POST_AA_MSAA2X && i <= RL_POST_AA_MSAA8X)
        return rl_post_msaa_supported(2u << (i - RL_POST_AA_MSAA2X)) ? NULL : "unsupported sample count for this renderer";
    if (!aa && strcmp(d->key, "picture.upscaler"))
        return NULL;
    uint32_t stage = aa ? rl_upscale_native_aa(i) : i;
    if (!rl_upscale_built(stage))
        return "this build does not include that backend";
#ifdef RL_HAS_METALFX
    if (stage == RL_UPSCALE_METALFX_SPATIAL || stage == RL_UPSCALE_METALFX_TEMPORAL)
        if (!rl_metalfx_available(stage == RL_UPSCALE_METALFX_TEMPORAL, why, size))
            return why;
#endif
    if (stage == RL_UPSCALE_DLSS) {
        rl_hw hw;
        if (!rl_hwprofile_get(&hw))
            return "GPU not detected yet";
        if (hw.vendor_id != RL_HW_NVIDIA || !hw.matrix)
            return "requires an NVIDIA RTX GPU";
        if (!hw.dlss_ready)
            return "install the DLSS library beside the program";
    }
    if (stage == RL_UPSCALE_XESS || stage == RL_UPSCALE_FSR4) {
#ifdef RL_UPSCALE_VENDOR_STATUS
        if (!rl_upscale_available(stage, why, size))
            return why;
#else
        (void)why;
        (void)size;
        return stage == RL_UPSCALE_XESS ? "this build has no XeSS dispatch" : "this build has no FSR 4 dispatch";
#endif
    }
    if (rl_upscale_temporal(stage) && !in_frame_stage())
        return "needs in-frame depth and motion from the game";
    if (stage == RL_UPSCALE_NIS && !in_frame_stage() && rl_setting_int("picture.upscale_scale") > 2)
        return "NIS supports up to 2x scaling";
    return NULL;
}

/** @brief A method from the hardware profile is not a choice the player saved. */
static bool profile_upscaler(const rl_setting_def *d)
{
    return !strcmp(d->key, "picture.upscaler") && rl_settings_origin(d->key) == RL_SETTING_FROM_PROFILE;
}

/** @brief Prefer the actual recorded stage over the GPU policy; never change the saved Auto value. */
void rl_menu_choice_title(const rl_setting_def *d, uint32_t i, char *out, size_t size)
{
    const char *name = choice_word(d, i);
    if (!strcmp(d->key, "video.frame_generation") && i == RL_FG_AUTO) {
        uint32_t multiplier = rl_fg_auto_multiplier();
        if (multiplier)
            snprintf(out, size, "Auto (%ux)", multiplier);
        else
            snprintf(out, size, "Auto (match screen)");
        return;
    }
    if (!strcmp(d->key, "picture.filter") && i == RL_POST_FILTER_DEFAULT) {
        int filter = rl_post_auto_filter();
        const char *sample = filter == RL_POST_SAMPLE_NEAREST ? "nearest neighbor" :
                             filter == RL_POST_SAMPLE_SHARP ? "sharp bilinear" :
                             filter == RL_POST_SAMPLE_LINEAR ? "bilinear" : "fit screen";
        snprintf(out, size, "Auto (%s)", sample);
        return;
    }
    if (!strcmp(d->key, "video.frame_generation_method") && !i) {
        const char *method = "Off";
        if (rl_setting_enum("video.frame_generation")) {
#ifdef RL_HAS_FG_METHOD_STATUS
            uint32_t actual = rl_fg_effective_method();
            method = actual && actual < d->nchoices ? choice_word(d, actual) : "waiting for a frame";
#elif defined(RL_HAS_FSR3_FG)
            method = "FSR 3 Frame Generation";
#else
            method = "relift";
#endif
        }
        snprintf(out, size, "Auto (%s)", method);
        return;
    }
    if (strcmp(d->key, "picture.upscaler")) {
        snprintf(out, size, "%s", name);
        return;
    }
    bool inside = in_frame_stage();
    uint32_t aa = rl_setting_enum("picture.aa");
    const rl_setting_def *modes = rl_settings_def("picture.aa");
    if (inside && modes && rl_upscale_native_aa(aa) != RL_UPSCALE_OFF &&
        (i == RL_UPSCALE_AUTO || i == rl_setting_enum(d->key))) {
        snprintf(out, size, "%s (using %s)", i == RL_UPSCALE_AUTO ? "Auto" : name, choice_word(modes, aa));
        return;
    }
    if (i != RL_UPSCALE_AUTO) {
        uint32_t recorded = i;
        if (i == rl_setting_enum(d->key)) {
            if (!inside)
                recorded = rl_upscale_spatial(i);
#ifdef RL_UPSCALE_VENDOR_STATUS
            else if (i != RL_UPSCALE_GAME && rl_upscale_effective() != RL_UPSCALE_AUTO)
                recorded = rl_upscale_effective();
#endif
        }
        if (recorded != i)
            snprintf(out, size, "%s (using %s)", name, choice_word(d, recorded));
        else
            snprintf(out, size, "%s", name);
        return;
    }
    if (!inside) {
        snprintf(out, size, "Auto (Off in window)");
        return;
    }
    bool profile = profile_upscaler(d);
    uint32_t actual = profile ? rl_setting_enum(d->key) : rl_upscale_auto_stage();
#ifdef RL_UPSCALE_VENDOR_STATUS
    if ((profile || rl_setting_enum(d->key) == RL_UPSCALE_AUTO) && actual != RL_UPSCALE_GAME &&
        rl_upscale_effective() != RL_UPSCALE_AUTO)
        actual = rl_upscale_effective();
#endif
    if (actual == RL_UPSCALE_AUTO) {
        rl_hw hw;
        const char *why;
        if (rl_hwprofile_get(&hw))
            actual = rl_upscale_pick(hw.shared_memory ? RLVK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU :
                                                        RLVK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
                                     hw.vendor_id, hw.dlss_ready, &why);
    }
    if (actual == RL_UPSCALE_AUTO)
        snprintf(out, size, "Auto (waiting for GPU)");
    else
        snprintf(out, size, "Auto (%s on this GPU)", rl_settings_upscale_caption(actual));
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

static bool msaa_choice(const rl_setting_def *d, const char *value)
{
    if (strcmp(d->key, "picture.aa"))
        return false;
    int i = choice_index(d, value);
    return i >= RL_POST_AA_MSAA2X && i <= RL_POST_AA_MSAA8X;
}

static bool msaa_start(const rl_setting_def *d, const char *now)
{
    if (msaa_choice(d, now))
        return true;
    for (int i = 0; i < g_nstarts; i++)
        if (g_starts[i].d == d)
            return msaa_choice(d, g_starts[i].v);
    return false;
}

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
        if (d && (d->apply == RL_APPLY_START || !strcmp(d->key, "picture.aa")))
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

static bool confirm_action(const char *key) { return !strcmp(key, "app.restart") || !strcmp(key, "app.quit"); }

static void sentence(char *out, size_t n, const char *s)
{
    snprintf(out, n, "%s", s ? s : "");
}

/** @brief A point-in-time list of audio output capabilities for one menu query. */
typedef struct output_caps {
    uint32_t count;
    char names[CHOICES_MAX][128];
} output_caps;

static uint32_t rl_audio_outputs(char (*names)[128], uint32_t max)
{
    const rl_audio_backend *b = rl_audio_backend_current();
    return b && b->outputs ? b->outputs(names, max) : 0;
}

static output_caps output_capabilities(uint32_t max)
{
    output_caps caps = { 0 };
    caps.count = rl_audio_outputs(caps.names, max < CHOICES_MAX ? max : CHOICES_MAX);
    return caps;
}

/** @brief The host's values for a string setting, with their words. */
static uint32_t host_choices(const char *key, char (*v)[128], char (*l)[128], uint32_t max)
{
    uint32_t n = g.host && g.host->choices ? g.host->choices(key, v, l, max) : 0;
    if (!n && !strcmp(key, OUTPUT_KEY) && max >= 2) {
        /* the sound devices: the system's default (empty), then each output the audio backend names */
        snprintf(v[0], 128, "%s", "");
        snprintf(l[0], 128, "%s", "System default");
        const output_caps caps = output_capabilities(max - 1);
        n = 1 + caps.count;
        for (uint32_t i = 1; i < n; i++) {
            snprintf(v[i], 128, "%s", caps.names[i - 1]);
            snprintf(l[i], 128, "%s", v[i]);
        }
        return n;
    }
    if (n || strcmp(key, CARD_KEY) || max < 2)
        return n;
    /* the graphics cards: Automatic (the first that can present), then each device by name */
    snprintf(v[0], 128, "%s", "");
    snprintf(l[0], 128, "%s", "Automatic");
    n = 1 + rl_gpu_names(v + 1, max - 1);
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
#if RL_HAVE_SCREENFX
    if (!strcmp(key, SCREENFX_PRESET) && max && rl_present_screenfx_available()) {
        v[0][0] = 0;
        snprintf(l[0], 128, "Off");
        uint32_t n = rlsfx_look_count();
        if (n >= max)
            n = max - 1;
        for (uint32_t i = 0; i < n; i++) {
            snprintf(v[i + 1], 128, "relift:%s", rlsfx_look_name(i));
            snprintf(l[i + 1], 128, "%s", rlsfx_look_label(i));
        }
        return n + 1;
    }
#endif
    if (strcmp(key, RENDER_KEY))
        return 0;
    rl_render_size sizes[CHOICES_MAX];
    size_t n = rl_render_sizes(sizes, max < CHOICES_MAX ? max : CHOICES_MAX);
    for (size_t i = 0; i < n; i++) {
        snprintf(v[i], 128, "%u", sizes[i].console ? 0u : sizes[i].lines);
        snprintf(l[i], 128, "%s", sizes[i].label ? sizes[i].label : "");
    }
    if (n && n < max && n < CHOICES_MAX) {
        snprintf(v[n], 128, "%d", RL_RENDER_MATCH_WINDOW);
        snprintf(l[n], 128, "Match window");
        n++;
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

/** @brief Whether the condition `key=value` or `key!=value` of length n holds now. */
static bool condition_holds(const char *cond, size_t n)
{
    const char *eq = memchr(cond, '=', n);
    if (!eq)
        return false;
    bool not = eq > cond && eq[-1] == '!';
    char key[160], v[256], want[256];
    snprintf(key, sizeof key, "%.*s", (int)(eq - cond - (not ? 1 : 0)), cond);
    snprintf(want, sizeof want, "%.*s", (int)(cond + n - eq - 1), eq + 1);
    if (!rl_settings_def(key))
        return false;
    rl_setting_text(key, RL_SOURCE_ENV, v, sizeof v);
    return not ? strcmp(v, want) != 0 : !strcmp(v, want);
}

/** @brief Whether d's shown_when (`key=value`) holds now; true without one. */
static bool shown_when_holds(const rl_setting_def *d)
{
    if (!d->shown_when || !strchr(d->shown_when, '='))
        return true;
    return condition_holds(d->shown_when, strlen(d->shown_when));
}

/** @brief d's locked note while a locked_when condition holds (the note of the first one that does; "" with no note),
 * NULL when d is not locked. */
static const char *locked_note_of(const rl_setting_def *d, char *out, size_t cap)
{
    if (d && !strcmp(d->key, "picture.taa_sharpness")) {
        uint32_t up = rl_setting_enum("picture.upscaler");
        if (up == RL_UPSCALE_AUTO)
            up = rl_upscale_auto_stage();
        if (up != RL_UPSCALE_TAA && rl_upscale_native_aa(rl_setting_enum("picture.aa")) != RL_UPSCALE_TAA)
            return "Choose relift TAA under Upscaling to turn on sharpening.";
    }
    if (d && !strcmp(d->key, "picture.upscale_scale")) {
        uint32_t up = rl_setting_enum("picture.upscaler");
        if (in_frame_stage())
            return "This game scales the scene before drawing its menus.";
        if (up <= RL_UPSCALE_OFF || rl_upscale_temporal(up))
            return "Choose a single-image upscaler first.";
    }
    if (!d || !d->locked_when || !*d->locked_when)
        return NULL;
    const char *c = d->locked_when, *n = d->locked_note ? d->locked_note : "";
    for (;;) {
        const char *ce = strchr(c, ';'), *ne = strchr(n, ';');
        size_t cl = ce ? (size_t)(ce - c) : strlen(c), nl = ne ? (size_t)(ne - n) : strlen(n);
        if (condition_holds(c, cl)) {
            snprintf(out, cap, "%.*s", (int)nl, n);
            return out;
        }
        if (!ce)
            return NULL;
        c = ce + 1;
        n = ne ? ne + 1 : n + strlen(n);
    }
}

/** @brief The text of number x as d's number_format asks: digits after the point as the format has zeros, then its
 * unit; "%g" without a format. */
static void number_text(const rl_setting_def *d, double x, char *out, size_t cap)
{
    const char *f = d->number_format;
    if (!f || !*f) {
        snprintf(out, cap, "%g", x);
        return;
    }
    const char *dot = strchr(f, '.');
    int decimals = 0;
    const char *end = dot ? dot + 1 : f;
    while (dot && *end == '0')
        decimals++, end++;
    while (!dot && *end == '0')
        end++;
    snprintf(out, cap, "%.*f%s", decimals, x, end);
}

/** @brief The same list drives the summary, radio rows and direction shortcuts without rewriting saved values. */
typedef struct {
    char id[CHOICES_MAX][128], label[CHOICES_MAX][128];
    uint32_t count;
} picker;

static bool focused_screen_fit(void)
{
    return g.preview && !g.launcher && !strcmp(g.sub, "Graphics");
}

static bool preview_choice(const char *key)
{
    return g.preview && (!strcmp(g.preview->choice, key) || (focused_screen_fit() && !strcmp(key, "picture.filter")));
}

static void choices(const rl_setting_def *d, picker *p)
{
    if (d->type == RL_SETTING_ENUM) {
        p->count = d->nchoices < CHOICES_MAX ? d->nchoices : CHOICES_MAX;
        for (uint32_t i = 0; i < p->count; i++) {
            uint32_t choice = rl_settings_choice_at(d->key, i);
            sentence(p->id[i], sizeof p->id[i], d->choices[choice]);
            if (focused_screen_fit() && !strcmp(d->key, "picture.filter") && d->choice_labels)
                sentence(p->label[i], sizeof p->label[i], d->choice_labels[choice]);
            else
                rl_menu_choice_title(d, choice, p->label[i], sizeof p->label[i]);
        }
    } else if ((p->count = runtime_choices(d->key, p->id, p->label, CHOICES_MAX))) {
        return;
    } else if (d->type == RL_SETTING_BOOL && (g.graphics || (g.preview && !strcmp(d->key, g.preview->choice)))) {
        p->count = 2;
        for (uint32_t i = 0; i < 2; i++) {
            bool on = g.graphics ? i != 0 : i == 0;
            sentence(p->id[i], 128, on ? "true" : "false");
            sentence(p->label[i], 128, on ? "On" : "Off");
        }
    } else if (g.graphics && (d->type == RL_SETTING_INT || d->type == RL_SETTING_FLOAT)) {
        bool integer = d->type == RL_SETTING_INT;
        double lo = integer ? (double)d->min_int : d->min_float;
        double hi = integer ? (double)d->max_int : d->max_float;
        double step = integer ? (double)d->step_int : d->step_float;
        if (step <= 0)
            step = integer ? fmax(1, ceil((hi - lo) / 20)) : (hi - lo) / 20;
        if (step <= 0 || (hi - lo) / step >= CHOICES_MAX)
            return;
        p->count = (uint32_t)floor((hi - lo) / step + 1e-6) + 1;
        for (uint32_t i = 0; i < p->count; i++) {
            double x = lo + i * step;
            snprintf(p->id[i], 128, "%g", x);
            if (!integer && lo == 0 && hi == 1)
                snprintf(p->label[i], 128, "%d%%", (int)lround(100 * x));
            else if (integer && lo == 0 && hi == 100)
                snprintf(p->label[i], 128, "%d%%", (int)x);
            else
                number_text(d, x, p->label[i], 128);
        }
    } else {
        p->count = host_choices(d->key, p->id, p->label, CHOICES_MAX);
    }
}

static int picked_index(const rl_setting_def *d, const picker *p, const char *value)
{
    if (!strcmp(d->key, RENDER_KEY))
        return runtime_choice_index(p->id, p->count, value);
    for (uint32_t i = 0; i < p->count; i++)
        if (!strcmp(p->id[i], value) || (d->type == RL_SETTING_FLOAT && fabs(atof(p->id[i]) - atof(value)) < 1e-6))
            return (int)i;
    return -1;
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
    if (g.graphics && d->page && !strcmp(d->page, "Graphics") && !d->slider_min_label && !d->slider_max_label &&
        (d->type == RL_SETTING_BOOL || d->type == RL_SETTING_INT || d->type == RL_SETTING_FLOAT)) {
        picker p;
        choices(d, &p);
        if (p.count) {
            int i = picked_index(d, &p, v);
            r->kind = K_STRCHOICE;
            sentence(r->sub, sizeof r->sub, i >= 0 ? p.label[i] : v);
            sentence(r->sub2, sizeof r->sub2, d->help);
            goto badges;
        }
    }
    char rv[CHOICES_MAX][128], rl[CHOICES_MAX][128];
    uint32_t rn = runtime_choices(d->key, rv, rl, CHOICES_MAX);
    if (rn) {
        r->kind = K_STRCHOICE;
        int i = -1;
        if (!strcmp(d->key, RENDER_KEY))
            i = runtime_choice_index((const char(*)[128])rv, rn, v);
        else
            for (uint32_t j = 0; j < rn; j++)
                if (!strcmp(rv[j], v))
                    i = (int)j;
        sentence(r->sub, sizeof r->sub, i >= 0 ? rl[i] : "Custom preset");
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
        if (i < 0) {
            sentence(r->sub, sizeof r->sub, v);
            break;
        }
        if (profile_upscaler(d))
            i = RL_UPSCALE_AUTO;
        const char *notice = !g.launcher && !strcmp(d->key, "picture.upscaler")
                                 ? rl_upscale_fallback_notice((uint32_t)i)
                                 : NULL;
        if (notice)
            sentence(r->sub, sizeof r->sub, notice);
        else
            rl_menu_choice_title(d, (uint32_t)i, r->sub, sizeof r->sub);
        char why[256];
        const char *reason = rl_menu_choice_unavailable(d, (uint32_t)i, why, sizeof why);
        if (reason)
            snprintf(r->sub2, sizeof r->sub2, "Unavailable: %s", reason);
        else if (g.graphics && !d->game_only && d->choice_help && d->choice_help[i])
            sentence(r->sub2, sizeof r->sub2, d->choice_help[i]);
        else
            sentence(r->sub2, sizeof r->sub2, d->help);
        break;
    }
    case RL_SETTING_ACTION:
        /* a button: choosing it presses it */
        r->kind = K_EXTRA;
        sentence(r->id, sizeof r->id, d->key);
        if (!strcmp(d->key, "input.measure_dead_zones")) {
            char st[96];
            rl_input_measure_status(st, sizeof st);
            sentence(r->sub, sizeof r->sub, st);
        } else {
            sentence(r->sub, sizeof r->sub, g.armed_key == d->key ? "Press again" :
                 d->nchoices ? d->choices[0] : "Press");
        }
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
            number_text(d, x, r->value, sizeof r->value);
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
badges:
    if (d->scope == RL_SCOPE_DEVICE && all_layer())
        add_pill(r, PL_ALL);
    if (!d->game_only && !g.launcher && (d->apply == RL_APPLY_START || msaa_start(d, v)))
        add_pill(r, pending_change(d) ? PL_PENDING : PL_NEXT);
    char note[96];
    const char *why_locked = locked_note_of(d, note, sizeof note);
    if (why_locked) {
        r->locked = true;
        if (*why_locked)
            sentence(r->value, sizeof r->value, why_locked);
        if (g.graphics && *why_locked) {
            sentence(r->sub, sizeof r->sub, !strcmp(d->key, "picture.taa_sharpness") ?
                     (rl_wu_has_font() ? "AMD RCAS · Off" : "AMD RCAS: Off") : "Unavailable");
            sentence(r->sub2, sizeof r->sub2, why_locked);
        }
    }
}

static void screenfx_row(row *r, const char *key)
{
    bool preset = !strcmp(key, SCREENFX_PRESET);
    const rl_setting_def *d = rl_settings_def(key);
    if (!d || !rl_present_screenfx_available()) {
        *r = (row){ .kind = K_PLAIN, .col = -1, .locked = true };
        sentence(r->title, sizeof r->title, preset ? "ScreenFX preset" : "Strength");
        if (preset)
            sentence(r->sub, sizeof r->sub, "Unavailable");
        return;
    }
    setting_row(r, d);
    if (!preset) {
        r->stack_value = true;
        char current[256] = "";
        rl_setting_text(SCREENFX_PRESET, RL_SOURCE_ENV, current, sizeof current);
        if (!*current) {
            r->locked = true;
            sentence(r->sub, sizeof r->sub, "Choose a preset to adjust strength");
        }
    }
}

typedef struct entry {
    int32_t order;
    const rl_setting_def *d;
    const rl_menu_extra *x;
    const char *screenfx;
} entry;

static int by_order(const void *a, const void *b)
{
    const entry *x = a, *y = b;
    return (x->order > y->order) - (x->order < y->order);
}

/** @brief Whether d shows: a mod's own row only while its mod (the setting mod.<owner>) is on, and a row with
 * shown_when only while that setting has that value. */
static bool owner_on(const rl_setting_def *d)
{
    if (!shown_when_holds(d))
        return false;
    if (d->type == RL_SETTING_ENUM) {
        bool any = false;
        for (uint32_t i = 0; i < d->nchoices && !any; i++)
            any = rl_setting_choice_available(d->key, i);
        if (!any)
            return false;
    }
    if (!d->owner || !*d->owner)
        return true;
    char key[160];
    snprintf(key, sizeof key, "mod.%s", d->owner);
    return rl_settings_def(key) && rl_setting_bool(key);
}

static int controller_port(const char *key);

static int picture_preview_rows(row *rows, int max, bool picture)
{
    const rl_menu_picture_preview *p = g.preview;
    bool uploaded = g.picture[1].w != 0;
    bool expanded = uploaded && rl_setting_bool(p->choice);
    const char *const keys[] = {p->choice, p->secondary};
    int n = 0;
    if (picture) {
        for (int i = 0; i < 2 && n < max; i++) {
            const rl_setting_def *d = rl_settings_def(keys[i]);
            if (!d)
                continue;
            row *r = &rows[n++];
            setting_row(r, d);
            r->preview_card = true;
            r->stack_value = portrait();
            if (i == 0) {
                r->kind = K_STRCHOICE;
                sentence(r->value, sizeof r->value, r->on ? "On" : "Off");
                sentence(r->sub, sizeof r->sub, uploaded ? d->help : p->absent_help);
                r->npills = 0;
            } else {
                sentence(r->value, sizeof r->value, r->on ? "On" : "Off");
                r->npills = 0;
            }
        }
    } else {
        const rl_setting_def *d = rl_settings_def("picture.filter");
        if (d && n < max) {
            row *r = &rows[n++];
            setting_row(r, d);
            uint32_t choice = rl_setting_enum(d->key);
            sentence(r->value, sizeof r->value, choice < d->nchoices ? d->choice_labels[choice] : r->sub);
            r->preview_card = true;
            r->stack_value = portrait();
            sentence(r->sub, sizeof r->sub, "How the picture fills the window.");
            r->sub2[0] = 0;
        }
    }
    if (n < max) {
        row *r = &rows[n++];
        *r = (row){ .kind = K_PAGE, .col = -1, .preview_card = true };
        sentence(r->id, sizeof r->id, picture ? "Graphics" : "Picture");
        sentence(r->title, sizeof r->title, picture ? "Screen fit..." : "Picture");
    }
    if (n < max) {
        row *r = &rows[n++];
        *r = (row){ .kind = K_GAME_PREVIEW, .col = -1, .on = expanded,
                    .preview_w = g.picture[expanded].w, .preview_h = g.picture[expanded].h };
        sentence(r->title, sizeof r->title, "Picture preview");
        sentence(r->sub, sizeof r->sub, expanded ? p->expanded_caption : p->normal_caption);
    }
    return n;
}

/** @brief The rows of a page (settings and host rows in order; a section's heading above its first row). */
static int page_rows(const char *page, row *rows, int max)
{
    bool picture = !g.launcher && !strcmp(page, "Picture");
    bool preview = picture && g.preview;
    entry e[ROWS_MAX];
    int n = 0;
    size_t count = rl_settings_count();
    for (size_t i = 0; i < count && n < ROWS_MAX; i++) {
        const rl_setting_def *d = rl_settings_def_at(i);
        if (preview && (!strcmp(d->key, g.preview->choice) || !strcmp(d->key, g.preview->secondary)))
            continue;
        const char *p = page_of(d);
        char sv[1][128], sl[1][128];
        if (p && !strcmp(p, page) && strncmp(d->key, "bind.", 5) && controller_port(d->key) < 0 &&
            (strcmp(d->key, RENDER_KEY) || runtime_choices(d->key, sv, sl, 1)) &&
            (strcmp(d->key, "video.weak_laptop") || rl_gpu_integrated()) &&
            (strcmp(d->key, "video.save_pipeline_list") || rl_pipeline_list_available()) && owner_on(d)) {
            int32_t order = d->order;
            if (picture) {
                if (!strcmp(d->key, "picture.grade"))
                    order = -4;
                else if (!strcmp(d->key, "overlay.fps"))
                    order = -1;
            }
            e[n++] = (entry){ .order = order, .d = d };
        }
    }
    if (picture && n + 2 <= ROWS_MAX) {
        e[n++] = (entry){ .order = -3, .screenfx = SCREENFX_PRESET };
        e[n++] = (entry){ .order = -2, .screenfx = SCREENFX_STRENGTH };
    }
    for (uint32_t i = 0; i < g.nextras && n < ROWS_MAX; i++)
        if (g.extras[i].page && !g.extras[i].before_bindings && !strcmp(g.extras[i].page, page))
            e[n++] = (entry){ .order = g.extras[i].order, .x = &g.extras[i] };
    qsort(e, (size_t)n, sizeof e[0], by_order);
    int k = preview ? picture_preview_rows(rows, max, true) : 0;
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
        if (e[i].screenfx) {
            screenfx_row(r, e[i].screenfx);
        } else if (e[i].d) {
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

/** @brief The pad whose names the controller column uses: the picture's, or the Xbox One's with the keyboard's. */
static unsigned words_model(void)
{
    unsigned m = rl_pad_model_in_use();
    return m == RL_PAD_KBM ? RL_PAD_XBOXONE : m;
}

/** @brief Splits a binding into its keyboard words and its controller words (in the names of model's pad). */
static void binding_words(unsigned model, const char *b, char *keys, size_t kn, char *pads, size_t pn)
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
            } else if (!strcmp(tok, "mouse")) {
                rl_padview_mouse_word(name, w, sizeof w);
                if (!strstr(keys, w))
                    snprintf(keys + strlen(keys), kn - strlen(keys), "%s%s", *keys ? ", " : "", w);
            } else if (!strncmp(tok, "gamepad", 7)) {
                rl_padview_pad_word(model, name, w, sizeof w);
                if (!strstr(pads, w))
                    snprintf(pads + strlen(pads), pn - strlen(pads), "%s%s", *pads ? ", " : "", w);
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

const char *rl_menu_pad_shortcut(void)
{
    if (rl_menu_opens_with(RL_MENU_PAD_HOME, false))
        return "Home or touchpad click";
    if (rl_menu_opens_with(RL_MENU_PAD_PADDLE_LEFT, false))
        return "Back left button";
    if (rl_menu_opens_with(RL_MENU_PAD_PADDLE_RIGHT, false))
        return "Back right button";
    return NULL;
}

const char *rl_menu_extra_shortcut(const char **action)
{
    const char *binding = rl_setting_binding("input.menu");
    if (!binding || !*binding)
        return NULL;
    if (!strcmp(binding, "gamepad:back&gamepad:start@1s")) {
        *action = "held for 1 second";
        return "Minus + Plus";
    }
    if (!strcmp(binding, "gamepad:back&gamepad:start")) {
        *action = "pressed together";
        return "Minus + Plus";
    }
    *action = "also opens this";
    return "Configured shortcut";
}

static const char *const controller_keys[] = {"genesis.p1.device", "genesis.p2.device"};

static int controller_port(const char *key)
{
    for (unsigned i = 0; i < sizeof controller_keys / sizeof controller_keys[0]; ++i)
        if (key && !strcmp(key, controller_keys[i]))
            return (int)i;
    return -1;
}

static row *controls_leading(row *r, enum kind kind, const char *title)
{
    *r = (row){ .kind = kind, .col = COL_BEFORE_BINDINGS };
    sentence(r->title, sizeof r->title, title);
    return r;
}

typedef struct {
    char port[16];
    char prefix[32];
} player_bindings;

static player_bindings bindings_for(int player)
{
    player_bindings b;
    const char *first = player == 1 ? rl_ports_first_pad() : NULL;
    if (first)
        snprintf(b.port, sizeof b.port, "%s", first);
    else
        snprintf(b.port, sizeof b.port, "p%d", player);
    snprintf(b.prefix, sizeof b.prefix, "bind.%s.", b.port);
    return b;
}

bool rl_menu_has_player(int player)
{
    player_bindings b = bindings_for(player);
    size_t count = rl_settings_count();
    for (size_t i = 0; i < count; i++) {
        const rl_setting_def *d = rl_settings_def_at(i);
        if (d && !strncmp(d->key, b.prefix, strlen(b.prefix)))
            return true;
    }
    return false;
}

static int controls_rows(row *rows, int max)
{
    int k = 0;
    for (uint32_t i = 0; i < g.nextras && k < max; i++) {
        const rl_menu_extra *x = &g.extras[i];
        if (!x->before_bindings || !x->page || strcmp(x->page, "Controls"))
            continue;
        row *r = controls_leading(&rows[k++], K_EXTRA, x->title);
        sentence(r->id, sizeof r->id, x->id);
        sentence(r->sub, sizeof r->sub, x->sub);
    }
    bool ea = false;
    for (unsigned i = 0; i < sizeof controller_keys / sizeof controller_keys[0] && k < max; ++i) {
        const rl_setting_def *d = rl_settings_def(controller_keys[i]);
        if (!d || !shown_here(d))
            continue;
        char id[128];
        rl_setting_text(d->key, RL_SOURCE_ENV, id, sizeof id);
        row *r = controls_leading(&rows[k++], K_ENUM, d->label);
        r->d = d;
        r->pin = true;
        r->locked = i == 1 && ea;
        int pick = choice_index(d, r->locked ? "ea-tap" : id);
        if (pick >= 0)
            sentence(r->value, sizeof r->value, choice_word(d, (uint32_t)pick));
        if (i == 0)
            ea = !strcmp(id, "ea-tap");
    }
    if (pr->no_bind_head) {
        g.player = 1;
    } else {
        row *t = &rows[k++];
        memset(t, 0, sizeof *t);
        t->kind = K_TABS;
        t->col = 0;
    }
    unsigned wm = words_model();
    size_t count = rl_settings_count();
    player_bindings b = bindings_for(g.player);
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
    if (k < max) {
        row *p = &rows[k++];
        memset(p, 0, sizeof *p);
        p->kind = K_PICTURE;
        p->col = 0;
        p->art = (int)rl_pad_model_in_use();
        sentence(p->title, sizeof p->title, rl_padview_name((unsigned)p->art));
    }
    if (!pr->no_bind_head) {
        row *h = &rows[k++];
        memset(h, 0, sizeof *h);
        h->kind = K_BINDHEAD;
        h->col = 0;
    }
    for (size_t i = 0; i < count && k < max; i++) {
        const rl_setting_def *d = rl_settings_def_at(i);
        if (!d || strncmp(d->key, b.prefix, strlen(b.prefix)))
            continue;
        const char *id = d->key + strlen(b.prefix);
        /* one row for an axis's two halves */
        size_t idn = strlen(id);
        if (idn > 2 && (id[idn - 1] == '-' || id[idn - 1] == '+'))
            continue;
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_BIND;
        r->d = d;
        r->col = 0;
        if (!rl_ports_control_label(b.port, id, r->title, sizeof r->title))
            control_word(id, r->title, sizeof r->title);
        binding_words(wm, rl_setting_binding(d->key), r->sub, sizeof r->sub, r->sub2, sizeof r->sub2);
    }
    if (k < max) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_PLAIN;
        r->col = 1;
        sentence(r->title, sizeof r->title, "Settings button");
        const char *pad = rl_menu_pad_shortcut();
        const char *key = rl_menu_key_shortcut();
        if (g.keyboard && pad)
            snprintf(r->sub, sizeof r->sub, "%s, %s", key, pad);
        else
            sentence(r->sub, sizeof r->sub, g.keyboard ? key : pad ? pad : "No built-in controller shortcut");
        const char *action = NULL, *extra = rl_menu_extra_shortcut(&action);
        if (extra)
            snprintf(r->sub2, sizeof r->sub2, "%s %s", extra, action);
        else if (rl_menu_opens_with(RL_MENU_PAD_HOME, false))
            sentence(r->sub2, sizeof r->sub2, "If Steam uses Home, choose another controller menu button.");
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
    int port = controller_port(d->key);
    bool preview = preview_choice(d->key);
    bool layer = !preview && port < 0 && all_layer() && d->scope == RL_SCOPE_GAME && !to_all && !d->game_only;
    char v[256], allv[256];
    rl_setting_text(d->key, RL_SOURCE_ENV, v, sizeof v);
    rl_setting_text(d->key, RL_SOURCE_ALL_GAMES, allv, sizeof allv);
    rl_setting_source src = rl_setting_source_of(d->key);
    const char *picked = to_all ? allv : v;
    picker p;
    choices(d, &p);
    uint32_t n = p.count;
    char (*cv)[128] = p.id, (*cl)[128] = p.label;
    int active = picked_index(d, &p, !to_all && profile_upscaler(d) ? "auto" : picked);
    snprintf(title, tn, "%s", to_all ? "Default for all games" : d->label);
    char intro[LINE_LEN];
    if (to_all)
        snprintf(intro, sizeof intro, "Used by every game that doesn't choose its own.");
    else {
        const char *help = d->help ? d->help : "";
        size_t len = strlen(help);
        snprintf(intro, sizeof intro, "%s%s", help, len && help[len - 1] != '.' ? "." : "");
    }
    if (!g.graphics && !preview && *intro && k < max)
        note_row(&rows[k++], K_NOTE, intro, NULL);
    const char *allword = allv;
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(cv[i], allv))
            allword = cl[i];
    row inherited = { 0 };
    if (layer && k < max) {
        row *r = g.graphics ? &inherited : &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_RADIO;
        r->col = -1;
        r->null_value = true;
        sentence(r->title, sizeof r->title, "Same as all games");
        snprintf(r->sub, sizeof r->sub, "%s, the default for all games", allword);
        r->selected = !g.graphics && src != RL_SOURCE_GAME && src != RL_SOURCE_ENV;
    }
    int def = d->type == RL_SETTING_ENUM ? (int)d->def_int : !strcmp(d->key, RENDER_KEY) ? 0 : -1;
    for (uint32_t i = 0; i < n && k < max; i++) {
        if ((port == 0 && !strcmp(cv[i], "printer")) || (port == 1 && !strcmp(cv[i], "ea-tap")))
            continue;
        if (d->type == RL_SETTING_ENUM && !rl_setting_choice_available(d->key, i))
            continue;
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_RADIO;
        r->col = -1;
        r->to_all = to_all;
        if (d->game_only)
            r->d = d;
        sentence(r->id, sizeof r->id, cv[i]);
        sentence(r->title, sizeof r->title, cl[i]);
        uint32_t choice = rl_settings_choice_at(d->key, i);
        if (!preview && d->choice_help && d->type == RL_SETTING_ENUM && choice < d->nchoices && d->choice_help[choice])
            sentence(r->sub, sizeof r->sub, d->choice_help[choice]);
        char why[256];
        const char *reason = d->type == RL_SETTING_ENUM ? rl_menu_choice_unavailable(d, choice, why, sizeof why) : NULL;
        if (reason) {
            r->locked = true;
            snprintf(r->sub, sizeof r->sub, "%s%s", g.graphics ? "" : "Unavailable: ", reason);
            if (g.graphics && r->sub[0] >= 'a' && r->sub[0] <= 'z')
                r->sub[0] -= 'a' - 'A';
            snprintf(r->value, sizeof r->value, "Unavailable: %s", reason);
        }
        if (!r->sub[0] && g.graphics)
            sentence(r->sub, sizeof r->sub, d->help);
        bool mine = (int)i == active;
        r->selected = mine && (g.graphics || to_all || !layer || src == RL_SOURCE_GAME || src == RL_SOURCE_ENV);
        if (preview)
            continue;
        if (d->game_only) {
            if ((int)choice == def)
                add_pill(r, PL_DEFAULT);
        } else if (!to_all && mine) {
            const char *notice = !g.launcher && !strcmp(d->key, "picture.upscaler") ? rl_upscale_fallback_notice(choice) : NULL;
            if (notice && !r->locked)
                sentence(r->sub, sizeof r->sub, notice);
            else
                add_pill(r, port >= 0 ? PL_DEVICE : PL_USE);
        } else if (port < 0 && (int)choice == def)
            add_pill(r, PL_DEFAULT);
    }
    if (d->game_only) {
        const char *when = d->apply == RL_APPLY_START ? "Applies to this game. Takes effect next start." : "Applies to this game.";
        g.summary[0] = '\0';
        if (k < max) {
            note_row(&rows[k], K_DEVICE_HINT, when, NULL);
            rows[k++].d = d;
        }
    } else if (g.graphics && port < 0) {
        const char *current = active >= 0 ? cl[active] : picked;
        const char *when = g.launcher ? "Applies when the game starts." :
                           d->apply == RL_APPLY_START ? "Applies next start." :
                           !strcmp(d->key, "picture.aa") &&
                               (rl_post_msaa_supported(2) || rl_post_msaa_supported(4) || rl_post_msaa_supported(8)) ?
                                   "Forced MSAA changes apply next start." :
                           "Changes apply right away.";
        snprintf(g.summary, sizeof g.summary, "Current: %.128s %s %s", current, rl_wu_has_font() ? "·" : "-", when);
    }
    if (g.graphics && layer && k < max)
        rows[k++] = inherited;
    if (layer && k < max) {
        row *r = &rows[k++];
        memset(r, 0, sizeof *r);
        r->kind = K_ALLNAV;
        r->col = -1;
        sentence(r->title, sizeof r->title, "Default for all games");
        snprintf(r->sub, sizeof r->sub, "%s. Used by every game that doesn't choose its own", allword);
    }
    if (port >= 0 && k < max)
        note_row(&rows[k++], K_DEVICE_HINT, "Takes effect next start.", NULL);
    else if (!d->game_only && !preview && !g.graphics && !g.launcher && k < max)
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
static int filtered(row *rows, int n);

static int build(row *rows, int max, char *title, size_t tn, bool *two_col_ok)
{
    const char *names[PAGES_MAX];
    int np = pages(names, PAGES_MAX);
    if (g.page >= np)
        g.page = np - 1;
    if (g.page < 0)
        g.page = 0;
    *two_col_ok = false;
    g.nfilters = 0;
    g.graphics = pr == &rl_menu_default_presenter && !*g.sub && !strcmp(names[g.page], "Graphics");
    if (*g.choice_key) {
        const rl_setting_def *d = rl_settings_def(g.choice_key);
        if (d)
            return choice_rows(d, g.choice_all, rows, max, title, tn);
        g.choice_key[0] = 0;
    }
    if (*g.sub) {
        snprintf(title, tn, "%s", g.sub);
        if (focused_screen_fit())
            return picture_preview_rows(rows, max, false);
        if (!strcmp(g.sub, "Controls")) {
            *two_col_ok = true;
            return controls_rows(rows, max);
        }
        int n = page_rows(g.sub, rows, max);
        return pr->filters && pr->filters(&g, g.sub) ? filtered(rows, n) : n;
    }
    const char *p = names[g.page];
    snprintf(title, tn, "%s", page_title(p));
    if (g.graphics)
        sentence(g.summary, sizeof g.summary, g.launcher ? "Changes apply when the game starts." :
                 rl_wu_has_font() ? "Changes apply right away unless marked “Next start.”" :
                                    "Changes apply right away unless marked \"Next start.\"");
    *two_col_ok = !g.graphics && !(g.preview && !strcmp(p, "Picture"));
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

/**
 * @brief Keeps the rows of the section the filter chooses (g.filter: 0 all, k the k-th section of the page), and
 * notes the page's sections in g.filters for the presenter's tabs (lock held).
 */
static int filtered(row *rows, int n)
{
    g.nfilters = 0;
    for (int i = 0; i < n; i++)
        if (rows[i].kind == K_LABEL && g.nfilters < FILTERS_MAX)
            snprintf(g.filters[g.nfilters++], sizeof g.filters[0], "%s", rows[i].title);
    if (g.filter > g.nfilters)
        g.filter = 0;
    if (!g.filter)
        return n;
    int k = 0, section = 0;
    for (int i = 0; i < n; i++) {
        if (rows[i].kind == K_LABEL)
            section++;
        if (section == g.filter && rows[i].kind != K_LABEL)
            rows[k++] = rows[i];
    }
    return k;
}

static bool focusable(const row *r)
{
    if ((r->kind == K_RADIO || r->col == COL_BEFORE_BINDINGS || g.graphics ||
         (r->d && !strcmp(r->d->key, SCREENFX_STRENGTH))) && r->locked)
        return false;
    return r->kind != K_NOTE && r->kind != K_DEVICE_HINT && r->kind != K_LABEL && r->kind != K_BANNER && r->kind != K_HERO &&
           r->kind != K_BINDHEAD && r->kind != K_PICTURE && r->kind != K_GAME_PREVIEW && !(r->kind == K_PLAIN && !r->d);
}

/* ---- actions (lock held; settings are written after it is released) */

static void queue(const char *key, const char *val, bool all)
{
    char note[96];
    if (g.ntodo >= PENDING_MAX || locked_note_of(rl_settings_def(key), note, sizeof note))
        return;
    pending *p = &g.todo[g.ntodo++];
    snprintf(p->key, sizeof p->key, "%s", key);
    snprintf(p->val, sizeof p->val, "%s", val ? val : "");
    p->null = val == NULL;
    p->all = all;
}

/** @brief Ends an edit step and forgets the cards' layout (a view change; lock held). */
static void view_changed(void)
{
    g.armed_key = NULL;
    g.editing = false;
    g.layout_count = 0;
    g.grid_cols = g.grid_per_page = 0;
    g.notice_reader = g.notice_drag = g.notice_dragged = false;
    g.notice_focus = 0;
    g.notice_link = -1;
    g.notice_list_y = g.notice_y = g.notice_max = 0;
    g.notice_follow = true;
}

static bool license_page(void)
{
    if (g.state != RL_MENU_SETTINGS || g.compact || *g.choice_key || *g.sub || (g.home && portrait()))
        return false;
    /* Pages can change when the host or registry changes. */
    if (g.notice_page < 0) {
        const char *names[PAGES_MAX];
        pages(names, PAGES_MAX);
    }
    return g.page == g.notice_page;
}

static void close_screen(int next)
{
    g.disk_list = false;
    g.leave_armed = false;
    g.down = false;
    set_screen(next == RL_MENU_NEXT_PAUSE ? RL_MENU_PAUSE : RL_MENU_CLOSED);
    g.dialog = false;
    g.compact = false;
    g.capture = false;
    view_changed();
    g.choice_key[0] = g.sub[0] = 0;
    g.scroll = 0;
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
        if (h && h->closed)
            h->closed(RL_MENU_NEXT_START);
        pthread_mutex_lock(&g.lock);
        return;
    }
    close_screen(RL_MENU_NEXT_RESUME);
    pthread_mutex_unlock(&g.lock);
    if (h && h->closed)
        h->closed(RL_MENU_NEXT_RESUME);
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
    g.choice_focus = g.focus;
    g.choice_scroll = g.scroll;
    g.focus = g.graphics || preview_choice(key) ? -1 : 0;
    g.scroll = 0;
    g.sidebar = false;
}

static void preview_home(void)
{
    if (!g.preview || g.launcher)
        return;
    const char *names[PAGES_MAX];
    int n = pages(names, PAGES_MAX);
    for (int i = 0; i < n; i++) {
        if (!strcmp(names[i], "Picture")) {
            g.page = i;
            g.home = false;
            break;
        }
    }
}

static void close_choice(void)
{
    bool controller = controller_port(g.choice_key) >= 0;
    bool preview = preview_choice(g.choice_key);
    g.focus = g.graphics || controller || preview || !strcmp(g.choice_key, SCREENFX_PRESET) ? g.choice_focus : 0;
    g.scroll = g.graphics || controller || preview ? g.choice_scroll : 0;
    g.choice_key[0] = 0;
}

static void flush(void);

static void activate(const row *r, int index)
{
    const char *armed = g.armed_key;
    g.armed_key = NULL;
    if (r->locked)
        return;
    switch (r->kind) {
    case K_ENUM:
    case K_STRCHOICE:
        if (!spun(r))
            open_choice(r->d->key, false);
        break;
    case K_BOOL:
        queue(r->d->key, r->on ? "false" : "true", false);
        break;
    case K_SLIDER:
        break;
    case K_EXTRA:
    case K_BUTTON:
        if (r->d && r->d->type == RL_SETTING_ACTION && confirm_action(r->d->key)) {
            if (armed != r->d->key) {
                g.armed_key = r->d->key;
                break;
            }
            const rl_menu_host *h = g.host;
            bool restart = !strcmp(r->d->key, "app.restart");
            if (!h || (restart ? !h->restart : !h->leave))
                break;
            queue(r->d->key, "press", false);
            flush();
            leave_screen();
            pthread_mutex_unlock(&g.lock);
            if (restart)
                h->restart();
            else
                h->leave();
            pthread_mutex_lock(&g.lock);
        } else if (r->d && r->d->type == RL_SETTING_ACTION) {
            queue(r->d->key, "press", false);
            if (r->d->def_str && *r->d->def_str) {
                snprintf(g.sub, sizeof g.sub, "%s", r->d->def_str);
                view_changed();
                g.opener_focus = index;
                g.filter = 0;
                g.focus = 0;
                g.scroll = 0;
            }
        } else if (!strcmp(r->id, "reset_player")) {
            player_bindings b = bindings_for(g.player);
            size_t n = rl_settings_count();
            for (size_t i = 0; i < n; i++) {
                const rl_setting_def *d = rl_settings_def_at(i);
                if (d && !strncmp(d->key, b.prefix, strlen(b.prefix)))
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
            void (*activate)(const char *) = NULL;
            for (uint32_t i = 0; i < g.nextras; i++)
                if (g.extras[i].activate && g.extras[i].id && !strcmp(r->id, g.extras[i].id))
                    activate = g.extras[i].activate;
            if (activate) {
                pthread_mutex_unlock(&g.lock);
                activate(r->id);
                pthread_mutex_lock(&g.lock);
            } else {
                host_action(r->id);
            }
        }
        break;
    case K_SUBPAGE:
        snprintf(g.sub, sizeof g.sub, "%s", r->id);
        g.focus = 0;
        g.scroll = 0;
        break;
    case K_PAGE: {
        if (r->preview_card) {
            snprintf(g.sub, sizeof g.sub, "%s", !strcmp(r->id, "Graphics") ? r->id : "");
            g.focus = 0;
            g.scroll = 0;
            view_changed();
            break;
        }
        const char *names[PAGES_MAX];
        int np = pages(names, PAGES_MAX);
        for (int i = 0; i < np; i++)
            if ((*r->id && !strcmp(names[i], r->id)) || (!*r->id && !strcmp(page_title(names[i]), r->title)))
                g.page = i;
        g.home = false;
        g.focus = 0;
        g.scroll = 0;
        view_changed();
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
            binding_words(words_model(), rl_setting_binding(r->d->key), keys, sizeof keys, pads, sizeof pads);
            snprintf(all, sizeof all, "%s%s%s", keys, *keys && *pads ? ", " : "", pads);
            snprintf(g.dlg_title, sizeof g.dlg_title, "Press a key or button for %s", r->title);
            snprintf(g.dlg_body, sizeof g.dlg_body, "Player %d. Replace the binding for %s (now: %s).%s", g.player,
                     r->title, *all ? all : "none",
                     g.keyboard ? " Esc cancels, Delete clears it." : " Hold B to cancel.");
        }
        break;
    case K_RADIO: {
        const char *key = g.choice_key;
        const rl_setting_def *d = rl_settings_def(key);
        if (r->selected && !r->to_all && !strcmp(key, "picture.upscaler") &&
            rl_settings_origin(key) == RL_SETTING_FROM_PROFILE) {
            close_choice();
            break;
        }
        if (r->null_value)
            queue(key, NULL, false);
        else
            queue(key, r->id, r->to_all);
        if ((!d || !d->game_only) && controller_port(key) < 0 &&
            (g.graphics || preview_choice(key) || !strcmp(key, SCREENFX_PRESET)) && !g.choice_all)
            close_choice();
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
        if (ok && d && !d->game_only && controller_port(d->key) < 0 &&
            (d->apply == RL_APPLY_START || msaa_choice(d, before) || msaa_choice(d, now)) && strcmp(before, now)) {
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

static uint32_t (*g_disks_count)(uint32_t *);
static void (*g_disks_insert)(uint32_t);

void rl_menu_set_disks(uint32_t (*count)(uint32_t *inserted), void (*insert)(uint32_t index))
{
    pthread_mutex_lock(&g.lock);
    g_disks_count = count;
    g_disks_insert = insert;
    pthread_mutex_unlock(&g.lock);
}

static uint32_t disk_count(uint32_t *inserted)
{
    uint32_t at = 0, n = g_disks_count ? g_disks_count(&at) : 0;
    if (inserted)
        *inserted = at;
    return n;
}

static bool disk_scroll(bool down, uint32_t rows)
{
    uint32_t count = disk_count(NULL);
    uint32_t last = count > DISK_ROWS ? count - DISK_ROWS : 0;
    uint32_t old = g.disk_top;
    if (down)
        g.disk_top = old >= last || rows > last - old ? last : old + rows;
    else
        g.disk_top = rows > old ? 0 : old - rows;
    return old != g.disk_top;
}

static int pause_items(pitem *it)
{
    int n = 0;
    if (g.disk_list) {
        uint32_t at, count = disk_count(&at);
        while (n < DISK_ROWS && g.disk_top < count && (uint32_t)n < count - g.disk_top) {
            uint32_t i = g.disk_top + (uint32_t)n + 1u;
            pitem *p = &it[n++];
            memset(p, 0, sizeof *p);
            snprintf(p->text, sizeof p->text, "Disk %u", i);
            p->label = p->text;
            p->key = "";
            p->id = PI_DISK + n;
            p->inserted = i == at;
        }
        it[n++] = (pitem){ "Back", "Esc", .id = PI_BACK };
        if (!g.keyboard)
            it[n - 1].key = "";
        return n;
    }
    it[n++] = (pitem){ "Resume", "Esc", .id = PI_RESUME };
    it[n++] = (pitem){ "Settings", rl_menu_key_shortcut(), .id = PI_SETTINGS };
    if (disk_count(NULL) >= 2)
        it[n++] = (pitem){ "Change disk\xe2\x80\xa6", "", .id = PI_DISKS, .chevron = true };
    if (rl_settings_def("system.console_mode"))
        it[n++] = (pitem){ rl_setting_enum("system.console_mode") == 1 ? "Switch to Handheld mode" : "Switch to TV mode",
                           "F2", .id = PI_CONSOLE };
    if (g.host_bit == RL_HOST_DESKTOP && (g.caps & RL_CAP_FULLSCREEN) && rl_settings_def("video.fullscreen"))
        it[n++] = (pitem){ rl_setting_bool("video.fullscreen") ? "Leave fullscreen" : "Fullscreen", "F11", .id = PI_FULL };
    it[n++] = (pitem){ g.leave_armed ? "Press again to leave" : "Leave game", "", .id = PI_LEAVE };
    if (!g.keyboard)
        for (int i = 0; i < n; i++)
            it[i].key = "";
    return n;
}

static void pause_choose(int id)
{
    if (id != PI_LEAVE)
        g.leave_armed = false;
    if (id > PI_DISK) {
        uint32_t at;
        uint32_t count = disk_count(&at);
        uint32_t to = g.disk_top + (uint32_t)(id - PI_DISK);
        if (to && to <= count && to != at && g_disks_insert) {
            void (*insert)(uint32_t) = g_disks_insert;
            g.disk_list = false;
            leave_screen();
            pthread_mutex_unlock(&g.lock);
            insert(to);
            pthread_mutex_lock(&g.lock);
        }
        return;
    }
    switch (id) {
    case PI_DISKS: {
        uint32_t at;
        g.disk_total = disk_count(&at);
        g.disk_list = true;
        g.disk_top = 0;
        uint32_t index = at && at <= g.disk_total ? at - 1 : 0;
        if (index > DISK_ROWS / 2)
            disk_scroll(true, index - DISK_ROWS / 2);
        g.pause_focus = (int)(index - g.disk_top);
        break;
    }
    case PI_BACK:
        g.disk_list = false;
        g.pause_focus = 2;
        break;
    case PI_RESUME:
        leave_screen();
        break;
    case PI_SETTINGS:
        set_screen(RL_MENU_SETTINGS);
        g.from_pause = true;
        g.sidebar = false;
        g.focus = 0;
        g.home = true;
        preview_home();
        wake();
        break;
    case PI_CONSOLE:
        queue("system.console_mode", rl_setting_enum("system.console_mode") == 1 ? "handheld" : "docked", false);
        leave_screen();
        break;
    case PI_FULL:
        queue("video.fullscreen", rl_setting_bool("video.fullscreen") ? "false" : "true", false);
        break;
    case PI_LEAVE: {
        if (!g.leave_armed) {
            g.leave_armed = true;
            break;
        }
        const rl_menu_host *h = g.host;
        leave_screen();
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


int rl_menu_pause_items(const rl_menu_model *m, rl_menu_pitem *it)
{
    (void)m;
    return pause_items(it);
}

int rl_menu_pages(const char *names[], int max) { return pages(names, max); }

const char *rl_menu_page_title(const char *page) { return page_title(page); }

const char *rl_menu_page_sub(const char *page) { return sub_of(page); }

bool rl_menu_row_focusable(const rl_menu_row *r) { return focusable(r); }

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
        g.graphics = false;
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
    if (*g.choice_key && (g.graphics || preview_choice(g.choice_key)) && g.focus < 0) {
        for (int i = 0; i < n; i++)
            if (focusable(&rows[i]) && (rows[i].selected || (rows[i].npills && rows[i].pills[0] == PL_USE))) {
                g.focus = i;
                break;
            }
    }
    bool ok = false;
    for (int i = 0; i < g.nfocus; i++)
        ok |= g.focusable[i] == g.focus;
    if (!ok)
        g.focus = g.nfocus ? g.focusable[0] : -1;
}

static void render(void)
{
    rl_tp_canvas *cv = &g.cv;
    if (g.state == RL_MENU_PAUSE) {
        memset(cv->px, 0, (size_t)cv->w * cv->h * 4);
        pr->draw_pause(&g);
    } else if (license_page()) {
        rl_menu_draw_notices(&g);
    } else {
        static row rows[ROWS_MAX];
        char title[192];
        bool two;
        int n = view_rows(rows, title, sizeof title, &two);
        remember_focus(rows, n);
        pr->draw_settings(&g, rows, n, title, two);
        snprintf(g.layout_title, sizeof g.layout_title, "%s", title);
        g.layout_count = n;
        for (int i = 0; i < n; i++) {
            g.row_layout[i].x = rows[i].x;
            g.row_layout[i].y = rows[i].y;
            g.row_layout[i].w = rows[i].w;
            g.row_layout[i].h = rows[i].h;
        }
    }
    cv->x0 = cv->y0 = 0;
    cv->x1 = (int32_t)cv->w;
    cv->y1 = (int32_t)cv->h;
}


/* ---- public */

bool rl_menu_set_notices(const char *text, size_t len)
{
    pthread_mutex_lock(&g.lock);
    rl_menu_notices_clear_layout();
    bool ok = rl_notices_parse(&g.notices, text, len);
    view_changed();
    g.down = false;
    wake();
    after();
    return ok;
}

bool rl_menu_load_notices(const char *path)
{
    FILE *f = path && *path ? fopen(path, "rb") : NULL;
    if (!f)
        return rl_menu_set_notices(NULL, 0);
    char *buf = NULL;
    long size = -1;
    size_t len = 0;
    if (!fseek(f, 0, SEEK_END) && (size = ftell(f)) > 0 && (unsigned long)size < RL_NOTICES_LIMIT &&
        !fseek(f, 0, SEEK_SET)) {
        buf = malloc((size_t)size);
        if (buf && fread(buf, 1, (size_t)size, f) == (size_t)size)
            len = (size_t)size;
    }
    fclose(f);
    bool ok = rl_menu_set_notices(len ? buf : "", len);
    free(buf);
    return ok;
}

uint64_t rl_menu_notice_context(void)
{
    pthread_mutex_lock(&g.lock);
    uint64_t context = g.notice_reader && license_page() ? g.notice_epoch : 0;
    pthread_mutex_unlock(&g.lock);
    return context;
}

bool rl_menu_reading_notice(void) { return rl_menu_notice_context() != 0; }

float rl_menu_test_notice_scroll(float *maximum)
{
    pthread_mutex_lock(&g.lock);
    float y = g.notice_reader ? g.notice_y : g.notice_list_y;
    if (maximum)
        *maximum = g.notice_max;
    pthread_mutex_unlock(&g.lock);
    return y;
}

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

void rl_menu_set_caps(uint32_t caps)
{
    pthread_mutex_lock(&g.lock);
    g.caps = caps;
    g.dirty = true;
    pthread_mutex_unlock(&g.lock);
}

void rl_menu_set_host_kind(uint32_t host_bit, bool keyboard)
{
    pthread_mutex_lock(&g.lock);
    g.host_bit = host_bit ? host_bit : RL_HOST_DESKTOP;
    g.keyboard = keyboard;
    wake();
    pthread_mutex_unlock(&g.lock);
}

void rl_menu_set_picture_preview(const rl_menu_picture_preview *preview)
{
    pthread_mutex_lock(&g.lock);
    for (size_t i = 0; i < 2; i++) {
        free(g.picture[i].rgb);
        g.picture[i] = (rl_menu_preview_image){0};
    }
    g.preview = preview;
    pthread_mutex_unlock(&g.lock);
}

static void picture_copy(rl_menu_preview_image *dst, const uint8_t *rgb, uint32_t w, uint32_t h)
{
    if (!rgb || !w || !h || w > 1024 || h > 1024) {
        free(dst->rgb);
        *dst = (rl_menu_preview_image){0};
        return;
    }
    size_t bytes = (size_t)w * h * 3;
    if (w != dst->w || h != dst->h) {
        uint8_t *next = realloc(dst->rgb, bytes);
        if (!next)
            return;
        *dst = (rl_menu_preview_image){next, w, h};
    }
    memcpy(dst->rgb, rgb, bytes);
}

void rl_menu_publish_picture(const uint8_t *normal, uint32_t nw, uint32_t nh,
                             const uint8_t *expanded, uint32_t ew, uint32_t eh)
{
    pthread_mutex_lock(&g.lock);
    if (g.preview) {
        picture_copy(&g.picture[0], normal, nw, nh);
        picture_copy(&g.picture[1], expanded, ew, eh);
    }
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
    set_screen(what == RL_MENU_PAUSE ? RL_MENU_PAUSE : RL_MENU_SETTINGS);
    g.down = false;
    g.launcher = launcher;
    g.from_pause = false;
    g.changed_start = false;
    g.pause_focus = PI_SETTINGS;
    g.disk_list = false;
    g.leave_armed = false;
    g.focus = 0;
    g.sidebar = false;
    g.home = true;
    g.dialog = g.capture = false;
    g.compact = false;
    g.choice_key[0] = g.sub[0] = 0;
    g.scroll = 0;
    if (g.state == RL_MENU_SETTINGS)
        preview_home();
    view_changed();
    wake();
    after();
}

void rl_menu_resume(void)
{
    pthread_mutex_lock(&g.lock);
    if (g.state != RL_MENU_CLOSED)
        leave_screen();
    after();
}

void rl_menu_dismiss(void)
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

bool rl_menu_open_settings_page(const char *page)
{
    pthread_mutex_lock(&g.lock);
    bool found = false;
    if (g.state == RL_MENU_SETTINGS && !g.compact && !g.dialog) {
        const char *names[PAGES_MAX];
        const int count = pages(names, PAGES_MAX);
        for (int i = 0; i < count; i++) {
            if (strcmp(page, names[i]))
                continue;
            g.page = i;
            g.home = g.sidebar = false;
            g.sub[0] = g.choice_key[0] = 0;
            g.focus = 0;
            g.scroll = 0;
            view_changed();
            wake();
            found = true;
            break;
        }
    }
    after();
    return found;
}

bool rl_menu_compact(void)
{
    pthread_mutex_lock(&g.lock);
    bool c = g.state == RL_MENU_SETTINGS && g.compact;
    pthread_mutex_unlock(&g.lock);
    return c;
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
    if (n == g.layout_count && !strcmp(g.layout_title, title)) {
        for (int i = 0; i < n; i++) {
            rows[i].x = g.row_layout[i].x;
            rows[i].y = g.row_layout[i].y;
            rows[i].w = g.row_layout[i].w;
            rows[i].h = g.row_layout[i].h;
        }
    }
    remember_focus(rows, n);
    return n;
}

static void back(void)
{
    if (g.dialog) {
        if (g.dlg_kind == DLG_CAPTURE)
            g.capture = false;
        g.dialog = false;
    } else if (g.editing) {
        if (g.edit_changed)
            queue(g.edit_key, g.edit_has_value ? g.edit_value : NULL, false);
        g.editing = false;
    } else if (*g.choice_key) {
        if (g.choice_all) {
            g.choice_all = false;
            g.focus = 0;
            g.scroll = 0;
        } else {
            close_choice();
        }
    } else if (*g.sub) {
        g.sub[0] = 0;
        view_changed();
        g.focus = g.opener_focus;
        g.opener_focus = 0;
        g.scroll = 0;
    } else if (portrait() && !g.home) {
        g.home = true;
        g.focus = 0;
        g.scroll = 0;
    } else if (!portrait() && !g.sidebar) {
        g.sidebar = true;
    } else if (g.from_pause) {
        set_screen(RL_MENU_PAUSE);
        g.from_pause = false;
        g.pause_focus = 1;
    } else {
        leave_screen();
    }
    wake();
}

static float *notice_offset(void) { return g.notice_reader ? &g.notice_y : &g.notice_list_y; }

static void notice_scroll(float pixels)
{
    g.notice_follow = false;
    float *y = notice_offset();
    *y = fminf(g.notice_max, fmaxf(0, *y + pixels));
}

static void notice_open(int index)
{
    if (index < 0 || index >= g.notices.count)
        return;
    g.notice_focus = index;
    g.notice_reader = true;
    if (++g.notice_epoch == 0)
        g.notice_epoch = 1;
    g.notice_link = -1;
    g.notice_y = g.notice_max = 0;
}

static void notice_back(void)
{
    if (g.notice_reader) {
        g.notice_reader = false;
        g.notice_link = -1;
        g.notice_follow = true;
    } else {
        back();
        if (g.home && portrait() && g.page == g.notice_page)
            g.focus = g.notice_page + 1; /* the game header occupies row 0 */
    }
}

static void notice_link_open(int index)
{
    if (!g.notice_reader || index < 0 || !g.host || !g.host->open_url)
        return;
    const rl_notice *doc = &g.notices.items[g.notice_focus];
    if ((size_t)index >= doc->nlinks)
        return;
    void (*open)(const char *) = g.host->open_url;
    const char *url = g.notices.links[doc->first_link + (size_t)index].url;
    size_t len = strlen(url) + 1;
    char *copy = malloc(len);
    if (!copy)
        return;
    memcpy(copy, url, len);
    pthread_mutex_unlock(&g.lock);
    open(copy);
    free(copy);
    pthread_mutex_lock(&g.lock);
}

static void change_page(int dir);

static void notice_nav(int nav)
{
    if (nav == RL_MENU_BACK) {
        notice_back();
    } else if (g.notice_reader) {
        const rl_notice *doc = &g.notices.items[g.notice_focus];
        if (nav == RL_MENU_UP || nav == RL_MENU_DOWN || nav == RL_MENU_PREV || nav == RL_MENU_NEXT) {
            g.notice_link = -1;
            float page = (g.notice_bottom - g.notice_top) / fmaxf(1, g.notice_scale);
            float step = nav == RL_MENU_UP || nav == RL_MENU_DOWN ? 44 : page * .85f;
            notice_scroll((nav == RL_MENU_UP || nav == RL_MENU_PREV) ? -step : step);
        } else if (nav == RL_MENU_RIGHT && g.host && g.host->open_url && doc->nlinks) {
            if (g.notice_link + 1 < (int)doc->nlinks)
                g.notice_link++;
        } else if (nav == RL_MENU_LEFT && g.notice_link >= 0) {
            g.notice_link--;
        } else if (nav == RL_MENU_ACCEPT) {
            notice_link_open(g.notice_link);
        }
    } else if (nav == RL_MENU_NEXT || nav == RL_MENU_PREV) {
        change_page(nav == RL_MENU_NEXT ? 1 : -1);
    } else if (g.sidebar && !portrait()) {
        if (nav == RL_MENU_UP && g.page > 0) {
            g.page--;
            g.focus = 0;
            g.scroll = 0;
            view_changed();
        } else if (nav == RL_MENU_RIGHT || nav == RL_MENU_ACCEPT) {
            g.sidebar = false;
            g.notice_follow = true;
        }
    } else if (nav == RL_MENU_LEFT && !portrait()) {
        g.sidebar = true;
    } else if (nav == RL_MENU_ACCEPT) {
        notice_open(g.notice_focus);
    } else if ((nav == RL_MENU_UP || nav == RL_MENU_DOWN) && g.notices.count) {
        int to = g.notice_focus + (nav == RL_MENU_UP ? -1 : 1);
        g.notice_focus = to < 0 ? 0 : to >= g.notices.count ? g.notices.count - 1 : to;
        g.notice_follow = true;
    }
}

static bool notice_pointer(int phase, float x, float y, int kind, int index)
{
    if (phase == 0) {
        g.notice_drag = y >= g.notice_top && y < g.notice_bottom && x >= g.notice_left && x < g.notice_right &&
                        (kind == H_NOTICE || kind < 0);
        g.notice_dragged = false;
        g.notice_down_y = g.notice_last_y = y;
        return false;
    }
    if (phase == 1 && g.down && g.notice_drag) {
        if (fabsf(y - g.notice_down_y) >= 6 || g.notice_dragged) {
            g.notice_dragged = true;
            notice_scroll((g.notice_last_y - y) / fmaxf(1, g.notice_scale));
            g.notice_last_y = y;
        }
        return true;
    }
    if (phase < 2)
        return false;
    bool click = phase == 2 && g.down && g.down_kind == kind && g.down_index == index && !g.notice_dragged;
    bool drag = g.notice_dragged;
    g.notice_drag = g.notice_dragged = false;
    if (drag || (click && (kind == H_NOTICE || kind == H_NOTICE_LINK || kind == H_BACKARROW))) {
        g.down = false;
        if (click && kind == H_NOTICE)
            notice_open(index);
        else if (click && kind == H_NOTICE_LINK)
            notice_link_open(index);
        else if (click && kind == H_BACKARROW)
            notice_back();
        return true;
    }
    return false;
}

static int notice_row(void)
{
    if (!g.notices.count || g.notice_reader)
        return -1;
    int labels = 1;
    for (int i = 1; i <= g.notice_focus; i++)
        labels += g.notices.items[i - 1].group != g.notices.items[i].group;
    return g.notice_focus + labels;
}

static uint32_t notice_test_rows(char *title, size_t size, char (*out)[128], uint32_t max)
{
    const rl_notices *n = &g.notices;
    snprintf(title, size, "%s", g.notice_reader ? n->items[g.notice_focus].title : "Licenses");
    uint32_t k = 0;
    if (g.notice_reader || !max)
        return 0;
    if (!n->count) {
        snprintf(out[k++], 128, "%s", n->invalid ? "The bundled license notices could not be read." : RL_NOTICE_MISSING);
        return k;
    }
    int group = -1;
    for (int i = 0; i < n->count && k < max; i++) {
        if (group != n->items[i].group) {
            group = n->items[i].group;
            snprintf(out[k++], 128, "%s", rl_notice_groups[group]);
        }
        if (k < max)
            snprintf(out[k++], 128, "%s", n->items[i].title);
    }
    return k;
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

/**
 * @brief An edit step's change of number row r: dir steps of one (or of its setting's step), never to a value the
 * presenter makes unavailable (RL_MENU_ENTER_NONE).
 */
static void begin_edit(const rl_setting_def *d)
{
    if (!d)
        return;
    snprintf(g.edit_key, sizeof g.edit_key, "%s", d->key);
    g.edit_has_value = rl_settings_save_layer_text(d->key, g.edit_value, sizeof g.edit_value);
    g.edit_changed = false;
    g.editing = true;
}

static void edit_step(const row *r, int dir)
{
    const rl_setting_def *d = spun(r);
    if (d && d->type == RL_SETTING_ENUM) {
        char v[256], why[256];
        rl_setting_text(d->key, RL_SOURCE_ENV, v, sizeof v);
        int i = choice_index(d, v), count = (int)d->nchoices;
        for (int tried = 0; tried < count; tried++) {
            i = ((i < 0 ? 0 : i) + (dir < 0 ? count - 1 : 1)) % count;
            if (rl_setting_choice_available(d->key, (uint32_t)i) &&
                !rl_menu_choice_unavailable(d, (uint32_t)i, why, sizeof why)) {
                queue(d->key, d->choices[i], false);
                break;
            }
        }
        return;
    }
    d = r->d;
    if ((r->kind == K_SLIDER && !pr->enter_does) || !d || d->type != RL_SETTING_INT) {
        if (d)
            slider_step(d, dir, 0);
        return;
    }
    int64_t step = d->step_int > 1 ? d->step_int : 1, x = atoll(r->value) + dir * step;
    x = x < d->min_int ? d->min_int : x > d->max_int ? d->max_int : x;
    row next = *r;
    snprintf(next.value, sizeof next.value, "%lld", (long long)x);
    if (pr->enter_does && pr->enter_does(&g, &next) == RL_MENU_ENTER_NONE)
        return;
    queue(d->key, next.value, false);
}

/** @brief Moves the focus by step places among the focusable rows, kept to the first and last (cards). */
static void move_in_grid(int step)
{
    int at = 0;
    for (int i = 0; i < g.nfocus; i++)
        if (g.focusable[i] == g.focus)
            at = i;
    at += step;
    at = at < 0 ? 0 : at >= g.nfocus ? g.nfocus - 1 : at;
    if (at >= 0 && g.nfocus)
        g.focus = g.focusable[at];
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
    int to = pr->next_page ? pr->next_page(&g, dir) : -1;
    g.page = to >= 0 && to < np ? to : (g.page + dir + np) % np;
    g.choice_key[0] = g.sub[0] = 0;
    view_changed();
    g.focus = 0;
    g.scroll = 0;
    if (portrait())
        g.home = false;
}

enum rl_input_owner rl_menu_input_owner(void)
{
    if (rl_text_entry_active())
        return RL_OWNER_TEXT;
    if (rl_input_measuring())
        return RL_OWNER_MEASURE;
    pthread_mutex_lock(&g.lock);
    enum rl_input_owner owner = g.state == RL_MENU_CLOSED ? RL_OWNER_GAME : g.capture ? RL_OWNER_BIND :
                                g.down ? RL_OWNER_POINTER : RL_OWNER_MENU;
    pthread_mutex_unlock(&g.lock);
    return owner;
}

void rl_menu_filter_input(rl_input_snapshot *s, uint64_t now_ns)
{
    enum rl_input_owner owner = rl_menu_input_owner();
    if (owner == RL_OWNER_GAME)
        return;
    if (owner == RL_OWNER_MEASURE && rl_input_measure_sample(s, now_ns)) {
        pthread_mutex_lock(&g.lock);
        wake();
        after();
    }
    rl_input_snapshot quiet = { 0 };
    for (int i = 0; i < RL_INPUT_PADS; i++)
        quiet.pads[i].connected = s->pads[i].connected;
    *s = quiet;
}

void rl_menu_nav(int nav)
{
    enum rl_input_owner owner = rl_menu_input_owner();
    if (owner != RL_OWNER_MENU && !(owner == RL_OWNER_BIND && (nav == RL_MENU_BACK || nav == RL_MENU_CLEAR)))
        return;
    pthread_mutex_lock(&g.lock);
    if (nav != RL_MENU_ACCEPT)
        g.armed_key = NULL;
    if (g.state == RL_MENU_PAUSE) {
        pitem it[PITEMS_MAX];
        int n = pause_items(it);
        if (nav != RL_MENU_ACCEPT)
            g.leave_armed = false;
        if (nav == RL_MENU_UP) {
            if (g.pause_focus > 0)
                --g.pause_focus;
            else if (g.disk_list)
                disk_scroll(false, 1);
        } else if (nav == RL_MENU_DOWN) {
            if (g.pause_focus < n - 1 && !(g.disk_list && g.pause_focus == n - 2 && disk_scroll(true, 1)))
                ++g.pause_focus;
        } else if (nav == RL_MENU_ACCEPT && g.pause_focus < n)
            pause_choose(it[g.pause_focus].id);
        else if (nav == RL_MENU_BACK && g.disk_list)
            pause_choose(PI_BACK);
        else if (nav == RL_MENU_BACK)
            leave_screen();
        wake();
    } else if (license_page() && !g.dialog) {
        notice_nav(nav);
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
        } else if (nav == RL_MENU_COMPACT) {
            g.compact = pr->compact_bar && !g.compact;
            g.sidebar = false;
            g.choice_key[0] = 0;
            if (g.compact && (g.focus < 0 || g.focus >= n || !rl_menu_row_focusable(&rows[g.focus])))
                g.focus = g.nfocus ? g.focusable[0] : 0;
            wake();
        } else if (nav == RL_MENU_BACK && g.compact) {
            leave_screen();
        } else if (nav == RL_MENU_BACK) {
            back();
        } else if (g.editing) {
            const row *r = g.focus >= 0 && g.focus < n ? &rows[g.focus] : NULL;
            if (nav == RL_MENU_ACCEPT || nav == RL_MENU_BACK || !r || r->locked)
                g.editing = false;
            else if (nav == RL_MENU_NEXT || nav == RL_MENU_PREV) {
                g.editing = false;
                g.filter = (g.filter + (nav == RL_MENU_NEXT ? 1 : g.nfilters)) % (g.nfilters + 1);
                g.focus = 0;
            } else if (nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) {
                int before = g.ntodo;
                edit_step(r, nav == RL_MENU_LEFT ? -1 : 1);
                g.edit_changed |= g.ntodo != before;
            }
            wake();
        } else if ((nav == RL_MENU_NEXT || nav == RL_MENU_PREV) && *g.sub && g.nfilters) {
            g.filter = (g.filter + (nav == RL_MENU_NEXT ? 1 : g.nfilters)) % (g.nfilters + 1);
            g.focus = 0;
            g.scroll = 0;
            wake();
        } else if (nav == RL_MENU_NEXT || nav == RL_MENU_PREV) {
            change_page(nav == RL_MENU_NEXT ? 1 : -1);
            wake();
        } else if (g.sidebar && !portrait()) {
            const char *names[PAGES_MAX];
            int np = pages(names, PAGES_MAX);
            if (nav == RL_MENU_UP && g.page > 0)
                g.page--;
            else if (nav == RL_MENU_DOWN && g.page < np - 1) {
                g.page++;
                if (g.page == g.notice_page)
                    view_changed();
            }
            else if (nav == RL_MENU_RIGHT || nav == RL_MENU_ACCEPT)
                g.sidebar = false;
            g.focus = 0;
            g.scroll = 0;
            g.choice_key[0] = g.sub[0] = 0;
            wake();
        } else {
            const row *r = g.focus >= 0 && g.focus < n ? &rows[g.focus] : NULL;
            int enter = r && pr->enter_does ? pr->enter_does(&g, r) : RL_MENU_ENTER_DEFAULT;
            const rl_setting_def *spin = r ? spun(r) : NULL;
            if (g.grid_cols > 0 && *g.sub && (nav == RL_MENU_UP || nav == RL_MENU_DOWN))
                move_in_grid(nav == RL_MENU_UP ? -g.grid_cols : g.grid_cols);
            else if (g.grid_cols > 0 && *g.sub && (nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT))
                move_in_grid(nav == RL_MENU_LEFT ? -1 : 1);
            else if (nav == RL_MENU_ACCEPT && r && !r->locked &&
                     (enter == RL_MENU_ENTER_EDIT || (enter == RL_MENU_ENTER_DEFAULT &&
                      (r->kind == K_SLIDER || (spin && spin->type == RL_SETTING_ENUM)))))
                begin_edit(spin ? spin : r->d);
            else if (nav == RL_MENU_ACCEPT && r && enter == RL_MENU_ENTER_TOGGLE)
                queue(r->d->key, atoll(r->value) > 0 ? "0" : "1", false);
            else if (nav == RL_MENU_UP)
                move_focus(-1);
            else if (nav == RL_MENU_DOWN)
                move_focus(1);
            else if ((nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) && g.graphics && *g.choice_key)
                move_focus(nav == RL_MENU_LEFT ? -1 : 1);
            else if ((nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) && r && g.graphics && r->kind == K_STRCHOICE) {
                picker p;
                choices(r->d, &p);
                if (p.count) {
                    char v[256];
                    rl_setting_text(r->d->key, RL_SOURCE_ENV, v, sizeof v);
                    int i = picked_index(r->d, &p, v), count = (int)p.count;
                    i = (i + (nav == RL_MENU_LEFT ? count - 1 : 1)) % count;
                    queue(r->d->key, p.id[i], false);
                }
            } else if (nav == RL_MENU_RIGHT && r && g.graphics && r->kind == K_ENUM && !r->locked && r->d->game_only) {
                open_choice(r->d->key, false);
            } else if ((nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) && r && g.graphics && r->kind == K_ENUM &&
                       !r->locked && !r->d->game_only) {
                const rl_setting_def *d = r->d;
                char v[256];
                rl_setting_text(d->key, RL_SOURCE_ENV, v, sizeof v);
                int count = (int)d->nchoices, i = 0;
                while (i < count && strcmp(d->choices[rl_settings_choice_at(d->key, (uint32_t)i)], v))
                    i++;
                for (int tries = 0; tries < count; tries++) {
                    i = (i + (nav == RL_MENU_LEFT ? count - 1 : 1)) % count;
                    char why[256];
                    uint32_t choice = rl_settings_choice_at(d->key, (uint32_t)i);
                    if (!rl_menu_choice_unavailable(d, choice, why, sizeof why)) {
                        queue(d->key, d->choices[choice], false);
                        break;
                    }
                }
            }
            else if ((nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) && r && spin && spin->type == RL_SETTING_BOOL && g.compact)
                queue(spin->key, nav == RL_MENU_LEFT ? "false" : "true", false);
            else if ((nav == RL_MENU_LEFT || nav == RL_MENU_RIGHT) && r && r->kind == K_TABS) {
                int p = g.player + (nav == RL_MENU_LEFT ? -1 : 1);
                if (rl_menu_has_player(p))
                    g.player = p;
            } else if (nav == RL_MENU_LEFT && !portrait() && !g.compact) {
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
            } else if (nav == RL_MENU_ACCEPT && r && enter == RL_MENU_ENTER_DEFAULT) {
                activate(r, g.focus);
            }
            wake();
        }
    }
    flush();
    after();
}

void rl_menu_pointer(int phase, float x, float y)
{
    pthread_mutex_lock(&g.lock);
    if (g.state == RL_MENU_CLOSED) {
        pthread_mutex_unlock(&g.lock);
        return;
    }
    bool licenses = license_page();
    const rl_menu_presenter *presenter = licenses ? &rl_menu_default_presenter : pr;
    int index = 0, kind = presenter->hit(&g, x, y, &index);
    if (licenses && notice_pointer(phase, x, y, kind, index)) {
        wake();
        after();
        return;
    }
    static row rows[ROWS_MAX];
    bool two;
    int n = g.state == RL_MENU_SETTINGS && !licenses ? current_rows(rows, &two) : 0;
    if (phase == 0) {
        if (g.state == RL_MENU_PAUSE && kind != H_PAUSE)
            g.leave_armed = false;
        if (kind != H_ROW || index < 0 || index >= n || !rows[index].d || rows[index].d->key != g.armed_key)
            g.armed_key = NULL;
        g.down = true;
        g.down_kind = kind;
        g.down_index = index;
        if (g.disk_list)
            g.disk_drag_y = y;
    } else if (g.disk_list && g.down && g.down_kind == H_PAUSE && (phase == 1 || phase == 2) &&
               fabsf(y - g.disk_drag_y) >= 32) {
        disk_scroll(y < g.disk_drag_y, DISK_ROWS);
        g.down = false;
    }
    bool cards = g.grid_cols > 0 && *g.sub;
    bool slide = !cards && g.down && g.down_kind == H_ROW && g.down_index >= 0 && g.down_index < n &&
                 rows[g.down_index].kind == K_SLIDER && !rows[g.down_index].locked;
    if (slide && phase <= 2 && rows[g.down_index].w > 0) {
        const row *r = &rows[g.down_index];
        g.editing = false;
        float f = pr->slider_at(&g, r, x);
        slider_step(r->d, 0, f < 0 ? 0 : f > 1 ? 1 : f);
        g.focus = g.down_index;
        g.sidebar = false;
    } else if (phase == 2 && g.down && kind == g.down_kind && index == g.down_index && kind >= 0) {
        if (g.state == RL_MENU_PAUSE && kind == H_PAUSE) {
            pitem it[PITEMS_MAX];
            int np = pause_items(it);
            if (index < np) {
                g.pause_focus = index;
                pause_choose(it[index].id);
            }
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
            view_changed();
        } else if (kind == H_TAB) {
            g.player = index;
        } else if (kind == H_ROW && index < n && !g.dialog && cards) {
            /* a card: chosen, not changed */
            g.focus = index;
            g.editing = false;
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
    if (g.disk_list && dy != 0) {
        disk_scroll(dy > 0, 1);
        g.down = false;
        wake();
    } else if (license_page()) {
        notice_scroll(dy * 60);
        wake();
    } else if (g.state == RL_MENU_SETTINGS) {
        g.scroll += dy * 120;
        if (g.scroll < 0)
            g.scroll = 0;
        wake();
    }
    after();
}

void rl_menu_capture_held(const char *token, uint64_t held_ns)
{
    if (held_ns < RL_MENU_CAPTURE_CANCEL_NS) {
        rl_menu_capture(token);
        return;
    }
    pthread_mutex_lock(&g.lock);
    if (g.capture)
        back();
    pthread_mutex_unlock(&g.lock);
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
        char next[sizeof g.todo[0].val];
        if (!rl_ports_rebind(next, sizeof next, rl_setting_binding(g.capture_key), token, g.player - 1)) {
            pthread_mutex_unlock(&g.lock);
            return;
        }
        if (!strncmp(token, "gamepad", 7)) {
            player_bindings b = bindings_for(g.player);
            size_t count = rl_settings_count();
            for (size_t i = 0; i < count; i++) {
                const rl_setting_def *d = rl_settings_def_at(i);
                if (!d || strncmp(d->key, b.prefix, strlen(b.prefix)) || !strcmp(d->key, g.capture_key))
                    continue;
                char other[sizeof g.todo[0].val];
                const char *cur = rl_setting_binding(d->key);
                if (!cur || strlen(cur) >= sizeof other)
                    continue;
                strcpy(other, cur);
                if (rl_ports_remove_button(other, token, g.player - 1)) {
                    queue(d->key, other, false);
                    if (g.ntodo == PENDING_MAX)
                        flush();
                }
            }
        }
        queue(g.capture_key, next, false);
        g.capture = false;
        g.dialog = false;
        wake();
    }
    flush();
    after();
}

const uint8_t *rl_menu_pixels_for_vulkan(const char *adapter, uint32_t *width, uint32_t *height, int32_t dirty[4])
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
    if (strcmp(g.adapter, adapter)) {
        snprintf(g.adapter, sizeof g.adapter, "%s", adapter);
        g.dirty = true;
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

const uint8_t *rl_menu_pixels(uint32_t *width, uint32_t *height, int32_t dirty[4])
{
    return rl_menu_pixels_for_vulkan(rl_gpu_active_name(), width, height, dirty);
}

bool rl_menu_hold(uint32_t ms)
{
    pthread_mutex_lock(&g.lock);
    if (g.state != RL_MENU_CLOSED && pr->live_backdrop && pr->live_backdrop()) {
        pthread_mutex_unlock(&g.lock);
        return false;
    }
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
        set_screen(RL_MENU_SETTINGS);
        g.page = at;
        g.home = false;
        g.sidebar = false;
        g.focus = 0;
        g.scroll = 0;
        g.choice_key[0] = g.sub[0] = 0;
        g.dialog = false;
        view_changed();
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
        pitem it[PITEMS_MAX];
        int n = pause_items(it);
        snprintf(title, title_size, g.disk_list ? "Change disk" : "Paused");
        for (int i = 0; i < n && k < max; i++)
            snprintf(out[k++], 128, "%s", it[i].label);
    } else if (license_page()) {
        k = notice_test_rows(title, title_size, out, max);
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

int rl_menu_test_row_value(const char *title, char *value, size_t cap)
{
    pthread_mutex_lock(&g.lock);
    static row rows[ROWS_MAX];
    char t[192];
    bool two;
    int n = g.state == RL_MENU_SETTINGS ? view_rows(rows, t, sizeof t, &two) : 0, r = -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(rows[i].title, title)) {
            snprintf(value, cap, "%s", rows[i].value);
            r = rows[i].locked;
        }
    pthread_mutex_unlock(&g.lock);
    return r;
}

static rl_menu_window_shot_fn g_window_shot;

void rl_menu_set_window_shot(rl_menu_window_shot_fn fn) { __atomic_store_n(&g_window_shot, fn, __ATOMIC_RELEASE); }

/** @brief The path of the headless window shot waiting for the guest's next frame; empty for none. */
static char g_shot_wait[4096];
/** @brief The menu's pixels when the waiting shot was asked for (the next frame may show a later menu). */
static uint8_t *g_shot_menu;
static uint32_t g_shot_w, g_shot_h;
static pthread_mutex_t g_shot_lock = PTHREAD_MUTEX_INITIALIZER;

bool rl_menu_window_shot(const char *path, uint32_t timeout_ms)
{
    rl_menu_window_shot_fn fn = __atomic_load_n(&g_window_shot, __ATOMIC_ACQUIRE);
    if (fn)
        return fn(path, timeout_ms);
#if !defined(__wasi__)
    if (rl_window_backend_current()) {
        uint32_t w = 0, h = 0;
        uint8_t *img = rl_present_last_picture(timeout_ms, &w, &h);
        bool ok = img && rl_png_write_rgb(path, w, h, img, (size_t)w * 4, false);
        free(img);
        if (img)
            return ok;
    }
#endif
    uint32_t mw, mh;
    int32_t d[4];
    const uint8_t *px = rl_menu_pixels(&mw, &mh, d);
    uint8_t *copy = px ? malloc((size_t)mw * mh * 4) : NULL;
    pthread_mutex_lock(&g.lock);
    if (copy && g.cv.px == px && g.cv.w == mw && g.cv.h == mh)
        memcpy(copy, px, (size_t)mw * mh * 4);
    else if (copy) {
        free(copy);
        copy = NULL;
    }
    pthread_mutex_unlock(&g.lock);
    pthread_mutex_lock(&g_shot_lock);
    snprintf(g_shot_wait, sizeof g_shot_wait, "%s", path);
    free(g_shot_menu);
    g_shot_menu = copy;
    g_shot_w = copy ? mw : 0;
    g_shot_h = copy ? mh : 0;
    pthread_mutex_unlock(&g_shot_lock);
    return false;
}

bool rl_menu_window_shot_wanted(void)
{
    pthread_mutex_lock(&g_shot_lock);
    bool w = g_shot_wait[0] != 0;
    pthread_mutex_unlock(&g_shot_lock);
    return w;
}

/** @brief Pixel (x, y) of a frame of 4-byte pixels as 0xAABBGGRR, opaque. */
static uint32_t frame_px(const uint8_t *px, size_t stride, bool bgra, uint32_t x, uint32_t y)
{
    const uint8_t *p = px + (size_t)y * stride + (size_t)x * 4;
    uint32_t cr = p[bgra ? 2 : 0], cg = p[1], cb = p[bgra ? 0 : 2];
    return cr | cg << 8 | cb << 16 | 0xff000000u;
}

/** @brief The bilinear sample of a frame at (u, v) in its pixels, as 0xAABBGGRR. */
static uint32_t frame_sample(const uint8_t *px, uint32_t w, uint32_t h, size_t stride, bool bgra, float u, float v)
{
    u = u < 0 ? 0 : u > (float)(w - 1) ? (float)(w - 1) : u;
    v = v < 0 ? 0 : v > (float)(h - 1) ? (float)(h - 1) : v;
    uint32_t x0 = (uint32_t)u, y0 = (uint32_t)v;
    uint32_t x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
    float fx = u - (float)x0, fy = v - (float)y0;
    uint32_t q[4] = { frame_px(px, stride, bgra, x0, y0), frame_px(px, stride, bgra, x1, y0),
                      frame_px(px, stride, bgra, x0, y1), frame_px(px, stride, bgra, x1, y1) };
    uint32_t out = 0xff000000u;
    for (uint32_t s = 0; s < 24; s += 8) {
        float a = (float)((q[0] >> s) & 255) * (1 - fx) + (float)((q[1] >> s) & 255) * fx;
        float b = (float)((q[2] >> s) & 255) * (1 - fx) + (float)((q[3] >> s) & 255) * fx;
        out |= (uint32_t)(a * (1 - fy) + b * fy + 0.5f) << s;
    }
    return out;
}

void rl_menu_window_shot_frame(const uint8_t *px, uint32_t w, uint32_t h, size_t stride, bool bgra)
{
    char path[sizeof g_shot_wait];
    pthread_mutex_lock(&g_shot_lock);
    memcpy(path, g_shot_wait, sizeof path);
    g_shot_wait[0] = 0;
    uint8_t *menu = g_shot_menu;
    uint32_t ww = g_shot_w, wh = g_shot_h;
    g_shot_menu = NULL;
    pthread_mutex_unlock(&g_shot_lock);
    if (!path[0] || !px || !w || !h) {
        free(menu);
        return;
    }
    if (!ww || !wh) {
        uint32_t vw, vh;
        int32_t d[4];
        rl_menu_pixels(&vw, &vh, d);
        ww = vw ? vw : w;
        wh = vh ? vh : h;
    }
    uint32_t *out = malloc((size_t)ww * wh * 4);
    if (!out) {
        free(menu);
        rl_log(RL_LOG_WARN, "menu", "window shot %s: out of memory", path);
        return;
    }
    rl_present_rect at;
    rl_present_place(w, h, ww, wh, false, &at);
    for (uint32_t y = 0; y < wh; y++)
        for (uint32_t x = 0; x < ww; x++) {
            uint32_t c = 0xff000000u;
            if (x >= at.x && x < at.x + at.w && y >= at.y && y < at.y + at.h)
                c = frame_sample(px, w, h, stride, bgra, ((float)(x - at.x) + 0.5f) * (float)w / (float)at.w - 0.5f,
                                 ((float)(y - at.y) + 0.5f) * (float)h / (float)at.h - 0.5f);
            out[(size_t)y * ww + x] = c;
        }
    if (at.w && at.h)
        rl_post_sides_apply((uint8_t *)(out + (size_t)at.y * ww + at.x), at.w, at.h, (size_t)ww * 4, false);
    for (uint32_t y = 0; menu && y < wh; y++)
        for (uint32_t x = 0; x < ww; x++) {
            const uint8_t *m = menu + ((size_t)y * ww + x) * 4;
            uint32_t *c = &out[(size_t)y * ww + x];
            *c = rl_present_overlay_blend(*c, (uint32_t)m[0] | (uint32_t)m[1] << 8 | (uint32_t)m[2] << 16 |
                                                  (uint32_t)m[3] << 24);
        }
    free(menu);
    bool ok = rl_png_write_rgb(path, ww, wh, (const uint8_t *)out, (size_t)ww * 4, false);
    free(out);
    rl_log(ok ? RL_LOG_INFO : RL_LOG_WARN, "menu", "window shot %s (%ux%u, the game's %ux%u frame at %u,%u %ux%u): %s",
           path, ww, wh, w, h, at.x, at.y, at.w, at.h, ok ? "written" : "could not be written");
}

void rl_menu_test_controls(rl_menu_controls_info *info)
{
    uint32_t w, h;
    int32_t d[4];
    rl_menu_pixels(&w, &h, d);
    memset(info, 0, sizeof *info);
    pthread_mutex_lock(&g.lock);
    if (g.state == RL_MENU_SETTINGS && pr->test_controls)
        pr->test_controls(&g, info);
    pthread_mutex_unlock(&g.lock);
}

int rl_menu_test_pause_hint_lines(void)
{
    uint32_t w, h;
    int32_t d[4];
    rl_menu_pixels(&w, &h, d);
    pthread_mutex_lock(&g.lock);
    int lines = g.state == RL_MENU_PAUSE ? pr->pause_hint_lines(&g) : -1;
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
        at_right += g.graphics ? rows[i].kind == K_ENUM || rows[i].kind == K_STRCHOICE
                               : rows[i].kind != K_SLIDER && rows[i].value[0];
    pthread_mutex_unlock(&g.lock);
    return at_right;
}

int rl_menu_test_focus(void)
{
    pthread_mutex_lock(&g.lock);
    int f = g.state == RL_MENU_PAUSE ? g.pause_focus : g.sidebar ? -1 : license_page() ? notice_row() : g.focus;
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
    rl_menu_notices_clear_layout();
    rl_notices_parse(&g.notices, NULL, 0);
    view_changed();
    g.notice_page = -1;
    g.host_bit = RL_HOST_DESKTOP;
    g.caps = RL_CAP_ALL;
    g.keyboard = true;
    g.dark = true;
    g.name[0] = g.line[0] = 0;
    g.w = g.h = 0;
    g.scale = 0;
    g.down = false;
    set_screen(RL_MENU_CLOSED);
    g.launcher = g.from_pause = g.changed_start = false;
    g.armed_key = NULL;
    g.page = 0;
    g.home = true;
    g.sidebar = false;
    g.focus = 0;
    g.sub[0] = g.choice_key[0] = 0;
    g.player = 1;
    g.capture = g.dialog = false;
    g.scroll = 0;
    g.ntodo = 0;
    pr->reset();
    g.dirty = false;
    g_nstarts = 0;
    pthread_mutex_unlock(&g.lock);
}
/** @brief Appends text to out at *at, as much as fits in n bytes with the terminator. */
static void put_text(char *out, size_t n, size_t *at, const char *text, size_t len)
{
    while (len-- && *at + 1 < n)
        out[(*at)++] = *text++;
    out[*at] = 0;
}

char *rl_menu_format(const char *tmpl, const char *value, char *out, size_t n)
{
    if (!out || !n)
        return out;
    size_t at = 0;
    out[0] = 0;
    const char *v = value ? value : "";
    double x = strtod(v, NULL);
    for (const char *p = tmpl ? tmpl : ""; *p;) {
        if ((p[0] == '{' && p[1] == '{') || (p[0] == '}' && p[1] == '}')) {
            put_text(out, n, &at, p, 1);
            p += 2;
            continue;
        }
        const char *end = p[0] == '{' ? strchr(p, '}') : NULL;
        if (!end) {
            put_text(out, n, &at, p, 1);
            p++;
            continue;
        }
        char tok[48], buf[96];
        size_t len = (size_t)(end - p - 1);
        if (len >= sizeof tok) {
            put_text(out, n, &at, p, (size_t)(end - p + 1));
            p = end + 1;
            continue;
        }
        memcpy(tok, p + 1, len);
        tok[len] = 0;
        buf[0] = 0;
        if (!strcmp(tok, "value")) {
            snprintf(buf, sizeof buf, "%s", v);
        } else if (!strncmp(tok, "value:", 6) && strspn(tok + 6, "0123456789.") == strlen(tok + 6) - 1 &&
                   strchr("fgeFGE", tok[len - 1]) && len > 7) {
            char fmt[24];
            snprintf(fmt, sizeof fmt, "%%%s", tok + 6);
            snprintf(buf, sizeof buf, fmt, x);
        } else if (!strcmp(tok, "percent")) {
            snprintf(buf, sizeof buf, "%.0f", round(x * 100.0));
        } else if (!strcmp(tok, "size")) {
            uint32_t w, h;
            rl_frame_picture(&w, &h);
            if (w && h)
                snprintf(buf, sizeof buf, "%ux%u", (unsigned)lround((double)w * x), (unsigned)lround((double)h * x));
        } else {
            snprintf(buf, sizeof buf, "{%s}", tok);
        }
        put_text(out, n, &at, buf, strlen(buf));
        p = end + 1;
    }
    return out;
}

/** @brief Choices of menu.shortcut, as rl_setting_enum returns them. */
enum { SHORTCUT_F1, SHORTCUT_F1_INSERT, SHORTCUT_F1_INSERT_ESCAPE, SHORTCUT_F12 };

static uint32_t full_keyboard_shortcut(void *user)
{
    (void)user;
    return SHORTCUT_F12;
}

void rl_menu_full_keyboard(bool on)
{
    rl_settings_declare_runtime();
    rl_settings_set_default_resolver("menu.shortcut", on ? full_keyboard_shortcut : NULL, NULL);
}

const char *rl_menu_key_shortcut(void) { return rl_menu_opens_with(RL_MENU_KEY_F12, false) ? "F12" : "F1"; }

bool rl_menu_opens_with(int what, bool open)
{
    uint32_t keys = rl_settings_def("menu.shortcut") ? rl_setting_enum("menu.shortcut") : SHORTCUT_F1;
    uint32_t pad = rl_settings_def("menu.pad_button") ? rl_setting_enum("menu.pad_button") : 0;
    switch (what) {
    case RL_MENU_KEY_F1: return keys != SHORTCUT_F12;
    case RL_MENU_KEY_F12: return keys == SHORTCUT_F12;
    case RL_MENU_KEY_INSERT: return keys == SHORTCUT_F1_INSERT || keys == SHORTCUT_F1_INSERT_ESCAPE;
    case RL_MENU_KEY_ESCAPE: return keys == SHORTCUT_F1_INSERT_ESCAPE && !open;
    case RL_MENU_PAD_HOME: return pad == 0;
    case RL_MENU_PAD_PADDLE_LEFT: return pad == 2;
    case RL_MENU_PAD_PADDLE_RIGHT: return pad == 3;
    default: return false;
    }
}
