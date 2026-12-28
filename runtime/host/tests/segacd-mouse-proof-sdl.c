#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

static const struct { Uint64 at; float dx, dy; SDL_MouseButtonFlags buttons; } script[] = {
    {250, 23, -11, 0}, {500, 0, 0, SDL_BUTTON_LMASK}, {610, 0, 0, 0},
    {700, -35, 17, 0}, {770, 0, 0, SDL_BUTTON_LMASK}, {880, 0, 0, 0},
    {950, 6, 9, 0}, {1040, 0, 0, SDL_BUTTON_RMASK}, {1150, 0, 0, 0},
    {1240, 0, 0, SDL_BUTTON_RMASK}, {1350, 0, 0, 0},
    {1550, 0, 0, SDL_BUTTON_MMASK}, {1660, 0, 0, 0},
    {1750, -130, -120, 0}, {1850, 180, 175, 0}, {1950, 180, 175, 0}, {2050, -3, -4, 0},
    {2150, 0, 0, SDL_BUTTON_LMASK}, {2270, 0, 0, 0},
    {3100, 0, 0, SDL_BUTTON_LMASK}, {3220, 0, 0, 0},
    {3390, 0, 0, SDL_BUTTON_LMASK}, {3500, 0, 0, 0},
};
static size_t next;
static Uint64 started;
static SDL_MouseButtonFlags buttons;

bool SDLCALL SDL_WaitEventTimeout(SDL_Event *event, Sint32 timeout)
{
    bool (*wait_event)(SDL_Event *, Sint32) = (bool (*)(SDL_Event *, Sint32))dlsym(RTLD_NEXT, "SDL_WaitEventTimeout");
    if (!wait_event)
        abort();
    SDL_Window *window = SDL_GetKeyboardFocus();
    if (event && window) {
        const Uint64 now = SDL_GetTicks();
        if (!started)
            started = now;
        if (next < sizeof script / sizeof script[0] && now - started >= script[next].at) {
            buttons = script[next].buttons;
            *event = (SDL_Event){ .motion = { .type = SDL_EVENT_MOUSE_MOTION, .windowID = SDL_GetWindowID(window),
                                             .which = 0, .state = buttons, .x = 320, .y = 224,
                                             .xrel = script[next].dx, .yrel = script[next].dy } };
            fprintf(stderr, "test SDL mouse step %zu at %llu ms\n", next, (unsigned long long)(now - started));
            ++next;
            return true;
        }
    }
    return wait_event(event, timeout);
}

SDL_MouseButtonFlags SDLCALL SDL_GetMouseState(float *x, float *y)
{
    SDL_MouseButtonFlags (*state)(float *, float *) =
        (SDL_MouseButtonFlags (*)(float *, float *))dlsym(RTLD_NEXT, "SDL_GetMouseState");
    if (!state)
        abort();
    return state(x, y) | buttons;
}
