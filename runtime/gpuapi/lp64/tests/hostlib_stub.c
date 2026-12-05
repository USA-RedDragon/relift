/**
 * @file hostlib_stub.c
 * @brief The two host library calls tg.c makes, for the harnesses that link tg.c without the runtime core.
 */
#include "../tg64.h"
#include "hostlib.h"

#include <dlfcn.h>

void *rl_hostlib_open(const char *const *names)
{
    for (; names && *names; names++) {
        void *lib = dlopen(*names, RTLD_NOW | RTLD_LOCAL);
        if (lib)
            return lib;
    }
    return NULL;
}

void *rl_hostlib_sym(void *lib, const char *name) { return lib ? dlsym(lib, name) : NULL; }

void *tg64_present_open(uint32_t *w, uint32_t *h)
{
    if (!*w || !*h) {
        *w = 160;
        *h = 120;
    }
    return 0;
}

void tg64_present(void *window, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    (void)window;
    (void)rgba;
    (void)w;
    (void)h;
}

void tg64_present_close(void *window) { (void)window; }
