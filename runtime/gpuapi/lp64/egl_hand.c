/**
 * @file egl_hand.c
 * @brief Hand-written EGL thunks of the 64-bit guests. EGL objects are
 * the host's own pointers; an EGLAttrib list is already pointer-sized
 * integers in guest memory.
 *
 * The display is relift's own, never a connection the guest made: the
 * guest's X11 Display (its lifted Xlib connection) and its window ids
 * mean nothing to the host driver, so every display request, whatever its
 * platform and native display, gives relift's display (the surfaceless
 * platform when the host has it, else the host's default). A window
 * surface of the guest is a host pbuffer of relift's window size
 * (present.c); eglSwapBuffers reads the frame back and shows it in
 * relift's window when the run has one, and does nothing more for a
 * headless run. A window-capable config is a pbuffer-capable config of the
 * host. eglGetProcAddress gives guest addresses of thunks.
 */
#include "tg64.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/** @brief The EGL soname. */
#define TG64_EGL "libEGL.so.1"

/** @brief EGL constants. */
enum {
    TG64_EGL_PLATFORM_SURFACELESS = 0x31DD,
    TG64_EGL_PLATFORM_X11 = 0x31D5,
    /** @brief XWindowAttributes on LP64: width and height are the ints at 8 and 12; the whole is 136 bytes. */
    TG64_XWA_SIZE = 256,
    TG64_EGL_SURFACE_TYPE = 0x3033,
    TG64_EGL_NONE = 0x3038,
    TG64_EGL_WIDTH = 0x3057,
    TG64_EGL_HEIGHT = 0x3056,
    TG64_EGL_PBUFFER_BIT = 1,
    TG64_EGL_WINDOW_BIT = 4,
    TG64_GL_RGBA = 0x1908,
    TG64_GL_UNSIGNED_BYTE = 0x1401,
    TG64_CONFIG_ATTRS = 128,
};

/** @brief A window surface of the guest: the host pbuffer, relift's window for it (NULL headless) and the size. */
typedef struct tg64_wsurf {
    void *surface;
    void *window;
    uint32_t w, h;
} tg64_wsurf;

static tg64_wsurf tg64_wsurfs[32];
static pthread_mutex_t tg64_wlock = PTHREAD_MUTEX_INITIALIZER;

static void *tg64_egl_fn(const char *name)
{
    void *f = tg64_dlsym(TG64_EGL, name, NULL);
    if (!f)
        tg64_fail(name, "missing in the host library " TG64_EGL);
    return f;
}

/** @brief relift's display: the surfaceless platform when the host has it, else the host's default. */
static void *tg64_relift_display(void)
{
    static void *d;
    static pthread_mutex_t once = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&once);
    if (!d) {
        void *(*plat)(unsigned, void *, const void *) = (void *(*)(unsigned, void *, const void *))tg64_dlsym(TG64_EGL, "eglGetPlatformDisplay", NULL);
        if (plat)
            d = plat(TG64_EGL_PLATFORM_SURFACELESS, NULL, NULL);
        if (!d)
            d = ((void *(*)(void *))tg64_egl_fn("eglGetDisplay"))(NULL);
    }
    pthread_mutex_unlock(&once);
    return d;
}

/** @brief The guest's X11 Display the guest gave EGL (a guest address), 0 for none: its windows' sizes come from it. */
static uint64_t tg64_x_display;

uint64_t tgh_eglGetDisplay(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    if (tg64_ai(k, 0))
        __atomic_store_n(&tg64_x_display, tg64_ai(k, 0), __ATOMIC_RELEASE);
    tg64_set_ret(c, (uint64_t)(uintptr_t)tg64_relift_display());
    return tg64_end(k);
}

uint64_t tgh_eglGetPlatformDisplay(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    if (tg64_ai(k, 0) == TG64_EGL_PLATFORM_X11 && tg64_ai(k, 1))
        __atomic_store_n(&tg64_x_display, tg64_ai(k, 1), __ATOMIC_RELEASE);
    tg64_set_ret(c, (uint64_t)(uintptr_t)tg64_relift_display());
    return tg64_end(k);
}

uint64_t tgh_eglChooseConfig(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *dpy = (void *)(uintptr_t)tg64_ai(k, 0);
    const int32_t *in = tg64_ptr(k, tg64_ai(k, 1));
    void *configs = tg64_ptr(k, tg64_ai(k, 2));
    int32_t size = (int32_t)tg64_ai(k, 3);
    void *num = tg64_ptr(k, tg64_ai(k, 4));
    /* EGL_SURFACE_TYPE defaults to EGL_WINDOW_BIT, which relift serves with pbuffers: a list without it (or no
     * list) asks for pbuffer configs, as an explicit window request does. */
    int32_t *attrs = tg64_alloc(k, 4 * (2 * TG64_CONFIG_ATTRS + 4));
    unsigned i = 0;
    bool typed = false;
    while (in && in[i] != TG64_EGL_NONE && i < 2 * TG64_CONFIG_ATTRS) {
        attrs[i] = in[i];
        attrs[i + 1] = in[i + 1];
        if (in[i] == TG64_EGL_SURFACE_TYPE) {
            typed = true;
            if (in[i + 1] & TG64_EGL_WINDOW_BIT)
                attrs[i + 1] = (in[i + 1] & ~TG64_EGL_WINDOW_BIT) | TG64_EGL_PBUFFER_BIT;
        }
        i += 2;
    }
    if (!typed) {
        attrs[i++] = TG64_EGL_SURFACE_TYPE;
        attrs[i++] = TG64_EGL_PBUFFER_BIT;
    }
    attrs[i] = TG64_EGL_NONE;
    uint32_t r = ((uint32_t(*)(void *, const void *, void *, int32_t, void *))tg64_egl_fn("eglChooseConfig"))(dpy, attrs, configs, size, num);
    tg64_set_ret(c, (uint64_t)r);
    return tg64_end(k);
}

uint64_t tgh_eglGetConfigAttrib(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t attr = (int32_t)tg64_ai(k, 2);
    int32_t *value = tg64_ptr(k, tg64_ai(k, 3));
    uint32_t r = ((uint32_t(*)(void *, void *, int32_t, int32_t *))tg64_egl_fn("eglGetConfigAttrib"))(
        (void *)(uintptr_t)tg64_ai(k, 0), (void *)(uintptr_t)tg64_ai(k, 1), attr, value);
    if (r && value && attr == TG64_EGL_SURFACE_TYPE && (*value & TG64_EGL_PBUFFER_BIT))
        *value |= TG64_EGL_WINDOW_BIT;
    tg64_set_ret(c, (uint64_t)r);
    return tg64_end(k);
}

/**
 * @brief The size of the guest's X window xwin, asked of the guest's own lifted libX11 (XGetWindowAttributes) on the
 * display the guest gave EGL; 0 by 0 when there is none to ask.
 */
static void tg64_x_window_size(tg64_call *k, uint64_t xwin, uint32_t *w, uint32_t *h)
{
    uint64_t dpy = __atomic_load_n(&tg64_x_display, __ATOMIC_ACQUIRE);
    uint64_t fn = tg64_guest_symbol("libX11.so.6", "XGetWindowAttributes");
    if (!dpy || !xwin || !fn) {
        fprintf(stderr, "relift: eglCreateWindowSurface: the size of X window 0x%llx is not known (display %s, "
                        "XGetWindowAttributes %s)\n",
                (unsigned long long)xwin, dpy ? "given" : "not given", fn ? "found" : "not found");
        return;
    }
    uint64_t at = tg64_guest_alloc(TG64_XWA_SIZE);
    if (!at)
        return;
    const uint64_t args[3] = {dpy, xwin, at};
    if (tg64_guest_call(k, fn, args, 3)) {
        int32_t x, y;
        memcpy(&x, k->mem + at + 8, 4);
        memcpy(&y, k->mem + at + 12, 4);
        if (x > 0 && y > 0 && x <= 16384 && y <= 16384)
            *w = (uint32_t)x, *h = (uint32_t)y;
    }
    tg64_guest_free(at, TG64_XWA_SIZE);
}

/** @brief Makes the guest's window surface for X window xwin: a host pbuffer of that window's size. */
static void *tg64_window_surface(tg64_call *k, void *dpy, void *cfg, uint64_t xwin)
{
    uint32_t w = 0, h = 0;
    tg64_x_window_size(k, xwin, &w, &h);
    void *win = tg64_present_open(&w, &h);
    const int32_t attrs[] = {TG64_EGL_WIDTH, (int32_t)w, TG64_EGL_HEIGHT, (int32_t)h, TG64_EGL_NONE};
    void *s = ((void *(*)(void *, void *, const int32_t *))tg64_egl_fn("eglCreatePbufferSurface"))(dpy, cfg, attrs);
    if (!s) {
        tg64_present_close(win);
        return NULL;
    }
    pthread_mutex_lock(&tg64_wlock);
    unsigned i = 0;
    while (i < 32 && tg64_wsurfs[i].surface)
        i++;
    if (i == 32) {
        pthread_mutex_unlock(&tg64_wlock);
        tg64_fail("eglCreateWindowSurface", "too many window surfaces");
    }
    tg64_wsurfs[i] = (tg64_wsurf){s, win, w, h};
    pthread_mutex_unlock(&tg64_wlock);
    return s;
}

uint64_t tgh_eglCreateWindowSurface(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *s = tg64_window_surface(k, (void *)(uintptr_t)tg64_ai(k, 0), (void *)(uintptr_t)tg64_ai(k, 1), tg64_ai(k, 2));
    tg64_set_ret(c, (uint64_t)(uintptr_t)s);
    return tg64_end(k);
}

/** @brief The platform form takes a pointer to the native window (for X11, to its Window). */
uint64_t tgh_eglCreatePlatformWindowSurface(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t p = tg64_ai(k, 2), xwin = 0;
    if (p)
        memcpy(&xwin, mem + p, 8);
    void *s = tg64_window_surface(k, (void *)(uintptr_t)tg64_ai(k, 0), (void *)(uintptr_t)tg64_ai(k, 1), xwin);
    tg64_set_ret(c, (uint64_t)(uintptr_t)s);
    return tg64_end(k);
}

uint64_t tgh_eglDestroySurface(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *s = (void *)(uintptr_t)tg64_ai(k, 1);
    pthread_mutex_lock(&tg64_wlock);
    for (unsigned i = 0; i < 32; i++)
        if (tg64_wsurfs[i].surface == s) {
            tg64_present_close(tg64_wsurfs[i].window);
            tg64_wsurfs[i] = (tg64_wsurf){0};
        }
    pthread_mutex_unlock(&tg64_wlock);
    uint32_t r = ((uint32_t(*)(void *, void *))tg64_egl_fn("eglDestroySurface"))((void *)(uintptr_t)tg64_ai(k, 0), s);
    tg64_set_ret(c, (uint64_t)r);
    return tg64_end(k);
}

uint64_t tgh_eglSwapBuffers(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *s = (void *)(uintptr_t)tg64_ai(k, 1);
    tg64_wsurf ws = {0};
    pthread_mutex_lock(&tg64_wlock);
    for (unsigned i = 0; i < 32; i++)
        if (tg64_wsurfs[i].surface == s)
            ws = tg64_wsurfs[i];
    pthread_mutex_unlock(&tg64_wlock);
    uint32_t r = 1;
    if (ws.surface && ws.window) {
        void (*read)(int, int, int, int, unsigned, unsigned, void *) =
            (void (*)(int, int, int, int, unsigned, unsigned, void *))tg64_dlsym("libGL.so.1", "glReadPixels", "glXGetProcAddressARB");
        if (read) {
            uint8_t *rgba = tg64_alloc(k, (size_t)ws.w * ws.h * 4);
            read(0, 0, (int)ws.w, (int)ws.h, TG64_GL_RGBA, TG64_GL_UNSIGNED_BYTE, rgba);
            tg64_present(ws.window, rgba, ws.w, ws.h);
        }
    }
    tg64_set_ret(c, (uint64_t)r);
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
