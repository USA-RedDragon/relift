/**
 * @file window.c
 * @brief The window backend in use, the event listener and rl_window_main.
 */
#include <relift/hud.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <relift/menu.h>
#include <relift/window.h>

#include "capture.h"
#include "core.h"
#include "prefetch.h"
#include "present.h"
#include "quit.h"

#include <pthread.h>
#include <relift/thread_name.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <signal.h>
#endif
#include <string.h>
#include <time.h>

#define BODY_STACK (16u << 20)

static const rl_window_backend *g_set;
static const rl_window_backend *g_up;
void rl_window_set_backend(const rl_window_backend *b) { g_set = b; }

const rl_window_backend *rl_window_backend_current(void) { return __atomic_load_n(&g_up, __ATOMIC_ACQUIRE); }

struct rl_present *rl_window_presenter(rl_window *w)
{
    return w && w->b && w->b->presenter ? w->b->presenter(w) : NULL;
}

bool rl_window_present_rgb_shown(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height,
                                 uint32_t shown_width, uint32_t shown_height)
{
    rl_capture_present_begin();
    bool shown = w && w->b && w->b->present_rgb;
    if (shown) {
        if (!rl_window_presenter(w))
            rgb = rl_post_apply(rgb, width, height, &width, &height);
        w->b->present_rgb(w, rgb, width, height, shown_width, shown_height);
        while (!w->extra && (rl_touchpad_hold(16) || rl_menu_hold(16)))
            w->b->present_rgb(w, rgb, width, height, shown_width, shown_height);
    }
    rl_capture_present_end();
    return shown;
}

bool rl_window_present_rgb(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height)
{
    return rl_window_present_rgb_shown(w, rgb, width, height, width, height);
}

bool rl_window_frame_point(rl_window *w, int32_t x, int32_t y, uint32_t *frame_x, uint32_t *frame_y)
{
    if (!w || !w->b || !w->b->frame_point)
        return false;
    return w->b->frame_point(w, x, y, frame_x, frame_y);
}

void rl_window_set_fit(rl_window *w, bool fit)
{
    if (w && w->b && w->b->set_fit)
        w->b->set_fit(w, fit);
}

void rl_window_set_stereo(rl_window *w, rl_window_stereo mode)
{
    if (w && w->b && w->b->set_stereo)
        w->b->set_stereo(w, mode);
}

uint32_t rl_window_display_names(char (*names)[128], uint32_t max)
{
    const rl_window_backend *b = rl_window_backend_current();
    if (!b || !b->display_names || !names || !max)
        return 0;
    uint32_t n = b->display_names(names, max);
    return n < max ? n : max;
}

uint32_t rl_window_display_count(void)
{
    const rl_window_backend *b = rl_window_backend_current();
    return b && b->display_count ? b->display_count() : 0;
}

rl_window *rl_window_open_display(uint32_t index)
{
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *w = b && b->open_display ? b->open_display(index) : NULL;
    if (w)
        w->extra = true;
    return w;
}

rl_window *rl_window_open_secondary(rl_window *main, const char *title, uint32_t width, uint32_t height)
{
    const rl_window_backend *b = main ? main->b : NULL;
    rl_window *w = b && b->open_secondary ? b->open_secondary(title, width, height) : NULL;
    if (w && !w->extra)
        w->extra = true;
    return w;
}

void rl_window_close_display(rl_window *w)
{
    if (w && w->b && w->b->close)
        w->b->close(w);
}

void rl_window_size(rl_window *w, uint32_t *width, uint32_t *height)
{
    *width = *height = 0;
    if (w && w->b && w->b->size)
        w->b->size(w, width, height);
}

float rl_screen_aspect(void)
{
    uint32_t w = 0, h = 0;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->desktop)
        b->desktop(&w, &h);
    if (!w || !h) {
        const char *s = rl_settings_def("debug.headless_size") ? rl_setting_str("debug.headless_size") : NULL;
        unsigned sw = 0, sh = 0;
        if (s && sscanf(s, "%ux%u", &sw, &sh) == 2)
            w = sw, h = sh;
    }
    return w && h ? (float)w / (float)h : 0.0f;
}

uint32_t rl_window_touches(rl_window *w, rl_window_touch *out, uint32_t max)
{
    return w && w->b && w->b->touches ? w->b->touches(w, out, max) : 0;
}

static void deliver_close(struct rl_quit_dispatch d, rl_window *w, uint32_t code)
{
    if (!d.dispatch)
        return;
    if (d.listener)
        d.listener(d.user, w, RL_WINDOW_CLOSE);
    else
        rl_process_exit(code);
    rl_quit_end();
}

void rl_window_emit(rl_window *w, int event)
{
    if (event == RL_WINDOW_CLOSE) {
        deliver_close(rl_quit_begin_close(), w, 0);
        return;
    }
    struct rl_quit_event delivery;
    struct rl_quit_dispatch d = rl_quit_begin_event(&delivery);
    if (d.dispatch) {
        d.listener(d.user, w, event);
        rl_quit_end_event(&delivery);
    }
}

/* Written exactly once before thread creation. Measure grace at the request,
 * not when the watchdog eventually gets scheduled. */
static struct {
    uint64_t deadline_ns;
    uint32_t code;
} g_watchdog;

static uint64_t quit_now_ns(void)
{
#if defined(_WIN32)
    return GetTickCount64() * 1000000ull;
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        rl_quit_stop(g_watchdog.code);
    return (uint64_t)now.tv_sec * 1000000000ull + now.tv_nsec;
#endif
}

static void *quit_force_thread(void *unused)
{
    (void)unused;
    for (;;) {
        uint64_t now = quit_now_ns();
        if (now >= g_watchdog.deadline_ns)
            break;
        uint64_t left = g_watchdog.deadline_ns - now;
#if defined(_WIN32)
        Sleep((DWORD)((left + 999999) / 1000000));
#else
        struct timespec wait = { (time_t)(left / 1000000000), (long)(left % 1000000000) };
        /* Handler time counts too. Retry only interruptions, never a broken clock or sleep. */
        if (nanosleep(&wait, NULL) != 0 && errno != EINTR)
            break;
#endif
    }
    rl_quit_stop(g_watchdog.code);
}

static void quit_arm(uint32_t code, uint32_t ms)
{
    g_watchdog.code = code;
    g_watchdog.deadline_ns = quit_now_ns() + ms * 1000000ull;
    pthread_t t;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0 || pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) != 0 ||
        pthread_create(&t, &attr, quit_force_thread, NULL) != 0)
        rl_quit_stop(code);
    pthread_attr_destroy(&attr);
}

static uint32_t dispatch_request(uint32_t code)
{
    struct rl_quit_dispatch d = rl_quit_begin(code);
    if (d.arm)
        quit_arm(code, d.grace_ms);
    deliver_close(d, NULL, code);
    return d.grace_ms;
}

void rl_quit_request(uint32_t code) { (void)dispatch_request(code); }

#if !defined(_WIN32)

static void *quit_watch(void *p)
{
    rl_thread_name("relift-quit");
    const sigset_t *set = p;
    for (;;) {
        int sig;
        if (sigwait(set, &sig) != 0)
            continue;
        rl_quit_request(128u + (uint32_t)sig);
    }
    return NULL;
}

static sigset_t g_quit_set;
static pthread_once_t g_quit_once = PTHREAD_ONCE_INIT;

static void quit_start(void)
{
    sigemptyset(&g_quit_set);
    sigaddset(&g_quit_set, SIGTERM);
    sigaddset(&g_quit_set, SIGINT);
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    sigset_t old;
    pthread_sigmask(SIG_BLOCK, &g_quit_set, &old);
    if (pthread_create(&t, &attr, quit_watch, &g_quit_set) != 0)
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&attr);
}

void rl_window_quit_on_signals(void) { pthread_once(&g_quit_once, quit_start); }

#else

static BOOL WINAPI quit_console(DWORD type)
{
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && type != CTRL_CLOSE_EVENT)
        return FALSE;
    uint32_t grace = dispatch_request(type == CTRL_C_EVENT ? 130u : 143u);
    if (type == CTRL_CLOSE_EVENT) {
        /* Unlike Ctrl+C/Break, returning from a close handler lets Windows
         * terminate us immediately. Leave the original watchdog in charge,
         * even if this handler only observed someone else's dispatch. */
        WaitForSingleObject(GetCurrentProcess(), grace);
        rl_quit_stop(143u); /* timeout or wait failure; keep the first signal code */
    }
    return TRUE;
}

void rl_window_quit_on_signals(void) { SetConsoleCtrlHandler(quit_console, TRUE); }

#endif

static bool display_available(void)
{
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__FreeBSD__)
    const char *w = getenv("WAYLAND_DISPLAY"), *x = getenv("DISPLAY");
    return (w && *w) || (x && *x);
#else
    return true;
#endif
}

static const rl_window_backend *host_backend(void)
{
#ifdef RL_HOST_VIDEO
    return rl_host_window_backend();
#else
    return NULL;
#endif
}

static const rl_window_backend *wanted(void)
{
    rl_settings_declare_runtime();
    uint32_t v = rl_setting_enum("video");
    if (v == RL_VIDEO_HEADLESS || v == RL_VIDEO_NONE)
        return NULL;
    if (v == RL_VIDEO_OFFSCREEN)
        return rl_offscreen_backend();
    if (v == RL_VIDEO_SDL3) {
        const rl_window_backend *b = g_set ? g_set : host_backend();
        if (!b)
            rl_log(RL_LOG_WARN, "window", "video=sdl3, but this runtime was built without SDL3; running headless");
        return b;
    }
    if (g_set)
        return g_set;
    const rl_window_backend *b = host_backend();
    if (b && !display_available()) {
        rl_log(RL_LOG_INFO, "window", "no display (WAYLAND_DISPLAY and DISPLAY are unset); running headless");
        return NULL;
    }
    return b;
}

typedef struct window_session {
    int (*body)(void *);
    void *arg;
    int result;
    bool done;
} window_session;

static void *session_body(void *p)
{
    rl_thread_name("relift-body");
    window_session *r = p;
    int result = r->body(r->arg);
    r->result = result;
    __atomic_store_n(&r->done, true, __ATOMIC_RELEASE);
    g_up->wake();
    return NULL;
}

static bool session_done(void *p) { return __atomic_load_n(&((window_session *)p)->done, __ATOMIC_ACQUIRE); }

static int window_session_run(int (*body)(void *), void *arg, uintptr_t code)
{
    rl_prefetch prefetch = { 0 };
    if (code)
        rl_prefetch_start(&prefetch, code);
    const rl_window_backend *b = wanted();
    if (b && b->init() != 0) {
        rl_log(RL_LOG_INFO, "window", "%s has no display; running headless", b->name);
        b = NULL;
    }
    if (!b) {
        int rc = body(arg);
        rl_prefetch_stop(&prefetch);
        return rc;
    }
    __atomic_store_n(&g_up, b, __ATOMIC_RELEASE);
    window_session r = { .body = body, .arg = arg };
    pthread_attr_t attr;
    pthread_t t;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, BODY_STACK);
    int rc = pthread_create(&t, &attr, session_body, &r);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        rl_prefetch_stop(&prefetch);
        rl_log(RL_LOG_ERROR, "window", "cannot start the program thread");
        return 1;
    }
    b->run(session_done, &r);
    rl_prefetch_stop(&prefetch);
    pthread_join(t, NULL);
    __atomic_store_n(&g_up, NULL, __ATOMIC_RELEASE);
    return r.result;
}

int rl_window_main(int (*body)(void *arg), void *arg)
{
    return rl_window_main_with_code(body, arg, (uintptr_t)body);
}

int rl_window_main_with_code(int (*body)(void *arg), void *arg, uintptr_t code)
{
    rl_window_quit_on_signals();
    rl_settings_declare_runtime();
    char verr[256];
    if (rl_setting_env_error("video", verr, sizeof verr)) {
        rl_log(RL_LOG_ERROR, "window", "%s", verr);
        return 64;
    }
    return window_session_run(body, arg, code);
}