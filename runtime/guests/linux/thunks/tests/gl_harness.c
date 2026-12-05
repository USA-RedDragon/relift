/**
 * @file gl_harness.c
 * @brief The GL scenario on the host through the generated GL thunks. The
 * context comes from the host's EGL directly (EGL is not wrapped yet); every
 * GL call goes through its thunk with i386 slots and guest-window data.
 */
#include "harness.h"

#include "gl_context.h"

extern const tg_lib tg_lib_gl;

static uint32_t glc(const char *name, const uint32_t *a, unsigned n)
{
    return harness_call(&tg_lib_gl, name, a, n);
}

#include "gl_scenario.h"

int main(void)
{
    harness_init();
    gl_context(W, H);
    scenario();
    return 0;
}
