/* Exercise the SDL event loop with a virtual pad and deterministic monotonic time. */
#include "core.h"
#include "menu_int.h"
#include <SDL3/SDL.h>
#include <assert.h>

static uint64_t g_test_clock;
static uint64_t test_clock_ns(void) { return g_test_clock; }
static SDL_Surface *g_presented;
static bool g_capture_present;

static bool capture_present(SDL_Renderer *r)
{
    if (g_capture_present) {
        assert(!g_presented);
        /* The backbuffer is only valid before present. Read the full output, then restore SDL's state. */
        int width, height;
        SDL_RendererLogicalPresentation logical;
        assert(SDL_GetRenderLogicalPresentation(r, &width, &height, &logical));
        assert(SDL_SetRenderLogicalPresentation(r, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED));
        g_presented = SDL_RenderReadPixels(r, NULL);
        assert(g_presented);
        assert(SDL_SetRenderLogicalPresentation(r, width, height, logical));
    }
    return SDL_RenderPresent(r);
}

#include "present.h"

static unsigned snapshots;
static bool presented;

static void test_stats(rl_present *p, rl_present_stats *out)
{
    (void)p;
    *out = (rl_present_stats){ .presented = presented };
}

static uint8_t *test_snapshot(rl_present *p, uint32_t timeout, uint32_t *width, uint32_t *height)
{
    (void)p;
    (void)timeout;
    (void)width;
    (void)height;
    snapshots++;
    return NULL;
}

static void test_still(rl_present *p, const uint8_t *rgb, uint32_t width, uint32_t height)
{
    (void)p;
    (void)rgb;
    (void)width;
    (void)height;
}

static unsigned snapshot_requests;
void count_snapshot_request(void);

#define rl_snapshot_request count_snapshot_request
#define rl_present_stats_get test_stats
#define rl_present_snapshot test_snapshot
#define rl_present_still test_still
#define rl_clock_ns test_clock_ns
static unsigned power_sets, power_clears;
static bool power_held, power_fail;
static const char *power_driver = "dummy";

static const char *fake_video_driver(void) { return power_driver; }

static bool fake_saver_disable(void)
{
    assert(!power_held);
    power_sets++;
    if (power_fail)
        return false;
    return power_held = true;
}

static bool fake_saver_enable(void)
{
    assert(power_held);
    power_clears++;
    power_held = false;
    return true;
}

#define SDL_RenderPresent capture_present
#define SDL_GetCurrentVideoDriver fake_video_driver
#define SDL_DisableScreenSaver fake_saver_disable
#define SDL_EnableScreenSaver fake_saver_enable
#include "../window_sdl3.c"
#undef SDL_EnableScreenSaver
#undef SDL_DisableScreenSaver
#undef SDL_GetCurrentVideoDriver
#undef SDL_RenderPresent
#undef rl_clock_ns
#undef rl_snapshot_request

void count_snapshot_request(void) { snapshot_requests++; }

static bool done_after_one(void *arg)
{
    bool *done = arg;
    bool previous = *done;
    *done = true;
    return previous;
}

static void tick(uint64_t ms)
{
    g_test_clock = ms * 1000000;
    SDL_Event wake = { .type = SDL_EVENT_USER };
    assert(SDL_PushEvent(&wake));
    bool done = false;
    sdl_run(done_after_one, &done);
}

static void pad_button(SDL_GamepadButton button, bool down)
{
    assert(SDL_SetJoystickVirtualButton(SDL_GetGamepadJoystick(g_pads[0]), (int)button, down));
    SDL_UpdateJoysticks();
    assert(SDL_GetGamepadButton(g_pads[0], button) == down);
}

static void safe_defaults(void)
{
    assert(rl_menu_state() == RL_MENU_CLOSED);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, true);
    pad_button(SDL_GAMEPAD_BUTTON_START, true);
    tick(100);
    tick(1200);
    assert(rl_menu_state() == RL_MENU_CLOSED); /* gameplay uses Back + Start */
    rl_input_snapshot sample;
    rl_input_sample(&sample);
    const unsigned chord = 1u << RL_BTN_BACK | 1u << RL_BTN_START;
    assert((sample.pads[0].buttons & chord) == chord);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, false);
    pad_button(SDL_GAMEPAD_BUTTON_START, false);
    tick(1300);
    assert(rl_settings_set("input.menu", "gamepad:back&gamepad:start@1s") == RL_SETTING_OK);
    pad_button(SDL_GAMEPAD_BUTTON_START, true);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, true);
    tick(1500);
    tick(2499);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    tick(2500);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    rl_menu_dismiss();
    pad_button(SDL_GAMEPAD_BUTTON_BACK, false);
    pad_button(SDL_GAMEPAD_BUTTON_START, false);
    assert(rl_settings_set("input.menu", "") == RL_SETTING_OK);
    pad_button(SDL_GAMEPAD_BUTTON_GUIDE, true);
    tick(2600);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    pad_button(SDL_GAMEPAD_BUTTON_GUIDE, false);
    tick(2700);
    rl_menu_dismiss();
    pad_button(SDL_GAMEPAD_BUTTON_TOUCHPAD, true);
    tick(2800);
    assert(rl_menu_state() == RL_MENU_PAUSE);
}

static void steam_owned_guide_uses_a_hold(void)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.vendor_id = 0x28de;
    desc.product_id = 0x11ff;
    desc.name = "Steam Virtual Gamepad";
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    assert(id);
    tick(6000);
    assert(g_pads[0]);
    assert(rl_settings_set("input.menu", "") == RL_SETTING_OK);
    pad_button(SDL_GAMEPAD_BUTTON_GUIDE, true);
    tick(6100);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    pad_button(SDL_GAMEPAD_BUTTON_GUIDE, false);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, true);
    tick(6200);
    rl_input_snapshot sample;
    rl_input_sample(&sample);
    assert(sample.pads[0].buttons & (1u << RL_BTN_BACK));
    pad_button(SDL_GAMEPAD_BUTTON_START, true);
    tick(6300);
    tick(7299);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    rl_input_sample(&sample);
    const unsigned chord = 1u << RL_BTN_BACK | 1u << RL_BTN_START;
    assert((sample.pads[0].buttons & chord) == chord);
    tick(7300);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    tick(8400);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, false);
    pad_button(SDL_GAMEPAD_BUTTON_START, false);
    tick(8500);
    rl_menu_dismiss();
    assert(rl_settings_set("input.menu", "gamepad:back&gamepad:start@250ms") == RL_SETTING_OK);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, true);
    pad_button(SDL_GAMEPAD_BUTTON_START, true);
    tick(8600);
    tick(8850);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, false);
    pad_button(SDL_GAMEPAD_BUTTON_START, false);
    tick(8900);
    rl_menu_dismiss();
    assert(SDL_DetachVirtualJoystick(id));
    tick(9000);
}

static void pause_capture(void)
{
    const char *dir = getenv("RELIFT_MENU_SHOTS");
    if (!dir || !*dir)
        return;
    rl_menu_view(1920, 1080, 0);
    uint32_t w, h;
    int32_t damage[4];
    const uint8_t *pixels = rl_menu_pixels(&w, &h, damage);
    char path[512];
    snprintf(path, sizeof path, "%s/r576-paused-from-binding.png", dir);
    assert(pixels && rl_png_write_rgb(path, w, h, pixels, (size_t)w * 4, false));
}

static void configured_binding_toggles_without_leaking_held_inputs(void)
{
    assert(rl_settings_set("input.menu", "gamepad:back&gamepad:start@250ms") == RL_SETTING_OK);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, true);
    tick(3100);
    pad_button(SDL_GAMEPAD_BUTTON_START, true);
    tick(3200);
    tick(3450);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    pause_capture();
    tick(3500);
    assert(rl_menu_state() == RL_MENU_PAUSE); /* one transition for this hold */
    pad_button(SDL_GAMEPAD_BUTTON_START, false);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, false);
    tick(3600);

    pad_button(SDL_GAMEPAD_BUTTON_BACK, true);
    tick(4000);
    pad_button(SDL_GAMEPAD_BUTTON_START, true);
    tick(4100);
    tick(4349);
    assert(rl_menu_state() == RL_MENU_PAUSE); /* must wait for the chord, not Start's normal Back action */
    tick(4350);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    rl_input_snapshot sample;
    rl_input_sample(&sample);
    const unsigned chord = 1u << RL_BTN_BACK | 1u << RL_BTN_START;
    assert(!(sample.pads[0].buttons & chord));
    tick(4500);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    pad_button(SDL_GAMEPAD_BUTTON_START, false);
    tick(4600);
    rl_input_sample(&sample);
    assert(!(sample.pads[0].buttons & chord));
    pad_button(SDL_GAMEPAD_BUTTON_BACK, false);
    tick(4700);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, true);
    tick(4800);
    rl_input_sample(&sample);
    assert(sample.pads[0].buttons & 1u << RL_BTN_BACK);
    pad_button(SDL_GAMEPAD_BUTTON_BACK, false);
    tick(4900);

    assert(rl_settings_set("input.menu", "key:f5") == RL_SETTING_OK);
    SDL_Event f5 = { .key = { .type = SDL_EVENT_KEY_DOWN, .scancode = SDL_SCANCODE_F5, .key = SDLK_F5, .down = true } };
    handle(&f5);
    tick(5000);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    f5.key.type = SDL_EVENT_KEY_UP;
    f5.key.down = false;
    handle(&f5);
    tick(5100);
    f5.key.type = SDL_EVENT_KEY_DOWN;
    f5.key.down = true;
    handle(&f5);
    tick(5200);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    rl_input_sample(&sample);
    assert(!(sample.keys[SDL_SCANCODE_F5 / 64] & 1ull << (SDL_SCANCODE_F5 % 64)));
    f5.key.type = SDL_EVENT_KEY_UP;
    f5.key.down = false;
    handle(&f5);

    /* An explicit copy of a built-in binding must not trigger both handlers. */
    assert(rl_settings_set("input.menu", "key:f1") == RL_SETTING_OK);
    SDL_Event f1 = { .key = { .type = SDL_EVENT_KEY_DOWN, .scancode = SDL_SCANCODE_F1, .key = SDLK_F1, .down = true } };
    handle(&f1);
    tick(5300);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    f1.key.type = SDL_EVENT_KEY_UP;
    f1.key.down = false;
    handle(&f1);
    tick(5400);
    f1.key.type = SDL_EVENT_KEY_DOWN;
    f1.key.down = true;
    handle(&f1);
    tick(5500);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    rl_input_sample(&sample);
    assert(!(sample.keys[SDL_SCANCODE_F1 / 64] & 1ull << (SDL_SCANCODE_F1 % 64)));
}

static void vertical_stick_capture_matches_gameplay(void)
{
    static const rl_control_decl controls[] = { { "a", RL_CONTROL_BUTTON, "gamepad:south", NULL } };
    static const rl_port_decl port = { "p1", "pad", 1, controls };
    rl_ports_reset();
    rl_ports_declare(&port, 1);
    const struct { SDL_GamepadAxis axis; const char *binding; } cases[] = {
        { SDL_GAMEPAD_AXIS_LEFTY, "gamepad:south,gamepad:left_y+" },
        { SDL_GAMEPAD_AXIS_RIGHTY, "gamepad:south,gamepad:right_y+" },
    };
    SDL_Joystick *joystick = SDL_GetGamepadJoystick(g_pads[0]);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        assert(SDL_SetJoystickVirtualAxis(joystick, cases[i].axis, -32768));
        tick(5510 + 100 * i);
        rl_input_snapshot sample;
        rl_input_sample(&sample);
        assert((i ? sample.pads[0].ry : sample.pads[0].ly) == 32767);
        assert(SDL_SetJoystickVirtualAxis(joystick, cases[i].axis, 0));
        tick(5520 + 100 * i);

        rl_menu_open(RL_MENU_SETTINGS, false);
        assert(rl_menu_show_page("Controls"));
        char title[64], rows[32][128];
        unsigned count = rl_menu_test_rows(title, sizeof title, rows, 32);
        unsigned row = 0;
        while (row < count && strcmp(rows[row], "A"))
            row++;
        assert(row < count);
        for (unsigned step = 0; step < count && rl_menu_test_focus() != (int)row; step++)
            rl_menu_nav(RL_MENU_DOWN);
        rl_menu_nav(RL_MENU_ACCEPT);
        assert(rl_menu_capturing());
        assert(SDL_SetJoystickVirtualAxis(joystick, cases[i].axis, -32768));
        tick(5530 + 100 * i);
        assert(!rl_menu_capturing());
        assert(!strcmp(rl_setting_binding("bind.p1.a"), cases[i].binding));
        rl_menu_dismiss();
        assert(SDL_SetJoystickVirtualAxis(joystick, cases[i].axis, 0));
        tick(5540 + 100 * i);
    }
    rl_ports_reset();
}

static void fallback_draws_pause_menu(void)
{
    enum { width = 640, height = 360, game_size = 160 };
    static const uint8_t black[game_size * game_size * 3];
    sdl_win w = { .w = SDL_CreateWindow("fallback", width, height, SDL_WINDOW_HIDDEN),
                  .width = width, .height = height, .pres_tried = true };
    assert(w.w);
    w.r = SDL_CreateRenderer(w.w, "software");
    assert(w.r);
    rl_menu_view(width, height, 0);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    rl_menu_open(RL_MENU_PAUSE, false);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    g_capture_present = true;
    sdl_present_rgb(&w.head, black, game_size, game_size, game_size, game_size);
    g_capture_present = false;
    assert(g_presented);
    assert(g_presented->w == width && g_presented->h == height);
    unsigned nonblack = 0, in_bars = 0;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++) {
            uint8_t r, g, b;
            assert(SDL_ReadSurfacePixel(g_presented, x, y, &r, &g, &b, NULL));
            if (r | g | b) {
                nonblack++;
                if (x < (width - height) / 2 || x >= (width + height) / 2)
                    in_bars++;
            }
        }
    assert(nonblack > 0 && "SDL fallback presents no menu pixels over a black game");
    assert(in_bars > 0 && "SDL fallback clips the menu to the letterboxed game");
    SDL_DestroySurface(g_presented);
    g_presented = NULL;
    rl_menu_dismiss();
    SDL_DestroyRenderer(w.r);
    SDL_DestroyWindow(w.w);
}

static void compile_card_survives_a_requested_pad_without_pixels(void)
{
    static const rl_touchpad_guest guest = { .name = "test" };
    sdl_win w = { .width = 640, .height = 360 };
    uint32_t width, height;
    int32_t dirty[4];
    rl_touchpad_declare(&guest);
    rl_touchpad_set_touch_screen(true);
    rl_touchpad_view(0, 0, 1, NULL);
    assert(rl_touchpad_wanted());
    assert(!rl_touchpad_pixels(&width, &height, dirty));

    rl_warmup_view(w.width, w.height);
    rl_warmup_begin(100, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    uint64_t now = rl_clock_ns();
    const uint8_t *card = rl_warmup_pixels(now, &width, &height, dirty);
    assert(card && width == w.width && height == w.height);
    int32_t extent[4];
    rl_warmup_extent(extent);
    assert(extent[0] > 0 && extent[2] > extent[0]);
    assert(pad_pixels(&w, now, &width, &height, dirty) == card);
    assert(width == w.width && height == w.height);

    rl_warmup_reset();
    rl_touchpad_reset();
}

static void fullscreen_monitor_and_shortcuts(void)
{
    refresh_display_names();
    char names[2][128];
    assert(sdl_display_names(names, 2) == 1);
    assert(!strcmp(names[0], SDL_GetDisplayName(SDL_GetPrimaryDisplay())));
    assert(rl_settings_set("video.fullscreen_display", names[0]) == RL_SETTING_OK);
    assert(rl_settings_set("video.fullscreen", "true") == RL_SETTING_OK);
    open_req request = { .title = "Test window", .width = 320, .height = 240 };
    do_open(&request);
    assert(request.out);
    SDL_Window *window = request.out->w;
    assert(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN);
    assert(SDL_GetDisplayForWindow(window) == SDL_GetPrimaryDisplay());
    assert(rl_settings_set("video.fullscreen", "false") == RL_SETTING_OK);
    apply_fullscreen(NULL);
    assert(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
    SDL_Event key = { .key = { .type = SDL_EVENT_KEY_DOWN, .key = SDLK_RETURN, .mod = SDL_KMOD_ALT } };
    assert(menu_event(&key));
    assert(rl_setting_bool("video.fullscreen"));
    apply_fullscreen(NULL);
    assert(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN);
    key.key.key = SDLK_F11;
    key.key.mod = 0;
    assert(menu_event(&key));
    assert(!rl_setting_bool("video.fullscreen"));
    apply_fullscreen(NULL);
    assert(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
    sdl_close(&request.out->head);
    assert(rl_settings_set("video.fullscreen_display", NULL) == RL_SETTING_OK);
}

static void f12_key(bool down)
{
    SDL_Event e = { .key = { .type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP, .scancode = SDL_SCANCODE_F12,
                             .key = SDLK_F12, .down = down } };
    handle(&e);
}

static void f12_opens_the_menu_of_a_full_keyboard_guest_before_the_snapshot_key(void)
{
    assert(rl_menu_state() == RL_MENU_CLOSED);
    snapshot_requests = 0;
    f12_key(true);
    tick(6000);
    f12_key(false);
    tick(6100);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    assert(snapshot_requests == 1);
    rl_menu_full_keyboard(true);
    snapshot_requests = 0;
    f12_key(true);
    tick(6200);
    assert(rl_menu_state() == RL_MENU_PAUSE);
    assert(snapshot_requests == 0);
    f12_key(false);
    tick(6300);
    f12_key(true);
    tick(6400);
    assert(rl_menu_state() == RL_MENU_CLOSED);
    assert(snapshot_requests == 0);
    f12_key(false);
    tick(6500);
    rl_menu_full_keyboard(false);
}

static void keyboard_without_a_background(void)
{
    sdl_win window = { .w = SDL_CreateWindow("Keyboard", 320, 240, 0), .width = 320, .height = 240 };
    assert(window.w && !g_wins);
    window.pres = (rl_present *)(void *)&window;
    g_wins = &window;
    g_te.lock = SDL_CreateMutex();
    assert(g_te.lock);
    for (unsigned i = 0; i < 2; ++i) {
        presented = i != 0;
        assert(te_show());
        assert(g_te.on && !g_te.under && g_te.w == &window);
        assert(SDL_TextInputActive(window.w));
        assert(snapshots == i);
        te_hide();
        assert(!SDL_TextInputActive(window.w));
    }
    SDL_DestroyMutex(g_te.lock);
    g_te.lock = NULL;
    g_wins = NULL;
    SDL_DestroyWindow(window.w);
}

typedef struct feedback_fixture {
    SDL_JoystickID joystick;
    SDL_WindowID window;
    int phase, close_requests;
    bool ok, close_ok;
    Uint16 rumble;
    Uint8 red;
    uint8_t trigger[47];
} feedback_fixture;

static bool SDLCALL record_rumble(void *user, Uint16 low, Uint16 high)
{
    (void)high;
    ((feedback_fixture *)user)->rumble = low;
    return true;
}

static bool SDLCALL record_led(void *user, Uint8 red, Uint8 green, Uint8 blue)
{
    (void)green;
    (void)blue;
    ((feedback_fixture *)user)->red = red;
    return true;
}

static bool SDLCALL record_effect(void *user, const void *payload, int bytes)
{
    feedback_fixture *f = user;
    if (bytes != (int)sizeof f->trigger)
        return false;
    SDL_memcpy(f->trigger, payload, sizeof f->trigger);
    return true;
}

static SDL_JoystickID virtual_pad(feedback_fixture *f)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.vendor_id = 0x054c;
    desc.product_id = 0x0ce6;
    desc.name = "Synthetic DualSense";
    desc.userdata = f;
    desc.Rumble = record_rumble;
    desc.SetLED = record_led;
    desc.SendEffect = record_effect;
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    if (id) {
        char guid[33], mapping[176];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
        SDL_snprintf(mapping, sizeof mapping, "%s,Synthetic DualSense,a:b0,b:b1,leftx:a0,lefty:a1,type:ps5,", guid);
        if (SDL_AddGamepadMapping(mapping) < 0) {
            SDL_DetachVirtualJoystick(id);
            return 0;
        }
    }
    return id;
}

static bool focus_event(SDL_WindowID window, Uint32 type)
{
    SDL_Event event = {.window = { .type = type, .windowID = window }};
    return SDL_PushEvent(&event);
}

static void keep_window(void *user, rl_window *w, int event)
{
    (void)w;
    if (event == RL_WINDOW_CLOSE)
        ++((feedback_fixture *)user)->close_requests;
}

static bool feedback_next(void *user)
{
    feedback_fixture *f = user;
    const uint8_t motor[2] = {100, 0};
    const uint8_t led[3] = {16, 0, 0};
    const uint8_t next_led[3] = {32, 0, 0};
    const uint8_t trigger[47] = { [0] = 8, [21] = 0x21, [22] = 0xf0, [23] = 3 };
    const uint8_t next_trigger[47] = { [0] = 4, [10] = 0x21, [11] = 0xe0, [12] = 3 };
    switch (f->phase++) {
    case 0: return false;
    case 1:
        f->ok &= rl_pad_output(0, RL_PAD_OUTPUT_RUMBLE, motor, sizeof motor) == RL_PAD_OUTPUT_ACCEPTED;
        f->ok &= rl_pad_output(0, RL_PAD_OUTPUT_LED, led, sizeof led) == RL_PAD_OUTPUT_ACCEPTED;
        f->ok &= rl_pad_output(0, RL_PAD_OUTPUT_EFFECT, trigger, sizeof trigger) == RL_PAD_OUTPUT_ACCEPTED;
        f->ok &= f->rumble == 25700 && f->red == 16 && f->trigger[21] == 0x21;
        f->ok &= focus_event(f->window, SDL_EVENT_WINDOW_FOCUS_LOST);
        return false;
    case 2:
        f->ok &= f->rumble == 0 && f->trigger[10] == 5 && f->trigger[21] == 5;
        f->ok &= rl_pad_output(0, RL_PAD_OUTPUT_LED, next_led, sizeof next_led) == RL_PAD_OUTPUT_ACCEPTED;
        f->ok &= rl_pad_output(0, RL_PAD_OUTPUT_EFFECT, next_trigger, sizeof next_trigger) == RL_PAD_OUTPUT_ACCEPTED;
        f->ok &= f->red == 16 && f->trigger[10] == 5 && f->trigger[21] == 5;
        f->ok &= focus_event(f->window, SDL_EVENT_WINDOW_FOCUS_GAINED);
        return false;
    case 3:
        f->ok &= f->rumble == 25700 && f->red == 32 && f->trigger[0] == 12 && f->trigger[10] == 0x21 && f->trigger[21] == 0x21;
        rl_menu_open(RL_MENU_PAUSE, false);
        return false;
    case 4:
        f->ok &= f->rumble == 0;
        rl_menu_dismiss();
        return false;
    case 5:
        f->ok &= f->rumble == 25700;
        f->ok &= SDL_DetachVirtualJoystick(f->joystick);
        return false;
    case 6:
        f->rumble = f->red = 0;
        SDL_zero(f->trigger);
        f->joystick = virtual_pad(f);
        f->ok &= f->joystick != 0;
        return false;
    case 7:
        f->ok &= f->rumble == 25700 && f->red == 32 && f->trigger[0] == 12 && f->trigger[10] == 0x21 && f->trigger[21] == 0x21;
        f->ok &= focus_event(f->window, SDL_EVENT_WINDOW_CLOSE_REQUESTED);
        return false;
    default:
        f->close_ok = rl_pad_output(0, RL_PAD_OUTPUT_LED, led, sizeof led) == RL_PAD_OUTPUT_ACCEPTED;
        f->close_ok &= f->close_requests == 1 && f->rumble == 25700 && f->red == 16 && f->trigger[10] == 0x21 && f->trigger[21] == 0x21;
        return true;
    }
}

static void pad_feedback_lifecycle(void)
{
    open_req request = { .title = "Feedback", .width = 320, .height = 240 };
    do_open(&request);
    assert(request.out);
    feedback_fixture f = { .window = SDL_GetWindowID(request.out->w), .ok = true };
    assert(!pad_count());
    pad_output_focus(true);
    rl_pad_hw_set(&g_pad_hw);
    f.joystick = virtual_pad(&f);
    assert(f.joystick);
    rl_window_set_events(keep_window, &f);
    sdl_run(feedback_next, &f);
    rl_window_set_events(NULL, NULL);
    assert(f.rumble == 0 && f.trigger[10] == 5 && f.trigger[21] == 5);
    assert(SDL_DetachVirtualJoystick(f.joystick));
    tick(9100);
    do_close(request.out);
    assert(f.ok);
    assert(f.close_ok);
    puts("SDL pad feedback lifecycle passed");
}

typedef struct {
    sdl_win *w;
    unsigned step;
} power_case;

static void power_exit_hook(uint32_t code)
{
    assert(code == 0 && !power_held);
}

static bool power_steps(void *arg)
{
    power_case *p = arg;
    switch (p->step++) {
    case 0: break;
    case 1:
        assert(power_held && power_sets == 1 && power_clears == 0);
        window_event(&(SDL_Event){ .window = { .type = SDL_EVENT_WINDOW_FOCUS_LOST, .windowID = p->w->id } });
        window_event(&(SDL_Event){ .window = { .type = SDL_EVENT_WINDOW_MINIMIZED, .windowID = p->w->id } });
        break;
    case 2:
        assert(power_held && power_sets == 1 && power_clears == 0);
        rl_menu_open(RL_MENU_PAUSE, false);
        break;
    case 3:
        assert(!power_held && power_clears == 1);
        rl_menu_dismiss();
        rl_warmup_begin(100, RL_WARMUP_BLOCKING);
        break;
    case 4:
        assert(power_held && power_sets == 2 && power_clears == 1);
        rl_warmup_end();
        window_event(&(SDL_Event){ .window = { .type = SDL_EVENT_WINDOW_CLOSE_REQUESTED, .windowID = p->w->id } });
        assert(!power_held && power_clears == 2);
        break;
    case 5:
        assert(power_held && power_sets == 3 && power_clears == 2);
        rl_window_set_events(NULL, NULL);
        rl_set_exit_hook(power_exit_hook);
        window_event(&(SDL_Event){ .window = { .type = SDL_EVENT_WINDOW_CLOSE_REQUESTED, .windowID = p->w->id } });
        rl_set_exit_hook(NULL);
        assert(!power_held && power_clears == 3);
        break;
    default:
        assert(power_held && power_sets == 4 && power_clears == 3);
        do_close(p->w);
        assert(!power_held && power_clears == 4);
        return true;
    }
    assert(SDL_PushEvent(&(SDL_Event){ .type = SDL_EVENT_USER }));
    return false;
}

static void power_window_event(void *arg, rl_window *w, int event)
{
    unsigned *closes = arg;
    if (event == RL_WINDOW_CLOSE) {
        assert(w && !power_held);
        ++*closes;
    }
}

static void keep_awake_lifecycle(void)
{
    (void)fake_saver_disable;
    (void)fake_saver_enable;
    power_driver = "x11";
    tick(9200);
    assert(power_sets == 0 && power_clears == 0);
    open_req r = { .title = "keep-awake test", .width = 320, .height = 240 };
    do_open(&r);
    assert(r.out);
    power_case p = { .w = r.out };
    unsigned closes = 0;
    rl_window_set_events(power_window_event, &closes);
    sdl_run(power_steps, &p);
    rl_window_set_events(NULL, NULL);
    assert(closes == 1);
    do_open(&r);
    assert(r.out);
    tick(9300);
    assert(!power_held && power_sets == 5 && power_clears == 5);
    do_close(r.out);
    power_driver = "offscreen";
    do_open(&r);
    assert(r.out);
    tick(9400);
    assert(!power_held && power_sets == 5 && power_clears == 5);
    do_close(r.out);
    power_driver = "dummy";
    puts("SDL keep-awake lifecycle passed");
}

typedef struct surface_call {
    rl_window *w;
    uint64_t surface;
    int32_t result;
} surface_call;

static int request_window_surface(void *arg)
{
    surface_call *call = arg;
    call->result = sdl_vulkan_surface(call->w, NULL, &call->surface);
    return 0;
}

static void unexpected_surface_work(surface_req *r)
{
    r->result = RLVK_SUCCESS;
}

static int request_other_surface_work(void *arg)
{
    surface_call *call = arg;
    surface_req r = { .w = (sdl_win *)call->w, .run = unexpected_surface_work };
    request_surface_work(&r);
    call->result = r.result;
    return 0;
}

static void wait_for_surface_request(sdl_win *w, unsigned minimum)
{
    Uint64 until = SDL_GetTicks() + 1500;
    while (SDL_GetTicks() < until) {
        SDL_LockMutex(g_lock);
        unsigned pending = 0;
        for (surface_req *r = w->surface_requests; r; r = r->next)
            pending++;
        SDL_UnlockMutex(g_lock);
        if (pending >= minimum)
            return;
        SDL_Delay(1);
    }
    assert(!"surface work was not queued");
}

static void window_events_and_surface_work_lifetime(void)
{
    g_loop = SDL_GetCurrentThreadID();
    g_wake_event = SDL_RegisterEvents(1);
    assert(g_wake_event);
    open_req request = { .title = "surface request test", .width = 320, .height = 240 };
    do_open(&request);
    sdl_win *w = request.out;
    assert(w);
    const Uint32 types[] = { SDL_EVENT_WINDOW_MINIMIZED, SDL_EVENT_WINDOW_RESTORED, SDL_EVENT_WINDOW_DISPLAY_CHANGED };
    for (unsigned i = 0; i < SDL_arraysize(types); i++) {
        uint64_t old = __atomic_load_n(&w->head.generation, __ATOMIC_ACQUIRE);
        SDL_Event event = { .window = { .type = types[i], .windowID = w->id } };
        window_event(&event);
        assert(__atomic_load_n(&w->head.generation, __ATOMIC_ACQUIRE) == old + 1);
    }
    surface_call call = { .w = &w->head };
    SDL_Thread *worker = SDL_CreateThread(request_window_surface, "surface request", &call);
    assert(worker);
    wait_for_surface_request(w, 1);
    service_surface_requests();
    SDL_WaitThread(worker, NULL);
    assert(call.result == RLVK_ERROR_EXTENSION_NOT_PRESENT && call.surface == 0);

    worker = SDL_CreateThread(request_window_surface, "cancelled surface request", &call);
    assert(worker);
    surface_call other = { .w = &w->head };
    SDL_Thread *secondary = SDL_CreateThread(request_other_surface_work, "cancelled owner work", &other);
    assert(secondary);
    wait_for_surface_request(w, 2);
    sdl_close(&w->head);
    service_surface_requests();
    SDL_WaitThread(worker, NULL);
    SDL_WaitThread(secondary, NULL);
    assert(call.result == RLVK_ERROR_SURFACE_LOST_KHR && call.surface == 0);
    assert(other.result == RLVK_ERROR_SURFACE_LOST_KHR);
}

int main(void)
{
    assert(SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy"));
    assert(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));
    g_lock = SDL_CreateMutex();
    assert(g_lock);
    rl_settings_declare_runtime();
    rl_app_set_game(1);
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    assert(id);
    tick(1);
    assert(g_pads[0]);
    safe_defaults();
    pad_button(SDL_GAMEPAD_BUTTON_TOUCHPAD, false);
    tick(2900);
    rl_menu_dismiss();
    configured_binding_toggles_without_leaking_held_inputs();
    vertical_stick_capture_matches_gameplay();
    fallback_draws_pause_menu();
    compile_card_survives_a_requested_pad_without_pixels();
    fullscreen_monitor_and_shortcuts();
    keyboard_without_a_background();
    f12_opens_the_menu_of_a_full_keyboard_guest_before_the_snapshot_key();
    SDL_CloseGamepad(g_pads[0]);
    g_pads[0] = NULL;
    assert(SDL_DetachVirtualJoystick(id));
    tick(5900);
    steam_owned_guide_uses_a_hold();
    pad_feedback_lifecycle();
    keep_awake_lifecycle();
    window_events_and_surface_work_lifetime();
    SDL_DestroyMutex(g_lock);
    SDL_Quit();
    return 0;
}
