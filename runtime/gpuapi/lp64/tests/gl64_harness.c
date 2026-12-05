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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

uint64_t tg64_guest_symbol(const char *soname, const char *name)
{
    const tg64_lib *libs[] = {&tg_lib_gl, &tg_lib_egl};
    for (unsigned l = 0; l < 2; l++)
        if (strcmp(libs[l]->soname, soname) == 0)
            for (uint32_t i = 0; i < libs[l]->count; i++)
                if (strcmp(libs[l]->fns[i].name, name) == 0)
                    return 0x8000 + 16 * (uint64_t)i;
    return 0;
}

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
    scenario(argc > 1 ? argv[1] : NULL);
    return window_default_config() ? 0 : 4;
}
