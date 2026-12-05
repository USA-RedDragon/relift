/**
 * @file sdl2_native.c
 * @brief The oracle: the SDL2 scenario as a native i386 program against the
 * real i386 libSDL2, each function called with the scenario's 32-bit slots.
 */
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(void *) == 4, "build this for i386");

typedef uint32_t gaddr;
typedef uint32_t s;

static gaddr galloc(size_t n)
{
    return (gaddr)(uintptr_t)calloc(1, n);
}

static uint8_t *gp(gaddr a)
{
    return (uint8_t *)(uintptr_t)a;
}

static void *fn_of(const char *name)
{
    static void *lib;
    if (!lib)
        lib = dlopen("libSDL2-2.0.so.0", RTLD_NOW);
    void *f = lib ? dlsym(lib, name) : NULL;
    if (!f) {
        fprintf(stderr, "no %s\n", name);
        exit(3);
    }
    return f;
}

/** @brief A cdecl call with the scenario's slots, padded to 32: extra slots are harmless to a cdecl callee. */
#define SLOTS(T, R)                                                                                \
    static R T(const char *name, const uint32_t *a, unsigned n)                                    \
    {                                                                                              \
        uint32_t x[32] = {0};                                                                      \
        if (n > 32) {                                                                              \
            fprintf(stderr, "%s: %u slots\n", name, n);                                           \
            exit(3);                                                                               \
        }                                                                                          \
        if (n)                                                                                     \
            memcpy(x, a, 4 * n);                                                                   \
        return ((R(*)(s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, s, \
                      s, s, s))fn_of(name))(x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], x[8], x[9], x[10], \
                                             x[11], x[12], x[13], x[14], x[15], x[16], x[17], x[18], x[19],      \
                                             x[20], x[21], x[22], x[23], x[24], x[25], x[26], x[27], x[28],      \
                                             x[29], x[30], x[31]);                                               \
    }

SLOTS(sdl, uint32_t)
SLOTS(sdl64, uint64_t)
SLOTS(sdlf_ld, long double)

static double sdlf(const char *name, const uint32_t *a, unsigned n)
{
    return (double)sdlf_ld(name, a, n);
}

static uint32_t guest_watch(uint32_t userdata, uint32_t event);

static int native_watch(void *ud, void *ev)
{
    return (int)guest_watch((uint32_t)(uintptr_t)ud, (uint32_t)(uintptr_t)ev);
}

static uint32_t guest_watch_fn(void)
{
    return (uint32_t)(uintptr_t)native_watch;
}

static uint32_t guest_fopen(uint32_t path, uint32_t mode)
{
    return (uint32_t)(uintptr_t)fopen((const char *)(uintptr_t)path, (const char *)(uintptr_t)mode);
}

static const char *gfp_path(void)
{
    const char *p = getenv("THUNKGEN_FILE");
    return p ? p : "thunkgen-sdl2-file.bin";
}

static const char *gfp_text(void)
{
    static char t[64];
    FILE *f = fopen(gfp_path(), "rb");
    size_t n = f ? fread(t, 1, sizeof t - 1, f) : 0;
    t[n] = 0;
    if (f)
        fclose(f);
    return t;
}

#include <errno.h>

/** @brief The guest's errno: on i386 natively, the C library's own. */
static int *guest_errno(void) { return &errno; }

#include "sdl2_scenario.h"

int main(void)
{
    scenario();
    return 0;
}
