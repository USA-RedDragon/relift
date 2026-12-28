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
#include <relift/pacing.h>
#include <relift/screens.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
    bool quit;
} run;

static run *g_run;

static void on_window(void *user, rl_window *w, int event)
{
    (void)user;
    (void)w;
    if (event == RL_WINDOW_CLOSE && g_run)
        __atomic_store_n(&g_run->quit, true, __ATOMIC_RELEASE);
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

static void dump(run *r, const char *path)
{
    rl_screens_frame frames[RL_SCREENS];
    frames_of(r, frames);
    rl_screens_compose(&r->plan, frames, r->picture);
    if (!rl_png_write_rgb24(path, r->plan.width, r->plan.height, r->picture, (size_t)r->plan.width * 3u))
        fprintf(stderr, "relift-3ds: could not write %s\n", path);
}

/** @brief One LCD frame: the vertical blank, both screens as they show now, the window and the dumps. */
static void frame(run *r, uint64_t n)
{
    ctr_lock();
    if (ctr_p.exiting) {
        ctr_unlock();
        return;
    }
    ctr_shared_page_update();
    ctr_gsp_vblank();
    bool lit = ctr_lcd_frame(0, CTR_EYE_LEFT, r->top, &r->top_w);
    lit = ctr_lcd_frame(1, CTR_EYE_LEFT, r->bottom, NULL) || lit;
    ctr_unlock();
    if (lit) {
        memcpy(r->lit_top, r->top, sizeof r->top);
        memcpy(r->lit_bottom, r->bottom, sizeof r->bottom);
        r->lit_top_w = r->top_w;
        r->lit = true;
    }
    rl_frame_presented();
    if (r->win) {
        rl_screens_frame frames[RL_SCREENS];
        frames_of(r, frames);
        rl_screens_config cfg = { .layout = RL_SCREENS_AUTO, .displays = RL_SCREENS_DISPLAYS_AUTO };
        rl_screens_present(r->win, &cfg, frames);
        rl_input_snapshot s;
        rl_input_sample(&s);
        ctr_hid_pen(rl_screens_touch(r->win, &s));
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
    if (b && b->present_rgb && !r->o->headless)
        r->win = b->open(r->o->title && *r->o->title ? r->o->title : "relift", CTR_TOP_W * 2u, CTR_SCREEN_H * 4u);
    if (r->win)
        rl_screens_declare(g_sizes, 1);
    ctr_lock();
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
        bool lit = ctr_lcd_frame(0, CTR_EYE_LEFT, r->top, &r->top_w);
        lit = ctr_lcd_frame(1, CTR_EYE_LEFT, r->bottom, NULL) || lit;
        ctr_unlock();
        if (!lit && r->lit) {
            memcpy(r->top, r->lit_top, sizeof r->top);
            memcpy(r->bottom, r->lit_bottom, sizeof r->bottom);
            r->top_w = r->lit_top_w;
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
    g_run = &r;
    rl_settings_declare_runtime();
    if (o->headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, NULL);
    int w = rl_window_main(body, &r);
    rl_window_set_events(NULL, NULL);
    g_run = NULL;
    free(r.picture);
    r.picture = NULL;
    *code = r.code;
    return w != 0 || r.status ? -1 : 0;
}
