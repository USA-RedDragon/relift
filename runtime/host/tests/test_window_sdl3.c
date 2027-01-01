#include "runner.h"

#include <relift/settings.h>
#include <relift/window.h>
#include <SDL3/SDL.h>

TEST(window_sdl3_requests_native_pixels)
{
    CHECK(SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy"));
    rl_settings_reset();
    rl_settings_declare_runtime();
    const rl_window_backend *b = rl_host_window_backend();
    CHECK_EQ(b->init(), 0);
    rl_window *w = rl_window_open_rgb(b, "density", 640, 360);
    CHECK(w != NULL);
    int n = 0;
    SDL_Window **windows = SDL_GetWindows(&n);
    CHECK_EQ(n, 1);
    SDL_WindowFlags flags = SDL_GetWindowFlags(windows[0]);
    SDL_Renderer *ready = SDL_GetRenderer(windows[0]);
#if defined(__APPLE__) || defined(RL_SDL_PREPARE_PRESENT)
    CHECK(ready != NULL);
    const uint8_t rgb[3] = { 0, 0, 0 };
    CHECK(rl_window_present_rgb(w, rgb, 1, 1));
    CHECK(SDL_GetRenderer(windows[0]) == ready);
#else
    CHECK(ready == NULL);
#endif
    int pw, ph;
    CHECK(SDL_GetWindowSizeInPixels(windows[0], &pw, &ph));
    uint32_t width, height;
    b->size(w, &width, &height);
    SDL_free(windows);
    b->close(w);
    SDL_Quit();
    CHECK(flags & SDL_WINDOW_HIGH_PIXEL_DENSITY);
    CHECK_EQ(width, (uint32_t)pw);
    CHECK_EQ(height, (uint32_t)ph);
}
