/**
 * @file gl64_harness.c
 * @brief The GL scenario on the host through the generated 64-bit thunks.
 * It stands in for the CPU layer and the guest memory of a 64-bit Linux
 * guest: a guest window, a bump allocator in it, and calls framed in the
 * registers and on the stack of an x86-64 (TG64_X64) or AArch64 (default)
 * guest, entering the thunks through the real arch_*.c register code. Every
 * data pointer the scenario passes is a guest address into the window.
 */
#include "../tg64.h"

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>

#ifdef TG64_X64
#include <relift/x64/abi.h>
#else
#include <relift/arm64/abi.h>
#endif

extern const tg64_lib tg_lib_gl;
extern const tg64_lib tg_lib_egl;

/** @brief Guest window size; guest address 0 stays unused (NULL). */
#define WINDOW (256ull << 20)
/** @brief Top of the guest stack. */
#define STACK_TOP (WINDOW - 4096)
/** @brief The return address calls use; a thunk must return to it. */
#define RET_SENTINEL 0x7000000badc0deull

typedef uint64_t gaddr;

/** @brief The guest's errno: a word the guest C library's __errno_location (ERRNO_FN) gives. */
static uint64_t errno_cell;

/** @brief The guest address of the harness's debug callback. */
#define DEBUG_FN 0x7100000000ull

/** @brief What the guest's EGL debug callback saw. */
static uint32_t egl_debug_seen, egl_debug_error;

/** @brief The guest address of the harness's EGL debug callback. */
#define EGL_DEBUG_FN 0x7300000000ull


int rl_call_guest(rl_ctx *c, uint8_t *m, uint64_t entry);

static uint8_t *mem;
static uint64_t brk_next = 0x10000;
static struct rl_ctx ctx;

uint64_t tg64_guest_alloc(size_t n)
{
    uint64_t a = (brk_next + 15) & ~15ull;
    if (a + n > STACK_TOP - (1u << 20)) {
        fprintf(stderr, "harness: guest window full\n");
        exit(2);
    }
    brk_next = a + n;
    memset(mem + a, 0, n);
    return a;
}

void tg64_guest_free(uint64_t g, size_t n) { memset(mem + g, 0xa5, n); }

uint64_t tg64_guest_slot(rl_fn fn)
{
    (void)fn;
    return 0x8000;
}

/** @brief The guest address of the harness's XGetWindowAttributes (the guest's lifted libX11 stands in). */
#define XGWA_FN 0x7200000000ull

/** @brief The guest address of the harness's __errno_location. */
#define ERRNO_FN 0x7400000000ull

uint64_t tg64_guest_symbol(const char *soname, const char *name)
{
    if (strcmp(soname, "libc.so.6") == 0 && strcmp(name, "__errno_location") == 0)
        return ERRNO_FN;
    if (strcmp(soname, "libX11.so.6") == 0 && strcmp(name, "XGetWindowAttributes") == 0)
        return XGWA_FN;
    const tg64_lib *libs[] = {&tg_lib_gl, &tg_lib_egl};
    for (unsigned l = 0; l < 2; l++)
        if (strcmp(libs[l]->soname, soname) == 0)
            for (uint32_t i = 0; i < libs[l]->count; i++)
                if (strcmp(libs[l]->fns[i].name, name) == 0)
                    return 0x8000 + 16 * (uint64_t)i;
    return 0;
}

/** @brief The harness's descriptor table: guest descriptor g is host descriptor g + 1000 (a real program's are not
 * equal either), so a thunk that passes a guest descriptor through unconverted gets EBADF. */
/** @brief Host and guest are both Linux: the same errno numbers. */
int tg64_guest_errno(int e) { return e; }

int tg64_host_fd(int fd) { return fd >= 1000 ? fd - 1000 : -1; }

int tg64_guest_fd(int host) { return host < 0 ? -1 : host + 1000; }

static gaddr galloc(size_t n) { return tg64_guest_alloc(n); }

static uint8_t *gp(gaddr a) { return mem + a; }

/** @brief Runs the thunk of name in lib with the typed arguments, placed as the guest ABI places them; gives the result register. */
static uint64_t harness_call(const tg64_lib *lib, const char *name, const void *args_, unsigned n);

typedef struct arg arg;

static uint64_t glc(const char *name, const void *args, unsigned n) { return harness_call(&tg_lib_gl, name, args, n); }

static uint64_t eglc(const char *name, const void *args, unsigned n) { return harness_call(&tg_lib_egl, name, args, n); }

#include "gl64_scenario.h"

static uint64_t harness_call(const tg64_lib *lib, const char *name, const void *args_, unsigned n)
{
    const arg *args = args_;
    rl_fn fn = NULL;
    for (uint32_t i = 0; i < lib->count; i++)
        if (strcmp(lib->fns[i].name, name) == 0)
            fn = lib->fns[i].thunk;
    if (!fn) {
        fprintf(stderr, "harness: no thunk %s\n", name);
        exit(2);
    }
#ifdef TG64_X64
    static const unsigned order[6] = {7, 6, 2, 1, 8, 9};
    const unsigned nreg = 6;
#else
    const unsigned nreg = 8;
#endif
    uint64_t stack[16];
    unsigned ni = 0, nf = 0, ns = 0;
    memset(&ctx, 0, sizeof ctx);
    for (unsigned j = 0; j < n; j++) {
        if (args[j].f) {
            if (nf == 8) {
                fprintf(stderr, "harness: %s: too many float arguments\n", name);
                exit(2);
            }
#ifdef TG64_X64
            ctx.xmm[nf++] = (rl_u128)args[j].v;
#else
            ctx.v[nf++].d[0] = args[j].v;
#endif
        } else if (ni < nreg) {
#ifdef TG64_X64
            ctx.r[order[ni++]] = args[j].v;
#else
            ctx.x[ni++] = args[j].v;
#endif
        } else {
            stack[ns++] = args[j].v;
        }
    }
    uint64_t sp = (STACK_TOP - 8 * (ns + 2)) & ~15ull;
#ifdef TG64_X64
    uint64_t ret = RET_SENTINEL;
    memcpy(mem + sp, &ret, 8);
    if (ns)
        memcpy(mem + sp + 8, stack, 8 * ns);
    ctx.r[4] = sp;
    ctx.r[0] = 0xccccccccccccccccull;
    uint64_t back = fn(&ctx, mem);
    if (back != RET_SENTINEL || ctx.r[4] != sp + 8) {
        fprintf(stderr, "harness: %s returned to %llx with rsp %llx (want %llx)\n", name, (unsigned long long)back,
                (unsigned long long)ctx.r[4], (unsigned long long)sp + 8);
        exit(2);
    }
    return ctx.r[0];
#else
    if (ns)
        memcpy(mem + sp, stack, 8 * ns);
    ctx.sp = sp;
    ctx.x[30] = RET_SENTINEL;
    uint64_t back = fn(&ctx, mem);
    if (back != RET_SENTINEL || ctx.sp != sp) {
        fprintf(stderr, "harness: %s returned to %llx with sp %llx (want %llx)\n", name, (unsigned long long)back,
                (unsigned long long)ctx.sp, (unsigned long long)sp);
        exit(2);
    }
    return ctx.x[0];
#endif
}

/**
 * @brief A guest's config request without EGL_SURFACE_TYPE (whose default is EGL_WINDOW_BIT, SDL2's x11 and
 * wayland drivers ask so) still gets a config on relift's surfaceless display, and that config makes a window
 * surface. Harness-only: the native run on the surfaceless platform has no window configs to compare with.
 */
static int window_default_config(void)
{
    gaddr d = EGLC("eglGetPlatformDisplay", I(EGL_PLATFORM_SURFACELESS_MESA_), I(0), I(0));
    const int32_t attrs[] = {EGL_RED_SIZE_, 5, EGL_GREEN_SIZE_, 5, EGL_BLUE_SIZE_, 5, EGL_NONE_};
    gaddr cfgs = galloc(8), n = galloc(4);
    uint32_t ok = (uint32_t)EGLC("eglChooseConfig", I(d), I(ints(attrs, sizeof attrs / 4)), I(cfgs), I(1), I(n));
    if (!ok || rd32(n) < 1) {
        fprintf(stderr, "harness: a config request without EGL_SURFACE_TYPE got %u configs\n", rd32(n));
        return 0;
    }
    uint64_t s = EGLC("eglCreateWindowSurface", I(d), I(rd64(cfgs)), I(0), I(0));
    if (!s) {
        fprintf(stderr, "harness: no window surface from the default config\n");
        return 0;
    }
    EGLC("eglDestroySurface", I(d), I(s));
    return 1;
}

/**
 * @brief Every name of the GL table, resolved by the guest through glXGetProcAddressARB and eglGetProcAddress: a name
 * the host driver offers (listed in the file the native run wrote, one per line) must give a thunk through both.
 * Prints each failure; 0 when there is none.
 */
static int resolve_names(const char *offered)
{
    FILE *f = fopen(offered, "r");
    if (!f) {
        perror(offered);
        return 2;
    }
    char line[256];
    unsigned n = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0])
            continue;
        n++;
        gaddr s = gstr(line);
        uint64_t glx = GLC("glXGetProcAddressARB", I(s));
        uint64_t egl = EGLC("eglGetProcAddress", I(s));
        if (!glx || !egl) {
            printf("NULL %s: glXGetProcAddressARB %d eglGetProcAddress %d\n", line, glx != 0, egl != 0);
            bad++;
        }
    }
    fclose(f);
    printf("names %u resolved %u\n", n, n - bad);
    return bad ? 5 : 0;
}

/** @brief The guest debug callback the harness registers: a host function at a thunk slot, as lifted code would be. */
static uint32_t debug_seen;
static char debug_text[256];
static uint64_t debug_last_user;

static uint64_t debug_guest_fn(rl_ctx *c, uint8_t *m);

/**
 * @brief The guest layer's entry into guest code, standing in for lifted code: the one guest function it knows is the
 * debug callback, which reads the message and the user value from the guest ABI's argument places.
 */
int rl_call_guest(rl_ctx *c, uint8_t *m, uint64_t entry)
{
    if (entry == ERRNO_FN) {
#ifdef TG64_X64
        c->r[0] = errno_cell;
#else
        c->x[0] = errno_cell;
#endif
        return RL_OK;
    }
    if (entry == EGL_DEBUG_FN) {
        /* EGLDEBUGPROCKHR(error, command, messageType, threadLabel, objectLabel, message). */
#ifdef TG64_X64
        uint64_t err = c->r[7], cmd = c->r[6];
#else
        uint64_t err = c->x[0], cmd = c->x[1];
#endif
        if (cmd && strcmp((const char *)m + cmd, "eglQueryContext") == 0) {
            egl_debug_seen++;
            egl_debug_error = (uint32_t)err;
        }
        return RL_OK;
    }
    if (entry == XGWA_FN) {
        /* XGetWindowAttributes(dpy, window, attrs): an 800x600 window 0x42 on display 0x1234; Status 1. */
#ifdef TG64_X64
        uint64_t dpy = c->r[7], win = c->r[6], at = c->r[2];
#else
        uint64_t dpy = c->x[0], win = c->x[1], at = c->x[2];
#endif
        int ok = dpy == 0x1234 && win == 0x42;
        if (ok) {
            int32_t wh[2] = {800, 600};
            memcpy(m + at + 8, wh, 8);
        }
#ifdef TG64_X64
        c->r[0] = (uint64_t)ok;
#else
        c->x[0] = (uint64_t)ok;
#endif
        return RL_OK;
    }
    if (entry != DEBUG_FN) {
        fprintf(stderr, "harness: a guest call to %llx\n", (unsigned long long)entry);
        exit(2);
    }
    debug_guest_fn(c, m);
    return RL_OK;
}

static uint64_t debug_guest_fn(rl_ctx *c, uint8_t *m)
{
#ifdef TG64_X64
    uint64_t text = c->r[9], user;
    memcpy(&user, m + c->r[4] + 8, 8);
    uint64_t id = c->r[2];
#else
    uint64_t text = c->x[5], user = c->x[6], id = c->x[2];
#endif
    if (id == 77 && user) {
        debug_seen++;
        debug_last_user = user;
        snprintf(debug_text, sizeof debug_text, "%s", (const char *)m + text);
    }
    return 0;
}

/**
 * @brief A thread of the driver's own, which no thunk call runs on: it calls the callback the host driver was given,
 * as an asynchronous debug output does, with the callback and user value read back from the driver.
 */
static void *driver_thread(void *arg)
{
    void *const *p = arg;
    if (p[0])
        ((void (*)(unsigned, unsigned, unsigned, unsigned, int, const char *, const void *))p[0])(0x824A, 0x8251, 77, 0x9148, -1,
                                                                                           "from a driver thread", p[1]);
    return NULL;
}

/**
 * @brief glDebugMessageCallback: the driver calls the trampoline synchronously inside glDebugMessageInsert, which must
 * run the guest callback with the message in guest memory and the user value as its seventh argument.
 */
static int debug_output(void)
{
    gaddr user = galloc(8);
    GLC("glEnable", I(0x8242)); /* GL_DEBUG_OUTPUT_SYNCHRONOUS */
    GLC("glEnable", I(0x92E0)); /* GL_DEBUG_OUTPUT */
    GLC("glDebugMessageCallback", I(DEBUG_FN), I(user));
    /* GL_DONT_CARE for source, type and severity: every message, the application's own included. */
    GLC("glDebugMessageControl", I(0x1100), I(0x1100), I(0x1100), I(0), I(0), I(1));
    gaddr msg = gstr("relift debug ping");
    GLC("glDebugMessageInsert", I(0x824A), I(0x8251), I(77), I(0x9148), I(-1), I(msg));
    printf("debug callback %u '%s' error %x\n", debug_seen, debug_text, (uint32_t)GL0("glGetError"));
    if (debug_seen != 1 || strcmp(debug_text, "relift debug ping") != 0)
        return 6;
    /* A message from a thread of the driver's own: queued, and given to the guest by its next GL call, on its thread. */
    void *cb[2] = {NULL, NULL};
    void (*getp)(unsigned, void **) = (void (*)(unsigned, void **))tg64_dlsym("libGL.so.1", "glGetPointerv", "glXGetProcAddressARB");
    getp(0x8244, &cb[0]); /* GL_DEBUG_CALLBACK_FUNCTION: the host callback the thunk gave the driver */
    getp(0x8245, &cb[1]); /* GL_DEBUG_CALLBACK_USER_PARAM */
    pthread_t t;
    pthread_create(&t, NULL, driver_thread, cb);
    pthread_join(t, NULL);
    if (debug_seen != 1)
        return 7;
    GL0("glGetError");
    printf("debug callback from a driver thread %u '%s'\n", debug_seen, debug_text);
    return debug_seen == 2 && strcmp(debug_text, "from a driver thread") == 0 ? 0 : 8;
}

/**
 * @brief A window surface has the size of the guest's X window, asked of the guest's XGetWindowAttributes on the
 * display it gave eglGetDisplay (Neverball: an 800x600 window read back at a fixed 640x480 lost its top rows).
 */
static int window_size(void)
{
    gaddr d = EGLC("eglGetDisplay", I(0x1234));
    const int32_t attrs[] = {EGL_SURFACE_TYPE_, 4 /* EGL_WINDOW_BIT */, EGL_RENDERABLE_TYPE_, EGL_OPENGL_BIT_, EGL_NONE_};
    gaddr cfgs = galloc(8), n = galloc(4);
    EGLC("eglChooseConfig", I(d), I(ints(attrs, sizeof attrs / 4)), I(cfgs), I(1), I(n));
    uint64_t s = EGLC("eglCreateWindowSurface", I(d), I(rd64(cfgs)), I(0x42), I(0));
    gaddr w = galloc(4), h = galloc(4);
    EGLC("eglQuerySurface", I(d), I(s), I(EGL_WIDTH_), I(w));
    EGLC("eglQuerySurface", I(d), I(s), I(EGL_HEIGHT_), I(h));
    gaddr win = galloc(8);
    memcpy(gp(win), &(uint64_t){0x42}, 8);
    uint64_t s2 = EGLC("eglCreatePlatformWindowSurface", I(d), I(rd64(cfgs)), I(win), I(0));
    gaddr w2 = galloc(4);
    EGLC("eglQuerySurface", I(d), I(s2), I(EGL_WIDTH_), I(w2));
    printf("window surface %ux%u, platform form width %u\n", rd32(w), rd32(h), rd32(w2));
    return s && rd32(w) == 800 && rd32(h) == 600 && s2 && rd32(w2) == 800 ? 0 : 9;
}

/**
 * @brief The EGL extensions through the thunks: eglQueryDevicesEXT enumerates the host's devices into guest memory,
 * eglGetPlatformDisplayEXT gives relift's display, and an EGL error reaches the guest's eglDebugMessageControlKHR
 * callback on the guest's thread with the failing command's name.
 */
static int egl_extensions(void)
{
    gaddr devs = galloc(8 * 8), n = galloc(4);
    uint32_t ok = (uint32_t)EGLC("eglQueryDevicesEXT", I(8), I(devs), I(n));
    gaddr d = EGLC("eglGetPlatformDisplayEXT", I(EGL_PLATFORM_SURFACELESS_MESA_), I(0), I(0));
    const int64_t attrs[] = {0x33B9 /* EGL_DEBUG_MSG_ERROR_KHR */, 1, 0x3038};
    gaddr ga = galloc(sizeof attrs);
    memcpy(gp(ga), attrs, sizeof attrs);
    uint32_t set = (uint32_t)EGLC("eglDebugMessageControlKHR", I(EGL_DEBUG_FN), I(ga));
    gaddr cb = galloc(8);
    EGLC("eglQueryDebugKHR", I(0x33B8 /* EGL_DEBUG_CALLBACK_KHR */), I(cb));
    EGLC("eglQueryContext", I(d), I(0x1234), I(0x3098), I(galloc(4))); /* EGL_BAD_CONTEXT */
    printf("egl devices %u (ok %u) display %d debug set %x callback %d messages %u error %x\n", rd32(n) > 0, ok, d != 0, set,
           rd64(cb) == EGL_DEBUG_FN, egl_debug_seen > 0, egl_debug_error);
    return ok && rd32(n) > 0 && d && set == 0x3000 && rd64(cb) == EGL_DEBUG_FN && egl_debug_seen > 0 &&
                   egl_debug_error == 0x3006
               ? 0
               : 10;
}

/** @brief Every EGL name of the table the native eglGetProcAddress offers resolves for the guest. */
static int egl_names(const char *offered)
{
    FILE *f = fopen(offered, "r");
    if (!f) {
        perror(offered);
        return 2;
    }
    char line[256];
    unsigned n = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0])
            continue;
        n++;
        if (!EGLC("eglGetProcAddress", I(gstr(line)))) {
            printf("NULL %s\n", line);
            bad++;
        }
    }
    fclose(f);
    printf("egl names %u resolved %u\n", n, n - bad);
    return bad ? 5 : 0;
}

/** @brief A thunk around a library call that stores errno e (0 for none). */
#define ERRNO_STAND_IN(fn, e)                                                                      \
    static uint64_t fn(rl_ctx *c, uint8_t *m)                                                      \
    {                                                                                              \
        tg64_call kk, *k = &kk;                                                                    \
        tg64_begin(k, c, m);                                                                       \
        if (e)                                                                                     \
            errno = e;                                                                             \
        tg64_set_ret(c, 1);                                                                        \
        return tg64_end(k);                                                                        \
    }

ERRNO_STAND_IN(sets_and_succeeds, EAGAIN)
ERRNO_STAND_IN(sets_and_fails, ENOENT)
ERRNO_STAND_IN(stores_none, 0)

/** @brief Runs stand-in thunk fn as the guest would: a call whose return address is the sentinel. */
static void errno_call(rl_fn fn)
{
#ifdef TG64_X64
    ctx.r[4] = STACK_TOP - 8;
    uint64_t ra = RET_SENTINEL;
    memcpy(mem + ctx.r[4], &ra, 8);
#else
    ctx.sp = STACK_TOP;
    ctx.x[30] = RET_SENTINEL;
#endif
    fn(&ctx, mem);
}

static int32_t guest_errno(void)
{
    int32_t v;
    memcpy(&v, gp(errno_cell), 4);
    return v;
}

/** @brief The errno a host library stores in a thunk call reaches the guest's, on success as on failure. */
static int errno_out(void)
{
    errno_cell = galloc(4);
    memcpy(gp(errno_cell), &(int32_t){77}, 4);
    errno = 5;
    errno_call(stores_none);
    int bad = guest_errno() != 77 || errno != 5;
    printf("errno: stores none %d", guest_errno());
    errno_call(sets_and_succeeds);
    bad |= guest_errno() != EAGAIN || errno != 5;
    printf(", sets EAGAIN and succeeds %d", guest_errno());
    errno_call(sets_and_fails);
    bad |= guest_errno() != ENOENT;
    printf(", sets ENOENT and fails %d\n", guest_errno());
    return bad ? 11 : 0;
}

extern bool gl64_capture_window, gl64_reject_frame, gl64_reject_open;
extern uint32_t gl64_fallback_height;
extern unsigned gl64_presented_count;
extern uint8_t gl64_presented_pixel[4];

enum deferred_egl_object { DEFER_NONE, DEFER_CONTEXT, DEFER_READ_SURFACE };

static int swap_readback(bool capture, enum deferred_egl_object deferred)
{
    enum { draw = 0x3059, read = 0x305a, config_id = 0x3028,
           read_fbo = 0x8ca8, read_fbo_binding = 0x8caa, pbo = 0x88eb, pbo_binding = 0x88ed,
           pack_row_length = 0x0d02, pack_skip_rows = 0x0d03 };
    gaddr d = EGLC("eglGetCurrentDisplay"), ctx = EGLC("eglGetCurrentContext");
    gaddr previous = EGLC("eglGetCurrentSurface", I(draw));
    gaddr cfg_id = galloc(4), cfg = galloc(8), count = galloc(4);
    if (!EGLC("eglQueryContext", I(d), I(ctx), I(config_id), I(cfg_id)))
        return 1;
    int32_t attrs[] = {config_id, (int32_t)rd32(cfg_id), EGL_SURFACE_TYPE_, EGL_PBUFFER_BIT_, EGL_NONE_};
    if (!EGLC("eglChooseConfig", I(d), I(ints(attrs, sizeof attrs / 4)), I(cfg), I(1), I(count)) || rd32(count) != 1)
        return 2;
    gl64_capture_window = capture;
    gaddr saved = EGLC("eglGetDisplay", I(0x1234));
    gaddr window = EGLC("eglCreateWindowSurface", I(saved), I(rd64(cfg)), I(0x42), I(0));
    if (!window || !EGLC("eglMakeCurrent", I(d), I(window), I(previous), I(ctx)))
        return 3;
    GLC("glClearColor", F(1.0f), F(0.0f), F(0.0f), F(1.0f));
    GLC("glClear", I(GL_COLOR_BUFFER_BIT));
    uint32_t fb = gen("glGenFramebuffers", 1), b = gen("glGenBuffers", 1);
    GLC("glBindFramebuffer", I(read_fbo), I(fb));
    GLC("glBindBuffer", I(pbo), I(b));
    GLC("glBufferData", I(pbo), I(32), I(0), I(0x88e4));
    GLC("glPixelStorei", I(pack_row_length), I(1000));
    GLC("glPixelStorei", I(pack_skip_rows), I(5));
    if (GL0("glGetError"))
        return 4;
    GLC("glEnable", I(0xffffffffu));
    if (deferred == DEFER_CONTEXT && !EGLC("eglDestroyContext", I(d), I(ctx)))
        return 5;
    if (deferred == DEFER_READ_SURFACE && !EGLC("eglDestroySurface", I(d), I(previous)))
        return 6;
    bool swap = EGLC("eglSwapBuffers", I(d), I(window));
    uint32_t error = (uint32_t)GL0("glGetError");
    bool kept = EGLC("eglGetCurrentContext") == ctx && EGLC("eglGetCurrentSurface", I(draw)) == window &&
                EGLC("eglGetCurrentSurface", I(read)) == previous;
    gaddr value = galloc(4);
    const uint32_t params[] = {read_fbo_binding, pbo_binding, pack_row_length, pack_skip_rows};
    const uint32_t want[] = {fb, b, 1000, 5};
    for (unsigned i = 0; i < sizeof params / sizeof *params; i++) {
        GLC("glGetIntegerv", I(params[i]), I(value));
        kept = kept && rd32(value) == want[i];
    }
    bool invalid = EGLC("eglSwapBuffers", I(d), I(0));
    uint32_t egl_error = (uint32_t)EGLC("eglGetError");
    const uint8_t red[] = {255, 0, 0, 255};
    printf("swap %d presented %u (%u,%u,%u,%u) state %d GL error %#x invalid swap %d EGL error %#x\n",
           swap, gl64_presented_count, gl64_presented_pixel[0], gl64_presented_pixel[1],
           gl64_presented_pixel[2], gl64_presented_pixel[3], kept, error, invalid, egl_error);
    bool pixels = capture ? gl64_presented_count == 1 && !memcmp(gl64_presented_pixel, red, sizeof red)
                          : gl64_presented_count == 0;
    bool rejected = true;
    if (capture && deferred == DEFER_NONE) {
        gl64_reject_frame = true;
        rejected = !EGLC("eglSwapBuffers", I(d), I(window)) && gl64_presented_count == 1;
        printf("rejected frame reported as failure %d\n", rejected);
    }
    bool released = true;
    if (deferred == DEFER_CONTEXT) {
        released = EGLC("eglMakeCurrent", I(d), I(0), I(0), I(0)) && !EGLC("eglGetCurrentContext") &&
                   !EGLC("eglDestroyContext", I(d), I(ctx)) && EGLC("eglGetError") == 0x3006;
    } else if (deferred == DEFER_READ_SURFACE) {
        released = EGLC("eglReleaseThread") && !EGLC("eglGetCurrentSurface", I(read)) &&
                   !EGLC("eglDestroySurface", I(d), I(previous)) && EGLC("eglGetError") == 0x300d;
    }
    if (deferred != DEFER_NONE)
        printf("deferred object freed at unbind: %d\n", released);
    return !(swap && pixels && kept && error == 0x0500 && !invalid && egl_error == 0x300d && released && rejected);
}

static int fallback_size(void)
{
    gaddr d = EGLC("eglGetDisplay", I(0x1234));
    gaddr ctx = EGLC("eglGetCurrentContext"), id = galloc(4);
    if (!EGLC("eglQueryContext", I(d), I(ctx), I(0x3028), I(id)))
        return 1;
    int32_t attrs[] = {0x3028, (int32_t)rd32(id), EGL_SURFACE_TYPE_, EGL_PBUFFER_BIT_, EGL_NONE_};
    gaddr cfgs = galloc(8), n = galloc(4), w = galloc(4), h = galloc(4);
    if (!EGLC("eglChooseConfig", I(d), I(ints(attrs, sizeof attrs / 4)), I(cfgs), I(1), I(n)) || !rd32(n))
        return 1;
    gl64_fallback_height = 300;
    gaddr s = EGLC("eglCreateWindowSurface", I(d), I(rd64(cfgs)), I(0), I(0));
    if (!s || !EGLC("eglMakeCurrent", I(d), I(s), I(s), I(ctx)) ||
        !EGLC("eglQuerySurface", I(d), I(s), I(EGL_WIDTH_), I(w)) ||
        !EGLC("eglQuerySurface", I(d), I(s), I(EGL_HEIGHT_), I(h)) || !EGLC("eglSwapBuffers", I(d), I(s)))
        return 2;
    gl64_capture_window = gl64_reject_open = true;
    bool failed = !EGLC("eglCreateWindowSurface", I(d), I(rd64(cfgs)), I(0x42), I(0));
    printf("headless fallback %ux%u, rejected open reported as failure %d\n", rd32(w), rd32(h), failed);
    return !(rd32(w) == 400 && rd32(h) == 300 && failed);
}

#define FLUSH_ARG(x) I(x)
#define FLUSH_HOST_GET (void (*)(unsigned, unsigned, void **))tg64_dlsym("libGL.so.1", "glGetBufferPointerv", "glXGetProcAddressARB")
#include "../../tests/gl_flush.h"
#define TEST_DEBUG_FN DEBUG_FN
#define TEST_DEBUG_HOST_GET (void (*)(unsigned, void **))tg64_dlsym("libGL.so.1", "glGetPointerv", "glXGetProcAddressARB")
#include "../../tests/gl_contexts.h"

int main(int argc, char **argv)
{
    mem = mmap(NULL, WINDOW, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    for (const tg64_lib *const *l = (const tg64_lib *const[]){&tg_lib_gl, &tg_lib_egl, NULL}; *l; l++)
        if ((*l)->bind)
            (*l)->bind();
    gl_context();
    if (argc > 2 && strcmp(argv[1], "--names") == 0)
        return resolve_names(argv[2]);
    if (argc > 1 && strcmp(argv[1], "--errno") == 0)
        return errno_out();
    if (argc > 1 && strcmp(argv[1], "--egl-extensions") == 0)
        return egl_extensions();
    if (argc > 2 && strcmp(argv[1], "--egl-names") == 0)
        return egl_names(argv[2]);
    if (argc > 1 && strcmp(argv[1], "--fallback-size") == 0)
        return fallback_size();
    if (argc > 1 && strcmp(argv[1], "--window-size") == 0)
        return window_size();
    if (argc > 1 && strcmp(argv[1], "--debug-output") == 0)
        return debug_output();
    if (argc > 1 && strcmp(argv[1], "--flush-invalid") == 0)
        return invalid_map_flush();
    if (argc > 1 && strcmp(argv[1], "--map-contexts") == 0)
        return separate_buffer_maps();
    if (argc > 1 && strcmp(argv[1], "--debug-contexts") == 0)
        return separate_debug_callbacks();
    if (argc > 1 && strcmp(argv[1], "--swap-readback") == 0)
        return swap_readback(true, DEFER_NONE);
    if (argc > 1 && strcmp(argv[1], "--swap-destroyed-context") == 0)
        return swap_readback(true, DEFER_CONTEXT);
    if (argc > 1 && strcmp(argv[1], "--swap-destroyed-read-surface") == 0)
        return swap_readback(true, DEFER_READ_SURFACE);
    scenario(argc > 1 ? argv[1] : NULL);
    return window_default_config() ? 0 : 4;
}
