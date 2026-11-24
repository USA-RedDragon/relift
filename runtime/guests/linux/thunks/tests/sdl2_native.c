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

#define SLOTS(T, R)                                                                                \
    static R T(const char *name, const uint32_t *a, unsigned n)                                    \
    {                                                                                              \
        void *f = fn_of(name);                                                                     \
        switch (n) {                                                                               \
        case 0: return ((R(*)(void))f)();                                                          \
        case 1: return ((R(*)(s))f)(a[0]);                                                         \
        case 2: return ((R(*)(s, s))f)(a[0], a[1]);                                                \
        case 3: return ((R(*)(s, s, s))f)(a[0], a[1], a[2]);                                       \
        case 4: return ((R(*)(s, s, s, s))f)(a[0], a[1], a[2], a[3]);                              \
        case 5: return ((R(*)(s, s, s, s, s))f)(a[0], a[1], a[2], a[3], a[4]);                     \
        case 6: return ((R(*)(s, s, s, s, s, s))f)(a[0], a[1], a[2], a[3], a[4], a[5]);            \
        case 8: return ((R(*)(s, s, s, s, s, s, s, s))f)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]); \
        default: fprintf(stderr, "%s: %u slots\n", name, n); exit(3);                              \
        }                                                                                          \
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

#include "sdl2_scenario.h"

int main(void)
{
    scenario();
    return 0;
}
