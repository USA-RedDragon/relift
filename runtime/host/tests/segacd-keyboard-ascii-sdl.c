#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <stdlib.h>

static const struct {
    SDL_Scancode scan;
    SDL_Keymod mods;
    bool down;
} script[] = {
    {SDL_SCANCODE_A, 0, true}, {SDL_SCANCODE_A, 0, false},
    {SDL_SCANCODE_RSHIFT, SDL_KMOD_RSHIFT, true},
    {SDL_SCANCODE_A, SDL_KMOD_RSHIFT, true}, {SDL_SCANCODE_A, SDL_KMOD_RSHIFT, false},
    {SDL_SCANCODE_1, SDL_KMOD_RSHIFT, true}, {SDL_SCANCODE_1, SDL_KMOD_RSHIFT, false},
    {SDL_SCANCODE_RSHIFT, 0, false},
    {SDL_SCANCODE_CAPSLOCK, SDL_KMOD_CAPS, true}, {SDL_SCANCODE_CAPSLOCK, SDL_KMOD_CAPS, false},
    {SDL_SCANCODE_A, SDL_KMOD_CAPS, true}, {SDL_SCANCODE_A, SDL_KMOD_CAPS, false},
    {SDL_SCANCODE_LSHIFT, SDL_KMOD_CAPS | SDL_KMOD_LSHIFT, true},
    {SDL_SCANCODE_A, SDL_KMOD_CAPS | SDL_KMOD_LSHIFT, true},
    {SDL_SCANCODE_A, SDL_KMOD_CAPS | SDL_KMOD_LSHIFT, false},
    {SDL_SCANCODE_1, SDL_KMOD_CAPS | SDL_KMOD_LSHIFT, true},
    {SDL_SCANCODE_1, SDL_KMOD_CAPS | SDL_KMOD_LSHIFT, false},
    {SDL_SCANCODE_LSHIFT, SDL_KMOD_CAPS, false},
    {SDL_SCANCODE_F7, SDL_KMOD_CAPS, true}, {SDL_SCANCODE_F7, SDL_KMOD_CAPS, false},
};

bool SDLCALL SDL_WaitEventTimeout(SDL_Event *event, Sint32 timeout)
{
    static size_t next;
    static Uint64 due;
    bool (*wait_event)(SDL_Event *, Sint32) = (bool (*)(SDL_Event *, Sint32))dlsym(RTLD_NEXT, "SDL_WaitEventTimeout");
    if (!wait_event)
        abort();
    SDL_Window *window = SDL_GetKeyboardFocus();
    if (event && window && next < sizeof script / sizeof script[0]) {
        const Uint64 now = SDL_GetTicks();
        if (!due)
            due = now + 250;
        if (now >= due) {
            const bool down = script[next].down;
            SDL_SetModState(script[next].mods);
            *event = (SDL_Event){ .key = { .type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP,
                                          .windowID = SDL_GetWindowID(window), .scancode = script[next].scan,
                                          .key = SDL_GetKeyFromScancode(script[next].scan, script[next].mods, true),
                                          .mod = script[next].mods, .down = down } };
            ++next;
            due = now + 65;
            return true;
        }
    }
    return wait_event(event, timeout);
}
