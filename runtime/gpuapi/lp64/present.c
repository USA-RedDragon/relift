/**
 * @file present.c
 * @brief relift's window for the 64-bit guests' window surfaces: opened on
 * relift's window backend when the run has one, shown by RGB frames.
 */
#include "tg64.h"

#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>

void *tg64_present_open(uint32_t *w, uint32_t *h)
{
    if (!*w || !*h) {
        unsigned x = 640, y = 480;
        const char *s = getenv("RELIFT_GL_SIZE");
        if (s && sscanf(s, "%ux%u", &x, &y) != 2)
            x = 640, y = 480;
        *w = x;
        *h = y;
    }
    uint32_t x = *w, y = *h;
    const rl_window_backend *b = rl_window_backend_current();
    return b ? (void *)b->open("relift", x, y) : NULL;
}

void tg64_present(void *window, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    uint8_t *rgb = malloc((size_t)w * h * 3);
    if (!rgb)
        return;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *src = rgba + 4 * (size_t)w * (h - 1 - y);
        uint8_t *dst = rgb + 3 * (size_t)w * y;
        for (uint32_t x = 0; x < w; x++) {
            dst[3 * x] = src[4 * x];
            dst[3 * x + 1] = src[4 * x + 1];
            dst[3 * x + 2] = src[4 * x + 2];
        }
    }
    rl_window_present_rgb(window, rgb, w, h);
    free(rgb);
}

void tg64_present_close(void *window)
{
    const rl_window_backend *b = rl_window_backend_current();
    if (window && b)
        b->close(window);
}
