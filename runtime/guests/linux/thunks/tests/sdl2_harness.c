/**
 * @file sdl2_harness.c
 * @brief The SDL2 scenario on the host through the generated SDL2 thunks.
 */
#include "harness.h"

extern const tg_lib tg_lib_sdl2;

static uint32_t sdl(const char *name, const uint32_t *a, unsigned n)
{
    return harness_call(&tg_lib_sdl2, name, a, n);
}

static uint64_t sdl64(const char *name, const uint32_t *a, unsigned n)
{
    uint32_t lo = harness_call(&tg_lib_sdl2, name, a, n);
    return (uint64_t)ctx.edx << 32 | lo;
}

static double sdlf(const char *name, const uint32_t *a, unsigned n)
{
    int depth = ctx.x87_depth;
    harness_call(&tg_lib_sdl2, name, a, n);
    if (ctx.x87_depth != depth + 1) {
        fprintf(stderr, "harness: %s left nothing in st(0)\n", name);
        exit(2);
    }
    ctx.x87_depth--;
    long double v = 0;
    memcpy(&v, ctx.st0, 10);
    return (double)v;
}

static uint32_t guest_watch(uint32_t userdata, uint32_t event);

static uint32_t stand_in_watch(rl_ctx *c, uint8_t *m)
{
    return guest_watch(harness_arg(c, m, 0), harness_arg(c, m, 1));
}

static uint32_t guest_watch_fn(void)
{
    static uint32_t a;
    return a ? a : (a = harness_guest(stand_in_watch));
}

#include "sdl2_scenario.h"

int main(void)
{
    harness_init();
    scenario();
    return 0;
}
