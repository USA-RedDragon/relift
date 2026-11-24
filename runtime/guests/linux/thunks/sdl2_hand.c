/**
 * @file sdl2_hand.c
 * @brief Hand-written SDL2 support: before any SDL function is bound, SDL
 * is given allocators over guest memory, so surface pixels, strings and
 * buffers SDL hands back are guest addressable without copies.
 */
#include "tg.h"

#include <stdio.h>

/** @brief Runs once before the SDL2 thunks bind (the init of libs/sdl2.toml). */
void tg_sdl2_init(void);

void tg_sdl2_init(void)
{
    int (*set)(void *, void *, void *, void *) =
        (int (*)(void *, void *, void *, void *))tg_dlsym("libSDL2-2.0.so.0", "SDL_SetMemoryFunctions", NULL);
    if (!set)
        tg_fail("SDL_SetMemoryFunctions", "missing in the host library libSDL2-2.0.so.0");
    if (set((void *)tg_heap_malloc, (void *)tg_heap_calloc, (void *)tg_heap_realloc, (void *)tg_heap_free) != 0)
        tg_fail("SDL_SetMemoryFunctions", "the host SDL refused guest-memory allocators");
}
