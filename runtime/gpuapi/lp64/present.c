/**
 * @file present.c
 * @brief relift's window for the 64-bit guests' window surfaces: opened on
 * relift's window backend when the run has one, shown by RGB frames.
 */
#include "tg64.h"

#include <relift/settings.h>
#include <relift/window.h>

#include <limits.h>
#include <stdlib.h>

typedef struct tg64_window {
    const rl_window_backend *backend;
    rl_window *native;
    uint8_t *rgb;
    uint32_t w, h;
} tg64_window;

bool tg64_present_open(uint32_t *w, uint32_t *h, void **out)
{
    *out = NULL;
    if (!*w || !*h) {
        uint32_t lines = rl_render_resolution_lines();
        if (!lines)
            lines = 480;
        uint64_t width = (uint64_t)lines * 4 / 3;
        if (width > INT_MAX || lines > INT_MAX)
            return false;
        *w = (uint32_t)width;
        *h = lines;
    }
    const rl_window_backend *b = rl_window_backend_current();
    if (!b)
        return true;
    if (*w > INT_MAX || *h > INT_MAX || SIZE_MAX / 3 / *w < *h)
        return false;
    tg64_window *window = calloc(1, sizeof *window);
    if (!window)
        return false;
    window->backend = b;
    window->w = *w;
    window->h = *h;
    window->rgb = malloc((size_t)*w * *h * 3);
    if (window->rgb && b->open)
        window->native = rl_window_open_rgb(b, "relift", *w, *h);
    if (!window->native) {
        free(window->rgb);
        free(window);
        return false;
    }
    *out = window;
    return true;
}

bool tg64_present(void *window, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    tg64_window *out = window;
    if (!out || !rgba || out->w != w || out->h != h)
        return false;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *src = rgba + 4 * (size_t)w * (h - 1 - y);
        uint8_t *dst = out->rgb + 3 * (size_t)w * y;
        for (uint32_t x = 0; x < w; x++) {
            dst[3 * x] = src[4 * x];
            dst[3 * x + 1] = src[4 * x + 1];
            dst[3 * x + 2] = src[4 * x + 2];
        }
    }
    return rl_window_present_rgb(out->native, out->rgb, w, h);
}

void tg64_present_close(void *window)
{
    tg64_window *out = window;
    if (!out)
        return;
    out->backend->close(out->native);
    free(out->rgb);
    free(out);
}
