/* Drive the SDL backend handlers with synthetic events. Relative mode uses SDL's dummy video driver;
   only the hardware button poll is injected (SDL_PushEvent doesn't change SDL_GetMouseState). */
#include <SDL3/SDL.h>
#include <assert.h>

static SDL_MouseButtonFlags held;
static SDL_MouseButtonFlags test_mouse_state(float *x, float *y)
{
    if (x) *x = 0;
    if (y) *y = 0;
    return held;
}

#define SDL_GetMouseState test_mouse_state
#include "../window_sdl3.c"
#undef SDL_GetMouseState

static rl_input_pointer sample_pointer(void)
{
    rl_input_snapshot s;
    publish();
    rl_input_sample(&s);
    return s.pointer;
}

static rl_input_pointer native_pointer(void)
{
    rl_input_hid_source source;
    rl_input_snapshot input;
    rl_mouse_hid_state mouse;
    rl_input_hid_prepare(&source);
    assert(rl_input_hid_snapshot(&source, true, &input, &mouse));
    assert(mouse.captured);
    return input.pointer;
}

static void button(sdl_win *w, Uint32 kind, Uint8 b)
{
    handle(&(SDL_Event){ .button = { .type = kind, .windowID = w->id, .button = b } });
}

static void empty_source(void *user, rl_input_snapshot *out)
{
    (void)user;
    (void)out;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy"));
    assert(SDL_Init(SDL_INIT_VIDEO));
    sdl_win w = { .w = SDL_CreateWindow("mouse test", 320, 240, 0) };
    assert(w.w);
    w.id = SDL_GetWindowID(w.w);
    g_lock = SDL_CreateMutex();
    g_wins = &w;
    rl_mouse_declare();
    bool generic = !strcmp(argv[1], "generic");
    if (generic) {
        assert(rl_settings_set("input.mouse.mode", "delta") == RL_SETTING_OK);
        int32_t dx, dy;
        rl_mouse_take(&dx, &dy);
    } else {
        rl_mouse_hid_request(true); /* Exercise native capture without a generic camera mode. */
    }
    held = SDL_BUTTON_LMASK;
    button(&w, SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT);
    assert(rl_mouse_captured());
    if (!strcmp(argv[1], "finalize") || !strcmp(argv[1], "handoff")) {
        bool handoff = !strcmp(argv[1], "handoff");
        /* A non-off setting alone is not a reader. */
        assert(rl_settings_set("input.mouse.mode", "delta") == RL_SETTING_OK);
        if (handoff) {
            int32_t dx, dy;
            assert(rl_mouse_take(&dx, &dy));
        }
        rl_mouse_hid_request(false);
        assert(rl_mouse_wanted() == handoff);
        (void)sample_pointer();
        assert(rl_mouse_captured() == handoff);
        assert(SDL_GetWindowRelativeMouseMode(w.w) == handoff);
    } else if (generic) {
        held |= SDL_BUTTON_X1MASK | SDL_BUTTON_X2MASK;
        mouse_input_event(&(SDL_Event){ .motion = { .type = SDL_EVENT_MOUSE_MOTION, .windowID = w.id,
                                             .xrel = 0.5f, .yrel = -0.5f } });
        mouse_input_event(&(SDL_Event){ .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .windowID = w.id,
                                            .x = 1, .y = 1 } });
        rl_input_pointer p = sample_pointer();
        assert(p.buttons == (1u << RL_PTR_LEFT)); /* The capture click stays visible, not X1/X2. */
        assert(p.dx == 1 && p.dy == -1 && p.wheel == 1 && p.wheel_x == 0);
        p = sample_pointer();
        assert(p.dx == 0 && p.dy == 0);
        int32_t dx, dy;
        assert(rl_mouse_take(&dx, &dy) && dx == 1 && dy == -1);
        assert(rl_settings_set("input.mouse.capture", "off") == RL_SETTING_OK);
        (void)sample_pointer();
        assert(rl_mouse_captured()); /* On the gate this setting only prevents new generic grabs. */
        rl_settings_declare_runtime();
        rl_app_set_game(1);
        assert(rl_settings_set("menu.shortcut", "f1_insert_escape") == RL_SETTING_OK);
        handle(&(SDL_Event){ .key = { .type = SDL_EVENT_KEY_DOWN, .down = true, .scancode = SDL_SCANCODE_ESCAPE,
                                       .key = SDLK_ESCAPE } });
        assert(rl_menu_state() == RL_MENU_PAUSE); /* Dispatch still sees the generic key first. */
    } else if (!strcmp(argv[1], "fraction")) {
        SDL_Event move = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .windowID = w.id,
                                       .xrel = 0.5f, .yrel = -0.5f } };
        mouse_input_event(&move);
        for (int i = 0; i < 4; ++i) {
            rl_input_pointer p = sample_pointer();
            assert(p.dx == 0 && p.dy == 0);
        }
        mouse_input_event(&move);
        rl_input_pointer p = sample_pointer();
        assert(p.dx == 1 && p.dy == -1);
        p = sample_pointer();
        assert(p.dx == 0 && p.dy == 0);
    } else if (!strcmp(argv[1], "source-round-trip")) {
        SDL_Event move = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .windowID = w.id,
                                       .xrel = 0.75f, .yrel = -0.75f } };
        SDL_Event wheel = { .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .windowID = w.id,
                                       .x = 0.75f, .y = -0.75f } };
        mouse_input_event(&move);
        mouse_input_event(&wheel);
        rl_input_pointer p = sample_pointer();
        assert(p.dx == 0 && p.dy == 0 && p.wheel_x == 0 && p.wheel == 0);
        rl_input_set_source(empty_source, NULL);
        rl_input_set_source(NULL, NULL);
        move.motion.xrel = wheel.wheel.x = 0.25f;
        move.motion.yrel = wheel.wheel.y = -0.25f;
        mouse_input_event(&move);
        mouse_input_event(&wheel);
        p = sample_pointer();
        fprintf(stderr, "after source round trip: dx=%d dy=%d wheel_x=%d wheel_y=%d\n", p.dx, p.dy, p.wheel_x, p.wheel);
        assert(p.dx == 0 && p.dy == 0 && p.wheel_x == 0 && p.wheel == 0);
        move.motion.xrel = wheel.wheel.x = 0.75f;
        move.motion.yrel = wheel.wheel.y = -0.75f;
        mouse_input_event(&move);
        mouse_input_event(&wheel);
        p = sample_pointer();
        assert(p.dx == 1 && p.dy == -1 && p.wheel_x == 1 && p.wheel == -1);
    } else if (!strcmp(argv[1], "request-restart")) {
        (void)sample_pointer();
        (void)native_pointer();
        SDL_Event move = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .windowID = w.id,
                                       .xrel = 9, .yrel = -4 } };
        SDL_Event wheel = { .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .windowID = w.id, .x = 2, .y = -3 } };
        mouse_input_event(&move);
        mouse_input_event(&wheel);
        /* The native reader changes twice without an intervening SDL update. */
        rl_mouse_hid_request(false);
        rl_mouse_hid_request(true);
        (void)sample_pointer();
        rl_input_pointer p = native_pointer();
        fprintf(stderr, "after native restart: dx=%d dy=%d wheel_x=%d wheel_y=%d\n", p.dx, p.dy, p.wheel_x, p.wheel);
        assert(p.dx == 0 && p.dy == 0 && p.wheel_x == 0 && p.wheel == 0);
        mouse_input_event(&move);
        mouse_input_event(&wheel);
        (void)sample_pointer();
        p = native_pointer();
        assert(p.dx == 9 && p.dy == -4 && p.wheel_x == 2 && p.wheel == -3);
    } else if (!strcmp(argv[1], "clamp")) {
        mouse_input_event(&(SDL_Event){ .motion = { .type = SDL_EVENT_MOUSE_MOTION, .windowID = w.id,
                                             .xrel = 0x1p32f, .yrel = -0x1p32f } });
        mouse_input_event(&(SDL_Event){ .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .windowID = w.id,
                                            .x = 0x1p32f, .y = -0x1p32f } });
        rl_input_pointer p = sample_pointer();
        assert(p.dx == INT32_MAX && p.dy == INT32_MIN);
        assert(p.wheel_x == INT32_MAX && p.wheel == INT32_MIN);
        p = sample_pointer();
        assert(p.dx == 0 && p.dy == 0 && p.wheel_x == 0 && p.wheel == 0);
    } else if (!strcmp(argv[1], "capture")) {
        assert(sample_pointer().buttons == 0);
        assert(sample_pointer().buttons == 0);
        held = 0;
        button(&w, SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT);
        (void)sample_pointer();
        held = SDL_BUTTON_LMASK | SDL_BUTTON_RMASK | SDL_BUTTON_MMASK | SDL_BUTTON_X1MASK | SDL_BUTTON_X2MASK;
        button(&w, SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT);
        assert(sample_pointer().buttons == ((1u << (RL_PTR_FORWARD + 1)) - 1));
        mouse_input_event(&(SDL_Event){ .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .windowID = w.id,
                                            .x = -1.5f, .y = 2.0f } });
        rl_input_pointer p = sample_pointer();
        assert(p.wheel_x == -1 && p.wheel == 2);
        mouse_input_event(&(SDL_Event){ .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .windowID = w.id,
                                            .x = 0.5f, .direction = SDL_MOUSEWHEEL_FLIPPED } });
        assert(sample_pointer().wheel_x == -1);
    } else {
        held = SDL_BUTTON_RMASK;
        button(&w, SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT);
        button(&w, SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_RIGHT);
        assert(sample_pointer().buttons == (1u << RL_PTR_RIGHT));
        mouse_input_event(&(SDL_Event){ .motion = { .type = SDL_EVENT_MOUSE_MOTION, .windowID = w.id, .xrel = 5 } });
        mouse_input_event(&(SDL_Event){ .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .windowID = w.id, .y = 2 } });
        if (!strcmp(argv[1], "focus"))
            handle(&(SDL_Event){ .window = { .type = SDL_EVENT_WINDOW_FOCUS_LOST, .windowID = w.id } });
        else {
            assert(!strcmp(argv[1], "escape"));
            handle(&(SDL_Event){ .key = { .type = SDL_EVENT_KEY_DOWN, .down = true, .scancode = SDL_SCANCODE_ESCAPE } });
        }
        assert(!rl_mouse_captured());
        rl_input_pointer p = sample_pointer();
        assert(p.dx == 0 && p.dy == 0 && p.wheel == 0 && p.buttons == 0);
    }
    mouse_release();
    SDL_DestroyWindow(w.w);
    SDL_DestroyMutex(g_lock);
    SDL_Quit();
    return 0;
}
