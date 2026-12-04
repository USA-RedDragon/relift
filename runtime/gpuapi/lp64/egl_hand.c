/**
 * @file egl_hand.c
 * @brief Hand-written EGL thunks of the 64-bit guests. EGL objects are
 * the host's own pointers; an EGLAttrib list is already pointer-sized
 * integers in guest memory. A native display of the X11 platform is the
 * guest's lifted Xlib connection, which the host driver cannot use: a
 * guest that draws to an X11 window needs the Xlib bridge, which is not
 * written yet, so those calls stop the program with a message. The default
 * display, the surfaceless platform and EGL devices work, which is what
 * offscreen rendering uses. eglGetProcAddress gives guest addresses of
 * thunks.
 */
#include "tg64.h"

#include <stdio.h>

/** @brief The EGL soname. */
#define TG64_EGL "libEGL.so.1"

/** @brief EGL constants. */
enum {
    TG64_EGL_PLATFORM_X11 = 0x31D5,
    TG64_EGL_PLATFORM_SURFACELESS = 0x31DD,
    TG64_EGL_PLATFORM_DEVICE = 0x313F,
};

static void *tg64_egl_fn(const char *name)
{
    void *f = tg64_dlsym(TG64_EGL, name, NULL);
    if (!f)
        tg64_fail(name, "missing in the host library " TG64_EGL);
    return f;
}

uint64_t tgh_eglGetDisplay(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t native = tg64_ai(k, 0);
    if (native)
        tg64_fail("eglGetDisplay", "a native X11 display needs the Xlib bridge, which 64-bit guests do not have yet");
    void *d = ((void *(*)(void *))tg64_egl_fn("eglGetDisplay"))(NULL);
    tg64_set_ret(c, (uint64_t)(uintptr_t)d);
    return tg64_end(k);
}

uint64_t tgh_eglGetPlatformDisplay(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint32_t platform = (uint32_t)tg64_ai(k, 0);
    uint64_t native = tg64_ai(k, 1), attrs = tg64_ai(k, 2);
    if (platform == TG64_EGL_PLATFORM_X11)
        tg64_fail("eglGetPlatformDisplay", "a native X11 display needs the Xlib bridge, which 64-bit guests do not have yet");
    if (platform != TG64_EGL_PLATFORM_SURFACELESS && platform != TG64_EGL_PLATFORM_DEVICE && native)
        tg64_fail("eglGetPlatformDisplay", "a native display of a platform the thunks do not convert");
    void *d = ((void *(*)(unsigned, void *, const void *))tg64_egl_fn("eglGetPlatformDisplay"))(
        platform, (void *)(uintptr_t)native, tg64_ptr(k, attrs));
    tg64_set_ret(c, (uint64_t)(uintptr_t)d);
    return tg64_end(k);
}

uint64_t tgh_eglGetProcAddress(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t name = tg64_ai(k, 0);
    const char *n = (const char *)tg64_ptr(k, name);
    void *h = ((void *(*)(const char *))tg64_egl_fn("eglGetProcAddress"))(n);
    uint64_t g = 0;
    if (h && n) {
        g = tg64_guest_symbol(TG64_EGL, n);
        if (!g)
            g = tg64_guest_symbol("libGL.so.1", n);
        if (!g)
            fprintf(stderr, "relift: eglGetProcAddress: %s has no thunk; the guest gets NULL\n", n);
    }
    tg64_set_ret(c, g);
    return tg64_end(k);
}
