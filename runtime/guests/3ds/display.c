/**
 * @file display.c
 * @brief The run with its screens: the main thread starts, and the run's
 * own thread paces each LCD at its programmed rate (initially 4481136
 * ARM11 ticks, 59.83 Hz). Each vertical blank takes pending framebuffers
 * and raises that display's interrupt. At the top display's cadence
 * both screens go to the window through the
 * two-screen layout the DS guest uses (the top one above the bottom one by
 * default, a second display when there is one), or headless to PNG dumps
 * of the stacked screens (400 x 480, the bottom one centred). The top
 * screen's wide mode (800 columns at twice the panel's horizontal density)
 * is shown in the same 400-column place, so it keeps the console's shape:
 * the layout scales its 800 columns to the window, each picture pixel the
 * average of the columns it covers. --png is the
 * screens as they show when the run ends or, when both are dark then (a
 * program blanks them and frees its framebuffers on the way out), as they
 * last showed a picture.
 */
#include "display.h"
#include "services.h"
#include "dsp.h"
#include "gsp.h"
#include "png.h"
#include "srv_hid.h"

#include <relift/frame.h>
#include <relift/menu.h>
#include <relift/pacing.h>
#include <relift/post.h>
#include <relift/screens.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { STEREO_FULL_WIDTH = 3840, STEREO_HEIGHT = 1080, CTR_SLIDER_OFFSET = 0x80 };

static const uint32_t g_sizes[RL_SCREENS][2] = { { CTR_TOP_W, CTR_SCREEN_H }, { CTR_BOTTOM_W, CTR_SCREEN_H } };

typedef struct run {
    const ctr_display_opts *o;
    uint32_t entry;
    int32_t prio;
    uint32_t code;
    int status;
    rl_window *win;
    uint8_t top[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    uint8_t bottom[CTR_BOTTOM_W * CTR_SCREEN_H * 3];
    /** @brief The top screen's columns now (CTR_TOP_W, or CTR_TOP_WIDE_W in wide mode). */
    uint32_t top_w;
    /** @brief The screens at the last refresh that showed a picture, for --png. */
    uint8_t lit_top[CTR_TOP_WIDE_W * CTR_SCREEN_H * 3];
    uint8_t lit_bottom[CTR_BOTTOM_W * CTR_SCREEN_H * 3];
    uint32_t lit_top_w;
    bool lit;
    rl_screens_picture plan;
    uint8_t *picture;
    uint8_t *stereo_picture;
    uint8_t right[CTR_TOP_W * CTR_SCREEN_H * 3];
    uint8_t lit_right[CTR_TOP_W * CTR_SCREEN_H * 3];
    ctr_stereo_layout stereo;
    rl_window_stereo mode;
    ctr_bottom_mode placement;
    float slider;
    bool has_right, lit_has_right;
    bool quit;
} run;

static run *g_run;

static void on_window(void *user, rl_window *w, int event)
{
    (void)user;
    (void)w;
    if (event == RL_WINDOW_CLOSE && g_run) {
        __atomic_store_n(&g_run->quit, true, __ATOMIC_RELEASE);
        rl_menu_dismiss();
    }
}

/** @brief Waits until the process ended or ns passed; true when it ended. */
static bool exiting_within(uint64_t ns)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    uint64_t at = (uint64_t)ts.tv_nsec + ns;
    ts.tv_sec += (time_t)(at / 1000000000ull);
    ts.tv_nsec = (long)(at % 1000000000ull);
    ctr_lock();
    while (!ctr_p.exiting && ns) {
        if (pthread_cond_timedwait(&ctr_p.exit_cv, &ctr_p.lock, &ts) != 0)
            break;
    }
    bool done = ctr_p.exiting;
    ctr_unlock();
    return done;
}

static void frames_of(run *r, rl_screens_frame frames[RL_SCREENS])
{
    frames[0] = (rl_screens_frame){ r->top, r->top_w ? r->top_w : CTR_TOP_W, CTR_SCREEN_H };
    frames[1] = (rl_screens_frame){ r->bottom, CTR_BOTTOM_W, CTR_SCREEN_H };
}

static bool read_frames(run *r)
{
    bool lit = ctr_lcd_frame(0, CTR_EYE_LEFT, r->top, &r->top_w);
    r->has_right = false;
    if (r->mode != RL_STEREO_OFF && r->slider > 0.0f) {
        ctr_gsp_screen top;
        ctr_gsp_screen_get(0, &top);
        if (top.stereo && top.right && top.right != top.left)
            r->has_right = ctr_lcd_frame(0, CTR_EYE_RIGHT, r->right, NULL);
    }
    return ctr_lcd_frame(1, CTR_EYE_LEFT, r->bottom, NULL) || lit || r->has_right;
}

void ctr_stereo_plan(ctr_stereo_layout *layout, bool half, ctr_bottom_mode bottom)
{
    rl_screens_layout screens = bottom == CTR_BOTTOM_BESIDE ? RL_SCREENS_SIDE_BY_SIDE :
                                bottom == CTR_BOTTOM_HIDDEN ? RL_SCREENS_TOP_ONLY : RL_SCREENS_STACKED;
    rl_screens_plan(g_sizes, screens, -1, false, &layout->screens);
    uint32_t cap = 1800, w = layout->screens.width * STEREO_HEIGHT / layout->screens.height;
    uint32_t h = STEREO_HEIGHT;
    if (w > cap) {
        w = cap;
        h = w * layout->screens.height / layout->screens.width;
    }
    uint32_t factor = half ? 2u : 1u;
    layout->width = STEREO_FULL_WIDTH / factor;
    w /= factor;
    layout->content = (rl_screens_place){ true, (layout->width / 2u - w) / 2u, (STEREO_HEIGHT - h) / 2u, w, h };
}

rl_screens_pen ctr_stereo_point(const ctr_stereo_layout *layout, uint32_t x, uint32_t y)
{
    rl_screens_pen pen = { .active = true };
    const rl_screens_place *content = &layout->content;
    if (x >= layout->width || !layout->width)
        return pen;
    x %= layout->width / 2u;
    if (x < content->x || x - content->x >= content->w || y < content->y || y - content->y >= content->h)
        return pen;
    x = (x - content->x) * layout->screens.width / content->w;
    y = (y - content->y) * layout->screens.height / content->h;
    uint32_t screen;
    pen.down = rl_screens_hit(&layout->screens, g_sizes, x, y, &screen, &pen.x, &pen.y) && screen == 1;
    return pen;
}

static bool stereo_layout(run *r)
{
    rl_window_stereo mode = (rl_window_stereo)rl_setting_enum("video.ctr_stereo");
    ctr_bottom_mode placement = (ctr_bottom_mode)rl_setting_enum("video.ctr_bottom");
    if (mode == r->mode && (mode == RL_STEREO_OFF || placement == r->placement))
        return true;
    if (mode != RL_STEREO_OFF) {
        size_t bytes = (size_t)STEREO_FULL_WIDTH * STEREO_HEIGHT * 3u;
        if (!r->stereo_picture)
            r->stereo_picture = malloc(bytes);
        if (!r->stereo_picture)
            return false;
        ctr_stereo_plan(&r->stereo, mode == RL_STEREO_HALF, placement);
        memset(r->stereo_picture, 0, (size_t)r->stereo.width * STEREO_HEIGHT * 3u);
    }
    if (r->win && mode != r->mode) {
        if (mode == RL_STEREO_OFF)
            rl_screens_declare(g_sizes, 1);
        else if (r->mode == RL_STEREO_OFF)
            rl_screens_reset();
        rl_window_set_stereo(r->win, mode);
    }
    r->mode = mode;
    r->placement = placement;
    return true;
}

static bool stereo_slider(run *r)
{
    float slider = r->mode == RL_STEREO_OFF ? 0.0f : (float)rl_setting_int("video.ctr_depth") / 100.0f;
    if (slider == r->slider)
        return true;
    uint32_t bits;
    memcpy(&bits, &slider, sizeof bits);
    bits = rl_guest_order32(bits);
    if (rl_vm_kernel_write_checked(&ctr_p.vm, CTR_SHARED_PAGE + CTR_SLIDER_OFFSET, &bits, sizeof bits) != 0)
        return false;
    r->slider = slider;
    return true;
}

static void compose_stereo(run *r)
{
    rl_screens_frame frames[RL_SCREENS];
    frames_of(r, frames);
    const rl_screens_picture *plan = &r->stereo.screens;
    const rl_screens_place *content = &r->stereo.content;
    uint32_t xmap[STEREO_FULL_WIDTH / 2];
    for (uint32_t x = 0; x < content->w; x++)
        xmap[x] = x * plan->width / content->w;
    for (uint32_t eye = 0; eye < 2; eye++) {
        if (eye && r->has_right)
            frames[0] = (rl_screens_frame){ r->right, CTR_TOP_W, CTR_SCREEN_H };
        if (!eye || r->has_right)
            rl_screens_compose(plan, frames, r->picture);
        uint32_t at = eye * (r->stereo.width / 2u) + content->x;
        for (uint32_t y = 0; y < content->h; y++) {
            uint32_t sy = y * plan->height / content->h;
            const uint8_t *src = r->picture + (size_t)sy * plan->width * 3u;
            uint8_t *dst = r->stereo_picture + ((size_t)(y + content->y) * r->stereo.width + at) * 3u;
            for (uint32_t x = 0; x < content->w; x++)
                memcpy(dst + x * 3u, src + xmap[x] * 3u, 3u);
        }
    }
}

static rl_screens_pen stereo_touch(run *r, const rl_input_snapshot *s)
{
    rl_screens_pen pen = { 0 };
    for (uint32_t i = 0; i < s->touch_count; i++) {
        uint32_t x = (uint32_t)s->touches[i].x * r->stereo.width / 65536u;
        uint32_t y = (uint32_t)s->touches[i].y * STEREO_HEIGHT / 65536u;
        pen = ctr_stereo_point(&r->stereo, x, y);
        if (pen.down)
            return pen;
    }
    if (!(s->pointer.buttons & (1u << RL_PTR_LEFT)))
        return pen;
    pen.active = true;
    uint32_t x, y;
    if (!rl_window_frame_point(r->win, s->pointer.x, s->pointer.y, &x, &y))
        return pen;
    return ctr_stereo_point(&r->stereo, x, y);
}

static void dump(run *r, const char *path)
{
    const uint8_t *picture = r->picture;
    uint32_t width = r->plan.width, height = r->plan.height;
    if (r->mode != RL_STEREO_OFF) {
        compose_stereo(r);
        picture = r->stereo_picture;
        width = r->stereo.width;
        height = STEREO_HEIGHT;
    } else {
        rl_screens_frame frames[RL_SCREENS];
        frames_of(r, frames);
        rl_screens_compose(&r->plan, frames, r->picture);
    }
    if (!rl_png_write_rgb24(path, width, height, picture, (size_t)width * 3u))
        fprintf(stderr, "relift-3ds: could not write %s\n", path);
}

/** @brief One LCD frame: the vertical blank, both screens as they show now, the window and the dumps. */
static void frame(run *r, uint64_t n)
{
    bool layout_ok = stereo_layout(r);
    ctr_lock();
    if (ctr_p.exiting) {
        ctr_unlock();
        return;
    }
    if (!layout_ok || !stereo_slider(r)) {
        r->status = -1;
        ctr_process_exit(1);
        ctr_unlock();
        return;
    }
    ctr_shared_page_update();
    ctr_gsp_vblank();
    bool lit = read_frames(r);
    ctr_unlock();
    if (lit) {
        memcpy(r->lit_top, r->top, sizeof r->top);
        memcpy(r->lit_bottom, r->bottom, sizeof r->bottom);
        r->lit_top_w = r->top_w;
        r->lit_has_right = r->has_right;
        if (r->has_right)
            memcpy(r->lit_right, r->right, sizeof r->right);
        r->lit = true;
    }
    rl_frame_presented();
    if (r->win) {
        if (r->mode != RL_STEREO_OFF) {
            compose_stereo(r);
            rl_touchpad_set_picture(r->stereo.width, STEREO_HEIGHT, rl_post_integer(true));
            rl_window_present_rgb(r->win, r->stereo_picture, r->stereo.width, STEREO_HEIGHT);
            rl_input_snapshot s;
            rl_input_sample(&s);
            ctr_hid_pen(stereo_touch(r, &s));
        } else {
            rl_screens_frame frames[RL_SCREENS];
            frames_of(r, frames);
            rl_screens_config cfg = { .layout = RL_SCREENS_AUTO, .displays = RL_SCREENS_DISPLAYS_AUTO };
            rl_screens_present(r->win, &cfg, frames);
            rl_input_snapshot s;
            rl_input_sample(&s);
            ctr_hid_pen(rl_screens_touch(r->win, &s));
        }
    }
    const ctr_display_opts *o = r->o;
    if (o->png_dir && o->png_every && n % o->png_every == 0) {
        char path[4096];
        snprintf(path, sizeof path, "%s/frame%06llu.png", o->png_dir, (unsigned long long)n);
        dump(r, path);
    }
}

static int body(void *arg)
{
    run *r = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb && !r->o->headless) {
        uint32_t w = r->mode != RL_STEREO_OFF ? r->stereo.width / 4u : CTR_TOP_W * 2u;
        uint32_t h = r->mode != RL_STEREO_OFF ? STEREO_HEIGHT / 4u : CTR_SCREEN_H * 4u;
        r->win = b->open(r->o->title && *r->o->title ? r->o->title : "relift", w, h);
    }
    if (r->win) {
        if (r->mode == RL_STEREO_OFF)
            rl_screens_declare(g_sizes, 1);
        else
            rl_window_set_stereo(r->win, r->mode);
    }
    ctr_lock();
    if (!stereo_slider(r)) {
        ctr_unlock();
        r->status = -1;
        goto cleanup;
    }
    ctr_thread *t = NULL;
    if (ctr_thread_create(r->entry, 0, CTR_STACK_TOP, r->prio, 0, &t) != CTR_OK || ctr_thread_start(t) != 0) {
        ctr_unlock();
        r->status = -1;
        goto cleanup;
    }
    ctr_unlock();
    rl_pacing_frame_clock clock = { 0 };
    uint64_t n = 0;
    for (;;) {
        bool top;
        ctr_lock();
        if (ctr_p.exiting) {
            ctr_unlock();
            break;
        }
        uint64_t ticks = ctr_gsp_next_vblank(&top);
        if (!ticks) {
            fprintf(stderr, "relift-3ds: unsupported PDC HTotal/VTotal exceeds the pacing clock range\n");
            r->status = -1;
            if (!ctr_p.exiting)
                ctr_process_exit(1);
        }
        ctr_unlock();
        if (!ticks)
            break;
        uint64_t wait = rl_pacing_frame_wait_ratio_ns(&clock, rl_clock_ns(), ticks * 1000000000ull, (uint32_t)CTR_TICK_HZ);
        if (exiting_within(wait))
            break;
        ctr_lock();
        if (ctr_p.exiting) {
            ctr_unlock();
            break;
        }
        ctr_ir_tick(ctr_ticks());
        ctr_csnd_tick(ticks);
        ctr_mic_tick(ticks);
        if (!top && !ctr_p.exiting)
            ctr_gsp_vblank();
        ctr_unlock();
        if (!top)
            continue;
        frame(r, ++n);
        bool stop = r->o->frames && n >= r->o->frames;
        if (stop || __atomic_load_n(&r->quit, __ATOMIC_ACQUIRE)) {
            ctr_lock();
            if (!ctr_p.exiting)
                ctr_process_exit(0);
            ctr_unlock();
        }
    }
    ctr_lock();
    while (!ctr_p.exited)
        pthread_cond_wait(&ctr_p.exit_cv, &ctr_p.lock);
    ctr_unlock();
    if (r->o->png) {
        ctr_lock();
        bool lit = read_frames(r);
        ctr_unlock();
        if (!lit && r->lit) {
            memcpy(r->top, r->lit_top, sizeof r->top);
            memcpy(r->bottom, r->lit_bottom, sizeof r->bottom);
            r->top_w = r->lit_top_w;
            r->has_right = r->lit_has_right;
            if (r->has_right)
                memcpy(r->right, r->lit_right, sizeof r->right);
        }
        dump(r, r->o->png);
    }
cleanup:
    ctr_lock();
    ctr_csnd_close();
    ctr_mic_close();
    ctr_dsp_close();
    r->code = ctr_p.exit_code;
    ctr_unlock();
    ctr_hid_pen((rl_screens_pen){ 0 });
    rl_screens_reset();
    if (r->win)
        b->close(r->win);
    r->win = NULL;
    return r->status != 0;
}

int ctr_display_run(const ctr_display_opts *o, uint32_t entry, int32_t prio, uint32_t *code)
{
    static run r;
    memset(&r, 0, sizeof r);
    r.o = o;
    r.entry = entry;
    r.prio = prio;
    rl_screens_plan(g_sizes, RL_SCREENS_STACKED, -1, false, &r.plan);
    r.picture = calloc((size_t)r.plan.width * r.plan.height, 3u);
    if (!r.picture)
        return -1;
    if (!stereo_layout(&r)) {
        free(r.picture);
        return -1;
    }
    g_run = &r;
    rl_settings_declare_runtime();
    if (o->headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, NULL);
    int w = rl_window_main(body, &r);
    rl_window_set_events(NULL, NULL);
    g_run = NULL;
    free(r.stereo_picture);
    free(r.picture);
    r.picture = NULL;
    *code = r.code;
    return w != 0 || r.status ? -1 : 0;
}
