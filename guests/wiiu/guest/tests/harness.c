/**
 * @file harness.c
 * @brief The end-to-end harness of the Wii U tests: runs the lifted unit on
 * the load image argv[1] names and exits with the program's status.
 */
#include "wiiu.h"
#include <relift/screens.h>

#include <string.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
#include <unistd.h>
#endif

extern const rl_unit rl_unit_wiiu;

static rl_window window, second_window;
static bool reported, opened_second, drew_tv, drew_drc;
static rl_window_backend capture_backend;
static bool rgb_only_after_copy, close_after_present;
static unsigned physical_opens;

static uint32_t mock_physical_count(void) { return 0; }
static rl_window *open_physical_capture(uint32_t index)
{
    (void)index;
    ++physical_opens;
    opened_second = true;
    second_window.b = &capture_backend;
    return &second_window;
}

static struct rl_present *mock_presenter(rl_window *win)
{
    static max_align_t token;
    return rgb_only_after_copy && win == &window && !opened_second ? (struct rl_present *)&token : NULL;
}

static rl_window *open_capture(const char *title, uint32_t w, uint32_t h)
{
    (void)title; (void)w; (void)h;
    window.b = &capture_backend;
    return &window;
}

static rl_window *open_second_capture(const char *title, uint32_t w, uint32_t h)
{
    opened_second = strstr(title, "GamePad") && w == 854 && h == 480;
    second_window.extra = true;
    second_window.b = &capture_backend;
    return &second_window;
}

static void capture_size(rl_window *w, uint32_t *width, uint32_t *height)
{
    (void)w;
    *width = 720;
    *height = 1280;
}

static void capture(rl_window *win, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t sw, uint32_t sh)
{
    if (rgb_only_after_copy) {
        if (win == &second_window && w == 854 && h == 480 && sw == w && sh == h) {
            const uint8_t *a = rgb + ((size_t)(h / 2) * w + w / 4) * 3;
            const uint8_t *b = rgb + ((size_t)(h / 2) * w + w * 3 / 4) * 3;
            if (memcmp(a, b, 3) && (a[0] || a[1] || a[2]) && (b[0] || b[1] || b[2])) {
                puts("GX2 RGB-only GamePad received distinct GPU-drawn colors");
                fflush(stdout);
            }
        }
        return;
    }
    if (opened_second) {
        if (win == &window && w == 1280 && h == 720 && sw == w && sh == h)
            drew_tv = memcmp(rgb, "\0\0\377", 3) == 0;
        if (win == &second_window && win->extra && w == 854 && h == 480 && sw == w && sh == h)
            drew_drc = memcmp(rgb, "\377\0\0", 3) == 0;
        if (drew_tv && drew_drc && !reported) {
            puts("GX2 presenter: distinct blue TV and red GamePad windows");
            fflush(stdout);
            reported = true;
            if (close_after_present) {
                puts("Closing TV while the guest is still running");
                fflush(stdout);
                rl_window_emit(&window, RL_WINDOW_CLOSE);
            }
        }
        return;
    }
    static const rl_screens_place tv = {true, 0, 0, 1280, 720};
    static const rl_screens_place drc = {true, 213, 720, 854, 480};
    const rl_screens_picture *layout = rl_screens_last_plan(0);
    bool correct = layout && w == 1280 && h == 1200 && sw == w && sh == h &&
        layout->place[0].shown && layout->place[0].x == tv.x && layout->place[0].y == tv.y &&
        layout->place[0].w == tv.w && layout->place[0].h == tv.h &&
        layout->place[1].shown && layout->place[1].x == drc.x && layout->place[1].y == drc.y &&
        layout->place[1].w == drc.w && layout->place[1].h == drc.h &&
        memcmp(rgb, "\0\0\377", 3) == 0 &&
        memcmp(rgb + ((size_t)drc.y * w + drc.x) * 3, "\377\0\0", 3) == 0;
    if (correct && !physical_opens && !reported) {
        puts("GX2 presenter: blue 1280x720 TV and red 854x480 DRC");
        fflush(stdout);
        reported = true;
    }
}

static pthread_mutex_t capture_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t capture_wake = PTHREAD_COND_INITIALIZER;
static void run_capture(bool (*done)(void *), void *user)
{
    pthread_mutex_lock(&capture_lock);
    while (!done(user))
        pthread_cond_wait(&capture_wake, &capture_lock);
    pthread_mutex_unlock(&capture_lock);
}

static void wake_capture(void)
{
    pthread_mutex_lock(&capture_lock);
    pthread_cond_signal(&capture_wake);
    pthread_mutex_unlock(&capture_lock);
}

static int init_capture(void) { return 0; }
static void close_capture(rl_window *w) { (void)w; }
static rl_window_backend capture_backend = {
    .name = "GX2 scan capture", .init = init_capture, .run = run_capture, .wake = wake_capture,
    .open = open_capture, .close = close_capture, .open_secondary = open_second_capture,
    .size = capture_size, .present_rgb = capture,
};

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    size_t cap = 1u << 24, len = 0;
    uint8_t *b = malloc(cap);
    if (!b)
        return 2;
    size_t n;
    while ((n = fread(b + len, 1, cap - len, f)) > 0)
        len += n;
    fclose(f);
    const char *mode = getenv("RELIFT_WIIU_TEST_SCREENS");
    if (mode) {
        if (!strcmp(mode, "physical")) {
            capture_backend.open_secondary = NULL;
            capture_backend.display_count = mock_physical_count;
            capture_backend.open_display = open_physical_capture;
        } else if (!strcmp(mode, "rgb-only")) {
            rgb_only_after_copy = true;
            capture_backend.presenter = mock_presenter;
        }
#ifndef _WIN32
        else if (!strcmp(mode, "close")) {
            close_after_present = true;
            alarm(8);
        }
#endif
        rl_window_set_backend(&capture_backend);
    }
    int rc = rl_wiiu_main_with_args(&rl_unit_wiiu, b, len, argc, argv);
    free(b);
    return rc;
}
