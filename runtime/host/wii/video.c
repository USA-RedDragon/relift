/** @file video.c
 * @brief CPU RGB888 to a double-buffered libogc XFB. No GX context. */
#include "core.h"
#include <relift/window.h>
#include <gccore.h>
#include <stdlib.h>

static GXRModeObj *mode;
static uint32_t *xfb[2];
static unsigned page;
static rl_window screen;
static rl_window_event_fn *event;
static void *event_user;

void rl_wii_quit(void)
{
    if (event)
        event(event_user, &screen, RL_WINDOW_CLOSE);
}

static rl_window *open_screen(const char *title, uint32_t width, uint32_t height)
{
    (void)title;
    (void)width;
    (void)height;
    VIDEO_Init();
    mode = VIDEO_GetPreferredMode(NULL);
    VIDEO_Configure(mode);
    for (int i = 0; i < 2; i++) {
        xfb[i] = SYS_AllocateFramebuffer(mode);
        if (!xfb[i]) {
            free(xfb[0]);
            return NULL;
        }
        VIDEO_ClearFrameBuffer(mode, xfb[i], COLOR_BLACK);
        DCFlushRange(xfb[i], VIDEO_GetFrameBufferSize(mode));
    }
    page = 0;
    VIDEO_SetNextFramebuffer(xfb[page]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    VIDEO_WaitVSync();
    return &screen;
}

static void close_screen(rl_window *w)
{
    (void)w;
    VIDEO_SetBlack(TRUE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    free(xfb[0]);
    free(xfb[1]);
}

/* One source pixel fills two adjacent luma samples sharing chroma. */
static inline uint32_t pair(int r, int g, int b)
{
    unsigned y = 16 + ((66*r + 129*g + 25*b + 128) >> 8);
    unsigned u = 128 + ((-38*r - 74*g + 112*b + 128) >> 8);
    unsigned v = 128 + ((112*r - 94*g - 18*b + 128) >> 8);
    return y << 24 | u << 16 | y << 8 | v;
}

bool rl_window_present_rgb(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height)
{
    if (w != &screen || !rgb || !mode || width > mode->fbWidth / 2u || height > mode->xfbHeight / 2u)
        return false;
    unsigned stride = VIDEO_PadFramebufferWidth(mode->fbWidth) / 2;
    page ^= 1;
    /* Never modify the page still scanned by VI. If the producer ran slower
     * than retrace the previous flip is already complete; do not wait again. */
    if (VIDEO_GetCurrentFramebuffer() == xfb[page])
        VIDEO_WaitVSync();
    uint32_t *base = xfb[page] + (mode->xfbHeight / 2 - height) * stride;
#ifdef RL_WII_TEST
    static unsigned frame;
    uint32_t hash = 2166136261u;
#endif
    for (unsigned y = 0; y < height; y++) {
        uint32_t *dst = base + 2*y*stride + (mode->fbWidth / 2 - width) / 2;
        for (unsigned x = 0; x < width; x++, rgb += 3) {
#ifdef RL_WII_TEST
            hash = (((hash ^ rgb[0]) * 16777619u ^ rgb[1]) * 16777619u ^ rgb[2]) * 16777619u;
#endif
            dst[x] = dst[x + stride] = pair(rgb[0], rgb[1], rgb[2]);
        }
    }
    DCFlushRange(base, 2 * height * stride * sizeof *base);
    VIDEO_SetNextFramebuffer(xfb[page]);
    VIDEO_Flush();
#ifdef RL_WII_TEST
    printf("RGB %u %08x\n", ++frame, hash);
#endif
    return true;
}

static void present(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t dw, uint32_t dh)
{
    (void)dw;
    (void)dh;
    rl_window_present_rgb(w, rgb, width, height);
}

static const rl_window_backend backend = {.name = "VI", .open = open_screen, .close = close_screen, .present_rgb = present};
const rl_window_backend *rl_window_backend_current(void) { return rl_cartridge_headless() ? NULL : &backend; }
void rl_window_set_events(rl_window_event_fn *fn, void *user) { event = fn; event_user = user; }
int rl_window_main(int (*body)(void *), void *arg) { return body(arg); }
