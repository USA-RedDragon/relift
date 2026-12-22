/**
 * @file hostlib_stub.c
 * @brief The two host library calls tg.c makes, for the harnesses that link tg.c without the runtime core.
 */
#include "../tg64.h"
#include "hostlib.h"
#include <relift/settings.h>
#include <relift/window.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <string.h>

bool gl64_capture_window, gl64_reject_frame, gl64_reject_open;
uint32_t gl64_fallback_height;
unsigned gl64_presented_count;
uint8_t gl64_presented_pixel[4];

void *rl_hostlib_open(const char *const *names)
{
    for (; names && *names; names++) {
        void *lib = dlopen(*names, RTLD_NOW | RTLD_LOCAL);
        if (lib)
            return lib;
    }
    return NULL;
}

void *rl_hostlib_sym(void *lib, const char *name) { return lib ? dlsym(lib, name) : NULL; }

static rl_window *test_open(const char *title, uint32_t w, uint32_t h)
{
    (void)title;
    return !gl64_reject_open && w && h ? (rl_window *)&gl64_presented_count : NULL;
}

static void test_close(rl_window *window) { (void)window; }

const rl_window_backend *rl_window_backend_current(void)
{
    static const rl_window_backend stub = {.name = "test", .open = test_open, .close = test_close};
    return gl64_capture_window ? &stub : NULL;
}

bool rl_window_present_rgb(rl_window *window, const uint8_t *rgb, uint32_t w, uint32_t h)
{
    if (window != (rl_window *)&gl64_presented_count || !w || !h || gl64_reject_frame)
        return false;
    gl64_presented_count++;
    memcpy(gl64_presented_pixel, rgb, 3);
    gl64_presented_pixel[3] = 255;
    return true;
}

uint32_t rl_render_resolution_lines(void) { return gl64_fallback_height; }
