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
#include <stdlib.h>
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
    void *f = tg64_dlsym(TG64_EGL, name, "eglGetProcAddress");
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

/**
 * @brief RELIFT_GL_DUMP=<folder>[:<every>] writes every <every>th (default 1) frame a window surface presents as
 * <folder>/frame-<n>.ppm (a debugging aid: a headless run has no window to look at).
 */
static void tg64_dump_frame(const uint8_t *rgba, uint32_t w, uint32_t h)
{
    static const char *dir;
    static unsigned every = 1;
    static int init;
    static uint64_t frame;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (!init) {
        init = 1;
        const char *e = getenv("RELIFT_GL_DUMP");
        if (e) {
            static char buf[1024];
            snprintf(buf, sizeof buf, "%s", e);
            char *colon = strrchr(buf, ':');
            if (colon && atoi(colon + 1) > 0) {
                every = (unsigned)atoi(colon + 1);
                *colon = 0;
            }
            dir = buf;
        }
    }
    uint64_t n = frame++;
    pthread_mutex_unlock(&lock);
    if (!dir || n % every)
        return;
    char path[1200];
    snprintf(path, sizeof path, "%s/frame-%06llu.ppm", dir, (unsigned long long)n);
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            fwrite(rgba + 4 * ((size_t)w * (h - 1 - y) + x), 1, 3, f);
    fclose(f);
}

/** @brief Shows the frame of host surface s in relift's window when it is a guest window surface with one. */
static void tg64_swap_surface(tg64_call *k, void *s)
{
    tg64_wsurf ws = {0};
    pthread_mutex_lock(&tg64_wlock);
    for (unsigned i = 0; i < 32; i++)
        if (tg64_wsurfs[i].surface == s)
            ws = tg64_wsurfs[i];
    pthread_mutex_unlock(&tg64_wlock);
    if (ws.surface && (ws.window || getenv("RELIFT_GL_DUMP"))) {
        void (*read)(int, int, int, int, unsigned, unsigned, void *) =
            (void (*)(int, int, int, int, unsigned, unsigned, void *))tg64_dlsym("libGL.so.1", "glReadPixels", "glXGetProcAddressARB");
        if (read) {
            uint8_t *rgba = tg64_alloc(k, (size_t)ws.w * ws.h * 4);
            read(0, 0, (int)ws.w, (int)ws.h, TG64_GL_RGBA, TG64_GL_UNSIGNED_BYTE, rgba);
            tg64_dump_frame(rgba, ws.w, ws.h);
            if (ws.window)
                tg64_present(ws.window, rgba, ws.w, ws.h);
        }
    }
}

uint64_t tgh_eglSwapBuffers(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_swap_surface(k, (void *)(uintptr_t)tg64_ai(k, 1));
    tg64_set_ret(c, 1);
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

/* The EGL extensions' entry points that touch relift's display, window surfaces, presentation or descriptors take
 * the same paths as their core forms; the rest are generated. */

uint64_t tgh_eglGetPlatformDisplayEXT(rl_ctx *c, uint8_t *mem) { return tgh_eglGetPlatformDisplay(c, mem); }

uint64_t tgh_eglCreatePlatformWindowSurfaceEXT(rl_ctx *c, uint8_t *mem) { return tgh_eglCreatePlatformWindowSurface(c, mem); }

/** @brief The damage rectangles only say what changed; the whole frame is read back and shown, which is exact. */
uint64_t tgh_eglSwapBuffersWithDamageEXT(rl_ctx *c, uint8_t *mem) { return tgh_eglSwapBuffers(c, mem); }
uint64_t tgh_eglSwapBuffersWithDamageKHR(rl_ctx *c, uint8_t *mem) { return tgh_eglSwapBuffers(c, mem); }

/** @brief A locked surface's bitmap is host memory outside the guest window; a copy could not stay in step with it. */
uint64_t tgh_eglLockSurfaceKHR(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    tg64_fail("eglLockSurfaceKHR", "a locked surface's bitmap is host memory the guest cannot address");
}

/** @brief The w-byte (4 or 8) attribute word at p, sign-extended. */
static int64_t tg64_egl_word(const uint8_t *p, unsigned w)
{
    return w == 4 ? (int64_t)(int32_t)tg_ld(p, 4) : (int64_t)tg_ld(p, 8);
}

/** @brief The attribute names whose values are file descriptors (EGL_EXT_image_dma_buf_import, its plane 3). */
static bool tg64_egl_fd_attr(int64_t a)
{
    return a == 0x3272 || a == 0x3275 || a == 0x3278 || a == 0x3440;
}

/**
 * @brief The attribute list at guest address g (count-word pairs of width w, ended by EGL_NONE) copied for the host,
 * with every descriptor value turned from the guest's into the host's; NULL for NULL.
 */
static void *tg64_egl_attrs_fd(tg64_call *k, uint64_t g, unsigned w, const char *fn)
{
    if (!g)
        return NULL;
    size_t n = 0;
    while (n < 4096 && tg64_egl_word(k->mem + g + w * n, w) != TG64_EGL_NONE)
        n += 2;
    if (n >= 4096)
        tg64_fail(fn, "an attribute list without EGL_NONE");
    uint8_t *h = tg64_alloc(k, (n + 1) * w);
    memcpy(h, k->mem + g, (n + 1) * w);
    for (size_t i = 0; i < n; i += 2) {
        int64_t a = tg64_egl_word(h + w * i, w);
        if (tg64_egl_fd_attr(a)) {
            int fd = tg64_host_fd((int)tg64_egl_word(h + w * (i + 1), w));
            if (fd < 0)
                tg64_fail(fn, "a dma-buf attribute names no open descriptor");
            tg_st(h + w * (i + 1), w, (uint64_t)(int64_t)fd);
        }
    }
    return h;
}

/** @brief eglCreateImage (EGLAttrib list) and eglCreateImageKHR (EGLint list): dpy, ctx, target, buffer, attribs. */
static uint64_t tg64_egl_image(rl_ctx *c, uint8_t *mem, const char *fn, unsigned w)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *attrs = tg64_egl_attrs_fd(k, tg64_ai(k, 4), w, fn);
    void *r = ((void *(*)(void *, void *, uint32_t, void *, const void *))tg64_egl_fn(fn))(
        (void *)(uintptr_t)tg64_ai(k, 0), (void *)(uintptr_t)tg64_ai(k, 1), (uint32_t)tg64_ai(k, 2),
        (void *)(uintptr_t)tg64_ai(k, 3), attrs);
    tg64_set_ret(c, (uint64_t)(uintptr_t)r);
    return tg64_end(k);
}

uint64_t tgh_eglCreateImage(rl_ctx *c, uint8_t *mem) { return tg64_egl_image(c, mem, "eglCreateImage", 8); }
uint64_t tgh_eglCreateImageKHR(rl_ctx *c, uint8_t *mem) { return tg64_egl_image(c, mem, "eglCreateImageKHR", 4); }

uint64_t tgh_eglCreateStreamFromFileDescriptorKHR(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int fd = tg64_host_fd((int)tg64_ai(k, 1));
    void *r = fd < 0 ? NULL
                     : ((void *(*)(void *, int))tg64_egl_fn("eglCreateStreamFromFileDescriptorKHR"))(
                           (void *)(uintptr_t)tg64_ai(k, 0), fd);
    tg64_set_ret(c, (uint64_t)(uintptr_t)r);
    return tg64_end(k);
}

/** @brief The descriptor the driver makes is the guest's: it gets a guest descriptor for it. */
uint64_t tgh_eglGetStreamFileDescriptorKHR(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int h = ((int (*)(void *, void *))tg64_egl_fn("eglGetStreamFileDescriptorKHR"))((void *)(uintptr_t)tg64_ai(k, 0),
                                                                                    (void *)(uintptr_t)tg64_ai(k, 1));
    int g = h < 0 ? -1 : tg64_guest_fd(h);
    tg64_set_ret(c, (uint64_t)(uint32_t)g);
    return tg64_end(k);
}

/*
 * EGL_KHR_debug: the driver calls the callback on the thread of the EGL call that failed, so a message reaches the
 * guest callback at once, on that guest thread. Object and thread labels are the guest's own values, passed through.
 */
static uint64_t tg64_egl_dbg_fn;

static void tg64_egl_dbg_tramp(uint32_t error, const char *command, int32_t type, void *thread_label, void *object_label,
                               const char *message)
{
    uint64_t fn = __atomic_load_n(&tg64_egl_dbg_fn, __ATOMIC_ACQUIRE);
    tg64_call *k = tg64_current();
    if (!fn)
        return;
    if (!k)
        tg64_fail("eglDebugMessageControlKHR", "a debug message on a thread with no guest EGL call");
    size_t nc = command ? strlen(command) + 1 : 0, nm = message ? strlen(message) + 1 : 0;
    uint64_t gc = nc ? tg64_guest_alloc(nc) : 0, gm = nm ? tg64_guest_alloc(nm) : 0;
    if (gc)
        memcpy(k->mem + gc, command, nc);
    if (gm)
        memcpy(k->mem + gm, message, nm);
    const uint64_t args[6] = {error, gc, (uint64_t)(uint32_t)type, (uint64_t)(uintptr_t)thread_label,
                              (uint64_t)(uintptr_t)object_label, gm};
    tg64_guest_call(k, fn, args, 6);
    if (gc)
        tg64_guest_free(gc, nc);
    if (gm)
        tg64_guest_free(gm, nm);
}

uint64_t tgh_eglDebugMessageControlKHR(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t gfn = tg64_ai(k, 0);
    const void *attrs = tg64_ptr(k, tg64_ai(k, 1));
    int32_t r = ((int32_t (*)(void *, const void *))tg64_egl_fn("eglDebugMessageControlKHR"))(
        gfn ? (void *)tg64_egl_dbg_tramp : NULL, attrs);
    if (r == 0x3000) /* EGL_SUCCESS */
        __atomic_store_n(&tg64_egl_dbg_fn, gfn, __ATOMIC_RELEASE);
    tg64_set_ret(c, (uint64_t)(uint32_t)r);
    return tg64_end(k);
}

/** @brief eglQueryDebugKHR: the callback the guest set, not relift's trampoline. */
uint64_t tgh_eglQueryDebugKHR(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t attr = (int32_t)tg64_ai(k, 0);
    uint64_t out = tg64_ai(k, 1);
    int64_t v = 0;
    uint32_t r = ((uint32_t (*)(int32_t, int64_t *))tg64_egl_fn("eglQueryDebugKHR"))(attr, &v);
    if (r && attr == 0x33B8 /* EGL_DEBUG_CALLBACK_KHR */)
        v = (int64_t)(v ? __atomic_load_n(&tg64_egl_dbg_fn, __ATOMIC_ACQUIRE) : 0);
    if (r && out)
        tg_st(mem + out, 8, (uint64_t)v);
    tg64_set_ret(c, (uint64_t)r);
    return tg64_end(k);
}

/*
 * GLX over the host's EGL. A program that opens its GL context through GLX (SFML) runs on the same display and
 * pbuffers as one that uses EGL: a GLXContext is the host's EGLContext, a GLX drawable (the guest's X window) gets a
 * window surface as eglCreateWindowSurface makes it, and glXSwapBuffers reads the frame back into relift's window. The
 * visual and attribute answers describe the one format relift serves, RGBA 8888 with a 24-bit depth and 8-bit stencil
 * buffer, double buffered.
 */
enum {
    TG64_GLX_USE_GL = 1,
    TG64_GLX_BUFFER_SIZE = 2,
    TG64_GLX_LEVEL = 3,
    TG64_GLX_RGBA = 4,
    TG64_GLX_DOUBLEBUFFER = 5,
    TG64_GLX_STEREO = 6,
    TG64_GLX_AUX_BUFFERS = 7,
    TG64_GLX_RED_SIZE = 8,
    TG64_GLX_GREEN_SIZE = 9,
    TG64_GLX_BLUE_SIZE = 10,
    TG64_GLX_ALPHA_SIZE = 11,
    TG64_GLX_DEPTH_SIZE = 12,
    TG64_GLX_STENCIL_SIZE = 13,
    TG64_GLX_SAMPLE_BUFFERS = 100000,
    TG64_GLX_SAMPLES = 100001,
    TG64_GLX_BAD_ATTRIBUTE = 2,
    TG64_EGL_OPENGL_API = 0x30A2,
    TG64_EGL_OPENGL_BIT = 8,
    TG64_EGL_RENDERABLE_TYPE = 0x3040,
    TG64_EGL_RED_SIZE = 0x3024,
    TG64_EGL_GREEN_SIZE = 0x3023,
    TG64_EGL_BLUE_SIZE = 0x3022,
    TG64_EGL_ALPHA_SIZE = 0x3021,
    TG64_EGL_DEPTH_SIZE = 0x3025,
    TG64_EGL_STENCIL_SIZE = 0x3026,
    TG64_EGL_DRAW = 0x3059,
    /** @brief Xlib: XVisualInfo on LP64 is 64 bytes, depth at 20 and class at 24; TrueColor is 4. */
    TG64_XVI_SIZE = 64,
    TG64_XVI_DEPTH = 20,
    TG64_XVI_CLASS = 24,
    TG64_X_TRUECOLOR = 4,
    TG64_X_VISUAL_SCREEN_MASK = 2,
    TG64_X_VISUAL_DEPTH_MASK = 4,
    TG64_X_VISUAL_CLASS_MASK = 8,
    TG64_GLX_TABLE = 32,
};

/** @brief The host context a GLXContext names and the config its surfaces are made with. */
typedef struct tg64_glx_surf {
    uint64_t xwin;
    void *surface;
} tg64_glx_surf;

static tg64_glx_surf tg64_glx_surfs[TG64_GLX_TABLE];
static void *tg64_glx_config;
static pthread_mutex_t tg64_glx_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief The one config GLX serves: a pbuffer-capable OpenGL config of RGBA 8888, 24-bit depth and 8-bit stencil. */
static void *tg64_glx_cfg(void)
{
    pthread_mutex_lock(&tg64_glx_lock);
    if (!tg64_glx_config) {
        const int32_t want[] = {TG64_EGL_SURFACE_TYPE, TG64_EGL_PBUFFER_BIT, TG64_EGL_RENDERABLE_TYPE, TG64_EGL_OPENGL_BIT,
                                TG64_EGL_RED_SIZE, 8, TG64_EGL_GREEN_SIZE, 8, TG64_EGL_BLUE_SIZE, 8, TG64_EGL_ALPHA_SIZE, 8,
                                TG64_EGL_DEPTH_SIZE, 24, TG64_EGL_STENCIL_SIZE, 8, TG64_EGL_NONE};
        void *cfg = NULL;
        int32_t n = 0;
        /* A GLX program never calls eglInitialize: relift's display must be ready before the first config query. */
        ((uint32_t(*)(void *, void *, void *))tg64_egl_fn("eglInitialize"))(tg64_relift_display(), NULL, NULL);
        /* The exact format first, then without the stencil buffer, then without the depth buffer. */
        for (unsigned relax = 0; relax < 3 && n < 1; relax++) {
            int32_t w2[24];
            memcpy(w2, want, sizeof want);
            for (unsigned i = 0; w2[i] != TG64_EGL_NONE; i += 2) {
                if (relax >= 1 && w2[i] == TG64_EGL_STENCIL_SIZE)
                    w2[i + 1] = 0;
                if (relax >= 2 && w2[i] == TG64_EGL_DEPTH_SIZE)
                    w2[i + 1] = 0;
            }
            ((uint32_t(*)(void *, const void *, void *, int32_t, void *))tg64_egl_fn("eglChooseConfig"))(tg64_relift_display(), w2, &cfg, 1, &n);
        }
        if (n < 1)
            tg64_fail("glXCreateContext", "the host has no pbuffer config of RGBA 8888 for OpenGL");
        tg64_glx_config = cfg;
    }
    void *cfg = tg64_glx_config;
    pthread_mutex_unlock(&tg64_glx_lock);
    return cfg;
}

/** @brief RELIFT_DEBUG_GLX=1 logs every GLX call that creates, binds or presents (a debugging aid). */
static bool tg64_glx_trace(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("RELIFT_DEBUG_GLX") != NULL;
    return on;
}

static void tg64_glx_bind(void) { ((uint32_t(*)(uint32_t))tg64_egl_fn("eglBindAPI"))(TG64_EGL_OPENGL_API); }

/** @brief A guest string of s, allocated once (index i of four): what the glX string queries give. */
static uint64_t tg64_glx_string(unsigned i, const char *s)
{
    static uint64_t g[4];
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (!g[i]) {
        g[i] = tg64_guest_alloc(strlen(s) + 1);
    }
    uint64_t r = g[i];
    pthread_mutex_unlock(&lock);
    return r;
}

static uint64_t tg64_glx_return_string(tg64_call *k, unsigned i, const char *s)
{
    uint64_t g = tg64_glx_string(i, s);
    if (g)
        memcpy(k->mem + g, s, strlen(s) + 1);
    return g;
}

static const char tg64_glx_extensions[] = "GLX_ARB_get_proc_address GLX_ARB_create_context GLX_ARB_create_context_profile "
                                          "GLX_EXT_swap_control GLX_SGI_swap_control GLX_MESA_swap_control";

uint64_t tgh_glXQueryVersion(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t *maj = tg64_ptr(k, tg64_ai(k, 1)), *min = tg64_ptr(k, tg64_ai(k, 2));
    if (maj)
        *maj = 1;
    if (min)
        *min = 4;
    tg64_set_ret(c, 1);
    return tg64_end(k);
}

uint64_t tgh_glXQueryExtension(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t *err = tg64_ptr(k, tg64_ai(k, 1)), *ev = tg64_ptr(k, tg64_ai(k, 2));
    if (err)
        *err = 0;
    if (ev)
        *ev = 0;
    tg64_set_ret(c, 1);
    return tg64_end(k);
}

uint64_t tgh_glXQueryExtensionsString(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, tg64_glx_return_string(k, 0, tg64_glx_extensions));
    return tg64_end(k);
}

/** @brief glXGetClientString and glXQueryServerString: the vendor, the version and the extensions of the GLX layer. */
static uint64_t tg64_glx_info(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    static const char *const strings[4] = {"", "relift", "1.4", tg64_glx_extensions};
    unsigned which = (unsigned)tg64_ai(k, 1);
    uint64_t g = which >= 1 && which <= 3 ? tg64_glx_return_string(k, which, strings[which]) : 0;
    tg64_set_ret(c, g);
    return tg64_end(k);
}

uint64_t tgh_glXGetClientString(rl_ctx *c, uint8_t *mem) { return tg64_glx_info(c, mem); }
uint64_t tgh_glXQueryServerString(rl_ctx *c, uint8_t *mem)
{
    /* (display, screen, name): the name is the third argument. */
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    static const char *const strings[4] = {"", "relift", "1.4", tg64_glx_extensions};
    unsigned which = (unsigned)tg64_ai(k, 2);
    uint64_t g = which >= 1 && which <= 3 ? tg64_glx_return_string(k, which, strings[which]) : 0;
    tg64_set_ret(c, g);
    return tg64_end(k);
}

static uint64_t tg64_glx_visuals(tg64_call *k, uint64_t dpy, int32_t screen, int32_t *count);
static void *tg64_glx_new_context(void *share, const int32_t *attribs);

/**
 * @brief glXChooseVisual: the guest's own Xlib lists the screen's 24-bit TrueColor visuals (XGetVisualInfo), whose
 * array the guest frees with XFree; the attribute list is not read, relift serves one format.
 */
uint64_t tgh_glXChooseVisual(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, tg64_glx_visuals(k, tg64_ai(k, 0), (int32_t)tg64_ai(k, 1), NULL));
    return tg64_end(k);
}

/**
 * @brief The value of GLX attribute attr of relift's one format, for a visual or FBConfig that can do GL (gl); false
 * for an attribute that does not exist.
 */
static bool tg64_glx_attr(int32_t attr, bool gl, int32_t *v)
{
    switch (attr) {
    case TG64_GLX_USE_GL: *v = gl; return true;
    case TG64_GLX_BUFFER_SIZE: *v = gl ? 32 : 0; return true;
    case TG64_GLX_RGBA: *v = gl; return true;
    case TG64_GLX_DOUBLEBUFFER: *v = gl; return true;
    case TG64_GLX_RED_SIZE:
    case TG64_GLX_GREEN_SIZE:
    case TG64_GLX_BLUE_SIZE:
    case TG64_GLX_ALPHA_SIZE: *v = gl ? 8 : 0; return true;
    case TG64_GLX_DEPTH_SIZE: *v = gl ? 24 : 0; return true;
    case TG64_GLX_STENCIL_SIZE: *v = gl ? 8 : 0; return true;
    case TG64_GLX_LEVEL:
    case TG64_GLX_STEREO:
    case TG64_GLX_AUX_BUFFERS:
    case TG64_GLX_SAMPLE_BUFFERS:
    case TG64_GLX_SAMPLES: *v = 0; return true;
    case 0x8010: *v = gl ? 5 : 0; return true;      /* GLX_DRAWABLE_TYPE: window and pbuffer */
    case 0x8011: *v = gl ? 1 : 0; return true;      /* GLX_RENDER_TYPE: RGBA */
    case 0x8012: *v = gl; return true;              /* GLX_X_RENDERABLE */
    case 0x8013: *v = 1; return true;               /* GLX_FBCONFIG_ID */
    case 0x800B: *v = 0x21; return true;            /* GLX_VISUAL_ID */
    case 0x22: *v = gl ? 0x8002 : 0x8000; return true; /* GLX_X_VISUAL_TYPE: TrueColor / none */
    case 0x20: *v = 0x8000; return true;            /* GLX_CONFIG_CAVEAT: none */
    case 0x23: *v = 0x8000; return true;            /* GLX_TRANSPARENT_TYPE: none */
    case 0x8016: *v = 16384; return true;           /* GLX_MAX_PBUFFER_WIDTH */
    case 0x8017: *v = 16384; return true;           /* GLX_MAX_PBUFFER_HEIGHT */
    case 0x8018: *v = 16384 * 16384; return true;   /* GLX_MAX_PBUFFER_PIXELS */
    default:
        if (attr >= 14 && attr <= 17) { /* the accumulation buffer sizes */
            *v = 0;
            return true;
        }
        return false;
    }
}

/** @brief The depth, class and GL ability of the XVisualInfo at guest pointer vi. */
static bool tg64_visual_gl(const uint8_t *vi)
{
    int32_t depth = 0, cls = 0;
    if (!vi)
        return false;
    memcpy(&depth, vi + TG64_XVI_DEPTH, 4);
    memcpy(&cls, vi + TG64_XVI_CLASS, 4);
    return cls == TG64_X_TRUECOLOR && (depth == 24 || depth == 32);
}

/** @brief glXGetConfig: what relift's one format has, for a TrueColor visual; a visual of another class cannot do GL. */
uint64_t tgh_glXGetConfig(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t *out = tg64_ptr(k, tg64_ai(k, 3));
    int32_t v = 0;
    bool ok = tg64_glx_attr((int32_t)tg64_ai(k, 2), tg64_visual_gl(tg64_ptr(k, tg64_ai(k, 1))), &v);
    if (out && ok)
        *out = v;
    tg64_set_ret(c, ok ? 0 : TG64_GLX_BAD_ATTRIBUTE);
    return tg64_end(k);
}

/** @brief The guest's XGetVisualInfo for the screen's 24-bit TrueColor visuals: a guest-malloc'ed array the guest frees with XFree. */
static uint64_t tg64_glx_visuals(tg64_call *k, uint64_t dpy, int32_t screen, int32_t *count)
{
    uint64_t fn = tg64_guest_symbol("libX11.so.6", "XGetVisualInfo"), r = 0;
    if (!fn)
        return 0;
    uint64_t tmpl = tg64_guest_alloc(TG64_XVI_SIZE + 16), cnt = tg64_guest_alloc(16);
    if (tmpl && cnt) {
        int32_t depth = 24, cls = TG64_X_TRUECOLOR;
        memcpy(k->mem + tmpl + 16, &screen, 4);
        memcpy(k->mem + tmpl + TG64_XVI_DEPTH, &depth, 4);
        memcpy(k->mem + tmpl + TG64_XVI_CLASS, &cls, 4);
        const uint64_t args[4] = {dpy, TG64_X_VISUAL_SCREEN_MASK | TG64_X_VISUAL_DEPTH_MASK | TG64_X_VISUAL_CLASS_MASK, tmpl, cnt};
        r = tg64_guest_call(k, fn, args, 4);
        if (count)
            memcpy(count, k->mem + cnt, 4);
    }
    if (tmpl)
        tg64_guest_free(tmpl, TG64_XVI_SIZE + 16);
    if (cnt)
        tg64_guest_free(cnt, 16);
    return r;
}

/**
 * @brief glXChooseFBConfig and glXGetFBConfigs: the array of FBConfigs is the guest's XGetVisualInfo array (the guest
 * frees it with XFree, so it must be guest-malloc'ed) with its first words overwritten by the one host config.
 */
static uint64_t tg64_glx_fbconfigs(rl_ctx *c, uint8_t *mem, unsigned count_arg)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t n = 0;
    uint64_t arr = tg64_glx_visuals(k, tg64_ai(k, 0), (int32_t)tg64_ai(k, 1), &n);
    int32_t *out = tg64_ptr(k, tg64_ai(k, count_arg));
    if (!arr || n < 1) {
        if (out)
            *out = 0;
        tg64_set_ret(c, 0);
        return tg64_end(k);
    }
    uint64_t cfg = (uint64_t)(uintptr_t)tg64_glx_cfg();
    memcpy(k->mem + arr, &cfg, 8);
    if (out)
        *out = 1;
    tg64_set_ret(c, arr);
    return tg64_end(k);
}

uint64_t tgh_glXChooseFBConfig(rl_ctx *c, uint8_t *mem) { return tg64_glx_fbconfigs(c, mem, 3); }
uint64_t tgh_glXGetFBConfigs(rl_ctx *c, uint8_t *mem) { return tg64_glx_fbconfigs(c, mem, 2); }

uint64_t tgh_glXGetFBConfigAttrib(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t *out = tg64_ptr(k, tg64_ai(k, 3)), v = 0;
    bool ok = tg64_ai(k, 1) && tg64_glx_attr((int32_t)tg64_ai(k, 2), true, &v);
    if (out && ok)
        *out = v;
    tg64_set_ret(c, ok ? 0 : TG64_GLX_BAD_ATTRIBUTE);
    return tg64_end(k);
}

/** @brief The XVisualInfo of the FBConfig: the screen's TrueColor visual (the first of the array). */
uint64_t tgh_glXGetVisualFromFBConfig(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, tg64_glx_visuals(k, tg64_ai(k, 0), 0, NULL));
    return tg64_end(k);
}

/** @brief glXCreateNewContext (display, config, render type, share, direct). */
uint64_t tgh_glXCreateNewContext(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, (uint64_t)(uintptr_t)tg64_glx_new_context((void *)(uintptr_t)tg64_ai(k, 3), NULL));
    return tg64_end(k);
}

/** @brief glXCreateWindow (display, config, window, attribs): the GLXWindow is the X window itself. */
uint64_t tgh_glXCreateWindow(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, tg64_ai(k, 2));
    return tg64_end(k);
}

uint64_t tgh_glXDestroyWindow(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    return tg64_end(k);
}

uint64_t tgh_glXSelectEvent(rl_ctx *c, uint8_t *mem) { return tgh_glXDestroyWindow(c, mem); }

/** @brief glXCreatePbuffer (display, config, attribs: width and height pairs): a host pbuffer, named by its pointer. */
static uint64_t tg64_glx_pbuffer_id;
uint64_t tgh_glXCreatePbuffer(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    const int32_t *in = tg64_ptr(k, tg64_ai(k, 2));
    int32_t w = 1, h = 1;
    for (unsigned i = 0; in && in[i] && i < 32; i += 2) {
        if (in[i] == 0x8041)
            w = in[i + 1];
        else if (in[i] == 0x8040)
            h = in[i + 1];
    }
    const int32_t attrs[] = {TG64_EGL_WIDTH, w, TG64_EGL_HEIGHT, h, TG64_EGL_NONE};
    void *s = ((void *(*)(void *, void *, const int32_t *))tg64_egl_fn("eglCreatePbufferSurface"))(tg64_relift_display(), tg64_glx_cfg(), attrs);
    uint64_t id = 0;
    if (s) {
        pthread_mutex_lock(&tg64_glx_lock);
        for (unsigned i = 0; i < TG64_GLX_TABLE && !id; i++)
            if (!tg64_glx_surfs[i].surface) {
                id = (uint64_t)(uintptr_t)s;
                tg64_glx_surfs[i] = (tg64_glx_surf){id, s};
            }
        pthread_mutex_unlock(&tg64_glx_lock);
    }
    (void)tg64_glx_pbuffer_id;
    tg64_set_ret(c, id);
    return tg64_end(k);
}

uint64_t tgh_glXDestroyPbuffer(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t id = tg64_ai(k, 1);
    void *s = NULL;
    pthread_mutex_lock(&tg64_glx_lock);
    for (unsigned i = 0; i < TG64_GLX_TABLE; i++)
        if (tg64_glx_surfs[i].surface && tg64_glx_surfs[i].xwin == id) {
            s = tg64_glx_surfs[i].surface;
            tg64_glx_surfs[i] = (tg64_glx_surf){0};
        }
    pthread_mutex_unlock(&tg64_glx_lock);
    if (s)
        ((uint32_t(*)(void *, void *))tg64_egl_fn("eglDestroySurface"))(tg64_relift_display(), s);
    return tg64_end(k);
}

/** @brief The context for glXCreateContext and glXCreateContextAttribsARB: the host's, made on relift's display. */
static void *tg64_glx_new_context(void *share, const int32_t *attribs)
{
    tg64_glx_bind();
    /* GLX_CONTEXT_MAJOR_VERSION_ARB, MINOR, FLAGS and PROFILE_MASK are EGL_KHR_create_context's, renamed. */
    int32_t out[16];
    unsigned n = 0;
    for (unsigned i = 0; attribs && attribs[i] && i < 12; i += 2) {
        int32_t name = 0;
        switch (attribs[i]) {
        case 0x2091: name = 0x3098; break;
        case 0x2092: name = 0x30FB; break;
        case 0x2094: name = 0x30FC; break;
        case 0x9126: name = 0x30FD; break;
        default: continue;
        }
        out[n++] = name;
        out[n++] = attribs[i + 1];
    }
    out[n] = TG64_EGL_NONE;
    return ((void *(*)(void *, void *, void *, const int32_t *))tg64_egl_fn("eglCreateContext"))(tg64_relift_display(), tg64_glx_cfg(), share, out);
}

uint64_t tgh_glXCreateContext(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *ctx = tg64_glx_new_context((void *)(uintptr_t)tg64_ai(k, 2), NULL);
    if (tg64_glx_trace())
        fprintf(stderr, "relift glx: glXCreateContext -> %p\n", ctx);
    tg64_set_ret(c, (uint64_t)(uintptr_t)ctx);
    return tg64_end(k);
}

/** @brief (display, config, share, direct, attribs): the config names nothing relift serves otherwise. */
uint64_t tgh_glXCreateContextAttribsARB(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *ctx = tg64_glx_new_context((void *)(uintptr_t)tg64_ai(k, 2), tg64_ptr(k, tg64_ai(k, 4)));
    tg64_set_ret(c, (uint64_t)(uintptr_t)ctx);
    return tg64_end(k);
}

uint64_t tgh_glXDestroyContext(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    ((uint32_t(*)(void *, void *))tg64_egl_fn("eglDestroyContext"))(tg64_relift_display(), (void *)(uintptr_t)tg64_ai(k, 1));
    return tg64_end(k);
}

/** @brief The host surface of the guest's X window xwin, made at the first use. */
static void *tg64_glx_surface(tg64_call *k, uint64_t xwin)
{
    pthread_mutex_lock(&tg64_glx_lock);
    for (unsigned i = 0; i < TG64_GLX_TABLE; i++)
        if (tg64_glx_surfs[i].surface && tg64_glx_surfs[i].xwin == xwin) {
            void *s = tg64_glx_surfs[i].surface;
            pthread_mutex_unlock(&tg64_glx_lock);
            return s;
        }
    pthread_mutex_unlock(&tg64_glx_lock);
    void *s = tg64_window_surface(k, tg64_relift_display(), tg64_glx_cfg(), xwin);
    if (!s)
        return NULL;
    pthread_mutex_lock(&tg64_glx_lock);
    unsigned i = 0;
    while (i < TG64_GLX_TABLE && tg64_glx_surfs[i].surface)
        i++;
    if (i == TG64_GLX_TABLE) {
        pthread_mutex_unlock(&tg64_glx_lock);
        tg64_fail("glXMakeCurrent", "too many drawables");
    }
    tg64_glx_surfs[i] = (tg64_glx_surf){xwin, s};
    pthread_mutex_unlock(&tg64_glx_lock);
    return s;
}

uint64_t tgh_glXMakeCurrent(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t dpy = tg64_ai(k, 0), xwin = tg64_ai(k, 1);
    void *ctx = (void *)(uintptr_t)tg64_ai(k, 2);
    if (tg64_glx_trace())
        fprintf(stderr, "relift glx: glXMakeCurrent drawable 0x%llx context %p\n", (unsigned long long)xwin, ctx);
    if (dpy)
        __atomic_store_n(&tg64_x_display, dpy, __ATOMIC_RELEASE);
    tg64_glx_bind();
    void *s = ctx && xwin ? tg64_glx_surface(k, xwin) : NULL;
    uint32_t r = ((uint32_t(*)(void *, void *, void *, void *))tg64_egl_fn("eglMakeCurrent"))(tg64_relift_display(), s, s, ctx);
    tg64_set_ret(c, r);
    return tg64_end(k);
}

uint64_t tgh_glXSwapBuffers(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    if (tg64_glx_trace())
        fprintf(stderr, "relift glx: glXSwapBuffers drawable 0x%llx\n", (unsigned long long)tg64_ai(k, 1));
    tg64_swap_surface(k, tg64_glx_surface(k, tg64_ai(k, 1)));
    return tg64_end(k);
}

uint64_t tgh_glXGetCurrentContext(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_glx_bind();
    void *ctx = ((void *(*)(void))tg64_egl_fn("eglGetCurrentContext"))();
    tg64_set_ret(c, (uint64_t)(uintptr_t)ctx);
    return tg64_end(k);
}

uint64_t tgh_glXGetCurrentDrawable(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *s = ((void *(*)(int32_t))tg64_egl_fn("eglGetCurrentSurface"))(TG64_EGL_DRAW);
    uint64_t x = 0;
    pthread_mutex_lock(&tg64_glx_lock);
    for (unsigned i = 0; s && i < TG64_GLX_TABLE; i++)
        if (tg64_glx_surfs[i].surface == s)
            x = tg64_glx_surfs[i].xwin;
    pthread_mutex_unlock(&tg64_glx_lock);
    tg64_set_ret(c, x);
    return tg64_end(k);
}

uint64_t tgh_glXGetCurrentDisplay(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, __atomic_load_n(&tg64_x_display, __ATOMIC_ACQUIRE));
    return tg64_end(k);
}

uint64_t tgh_glXIsDirect(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, 1);
    return tg64_end(k);
}

uint64_t tgh_glXWaitGL(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    return tg64_end(k);
}

uint64_t tgh_glXWaitX(rl_ctx *c, uint8_t *mem) { return tgh_glXWaitGL(c, mem); }

/** @brief The swap interval: relift presents every frame it is given, whatever the interval; the call succeeds. */
static uint64_t tg64_glx_swap_interval(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, 0);
    return tg64_end(k);
}

uint64_t tgh_glXSwapIntervalEXT(rl_ctx *c, uint8_t *mem) { return tg64_glx_swap_interval(c, mem); }
uint64_t tgh_glXSwapIntervalSGI(rl_ctx *c, uint8_t *mem) { return tg64_glx_swap_interval(c, mem); }
uint64_t tgh_glXSwapIntervalMESA(rl_ctx *c, uint8_t *mem) { return tg64_glx_swap_interval(c, mem); }

/** @brief glXMakeContextCurrent (display, draw, read, context): the read drawable is the draw one. */
uint64_t tgh_glXMakeContextCurrent(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t dpy = tg64_ai(k, 0), xwin = tg64_ai(k, 1);
    void *ctx = (void *)(uintptr_t)tg64_ai(k, 3);
    if (dpy)
        __atomic_store_n(&tg64_x_display, dpy, __ATOMIC_RELEASE);
    tg64_glx_bind();
    void *s = ctx && xwin ? tg64_glx_surface(k, xwin) : NULL;
    uint32_t r = ((uint32_t(*)(void *, void *, void *, void *))tg64_egl_fn("eglMakeCurrent"))(tg64_relift_display(), s, s, ctx);
    tg64_set_ret(c, r);
    return tg64_end(k);
}

uint64_t tgh_glXGetCurrentReadDrawable(rl_ctx *c, uint8_t *mem) { return tgh_glXGetCurrentDrawable(c, mem); }

/** @brief glXQueryDrawable (display, drawable, attribute, value*): the size of a pbuffer or window surface. */
uint64_t tgh_glXQueryDrawable(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    void *s = tg64_glx_surface(k, tg64_ai(k, 1));
    uint32_t *out = tg64_ptr(k, tg64_ai(k, 3));
    int32_t attr = (int32_t)tg64_ai(k, 2), v = 0;
    if (s && out && (attr == 0x801D || attr == 0x801E)) /* GLX_WIDTH, GLX_HEIGHT */
        ((uint32_t(*)(void *, void *, int32_t, int32_t *))tg64_egl_fn("eglQuerySurface"))(tg64_relift_display(), s,
                                                                                         attr == 0x801D ? TG64_EGL_WIDTH : TG64_EGL_HEIGHT, &v);
    if (out)
        *out = (uint32_t)v;
    return tg64_end(k);
}

/* The rest of GLX 1.0 to 1.4: every entry point libGL exports resolves to a thunk. What relift cannot serve stops the
 * program by name (exact only: no silent wrong answer); what has nothing to do is a no-op. */

/** @brief glXCopyContext: a host EGL context cannot copy state from another (EGL has no such call). */
uint64_t tgh_glXCopyContext(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    tg64_fail("glXCopyContext", "EGL cannot copy the state of one context into another");
}

/** @brief The X pixmap forms: a host driver cannot draw into the guest's own X pixmap (its memory is the X server's). */
uint64_t tgh_glXCreateGLXPixmap(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    tg64_fail("glXCreateGLXPixmap", "a GLX pixmap is an X pixmap in the X server, which the host driver cannot draw into");
}

uint64_t tgh_glXCreatePixmap(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    tg64_fail("glXCreatePixmap", "a GLX pixmap is an X pixmap in the X server, which the host driver cannot draw into");
}

/** @brief Nothing creates a GLX pixmap here, so there is nothing to destroy. */
uint64_t tgh_glXDestroyGLXPixmap(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    return tg64_end(k);
}

uint64_t tgh_glXDestroyPixmap(rl_ctx *c, uint8_t *mem) { return tgh_glXDestroyGLXPixmap(c, mem); }

/** @brief glXUseXFont builds bitmap display lists from an X server font, whose glyphs only the X server has. */
uint64_t tgh_glXUseXFont(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    tg64_fail("glXUseXFont", "the glyph bitmaps of an X server font are not available to the host driver");
}

/** @brief glXGetSelectedEvent (display, drawable, mask*): relift selects no GLX events, so the mask is 0. */
uint64_t tgh_glXGetSelectedEvent(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    uint64_t *mask = tg64_ptr(k, tg64_ai(k, 2));
    if (mask)
        *mask = 0;
    return tg64_end(k);
}

/** @brief glXQueryContext (display, context, attribute, value*): the one config, RGBA, screen 0, no shared context. */
uint64_t tgh_glXQueryContext(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    int32_t *out = tg64_ptr(k, tg64_ai(k, 3));
    int32_t v = 0, rc = 0;
    switch ((int32_t)tg64_ai(k, 2)) {
    case 0x8013: v = 1; break;      /* GLX_FBCONFIG_ID */
    case 0x8011: v = 0x8014; break; /* GLX_RENDER_TYPE: GLX_RGBA_TYPE */
    case 0x800C: v = 0; break;      /* GLX_SCREEN */
    case 0x800A: v = 0; break;      /* GLX_SHARE_CONTEXT_EXT */
    default: rc = TG64_GLX_BAD_ATTRIBUTE;
    }
    if (out && !rc)
        *out = v;
    tg64_set_ret(c, (uint64_t)(uint32_t)rc);
    return tg64_end(k);
}

/** @brief glXGetSwapIntervalMESA: relift presents every frame, so the interval is 0 whatever was set. */
uint64_t tgh_glXGetSwapIntervalMESA(rl_ctx *c, uint8_t *mem)
{
    tg64_call kk, *k = &kk;
    tg64_begin(k, c, mem);
    tg64_set_ret(c, 0);
    return tg64_end(k);
}
