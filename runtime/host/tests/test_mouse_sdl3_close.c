/* Exercise closing the SDL window that owns a generic relative mouse capture. */
#include <assert.h>

#include "../window_sdl3.c"

int main(void)
{
    assert(SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy"));
    assert(SDL_Init(SDL_INIT_VIDEO));
    g_lock = SDL_CreateMutex();
    assert(g_lock);

    open_req req = { .title = "mouse close test", .width = 320, .height = 240 };
    do_open(&req);
    sdl_win *w = req.out;
    assert(w);
    rl_mouse_declare();
    assert(rl_settings_set("input.mouse.mode", "delta") == RL_SETTING_OK);
    int32_t dx, dy;
    rl_mouse_take(&dx, &dy);

    mouse_input_event(&(SDL_Event){ .button = { .type = SDL_EVENT_MOUSE_BUTTON_DOWN,
                                         .windowID = w->id, .button = SDL_BUTTON_LEFT } });
    assert(rl_mouse_captured());
    assert(SDL_GetWindowRelativeMouseMode(w->w));
    do_close(w);
    assert(g_grab == NULL);
    assert(!rl_mouse_captured());

    SDL_DestroyMutex(g_lock);
    SDL_Quit();
    return 0;
}
