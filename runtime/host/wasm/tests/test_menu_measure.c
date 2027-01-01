#include <string.h>
#include <relift/appinfo.h>
#include <relift/input.h>
#include <relift/menu.h>
#include <relift/settings.h>
#include "menu_input.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>


static uint64_t frame_ns = 1000000000ull;
static int frame_clock(clockid_t id, struct timespec *t)
{
    (void)id;
    t->tv_sec = frame_ns / 1000000000ull;
    t->tv_nsec = frame_ns % 1000000000ull;
    return 0;
}
#include "channel.h"
#include <relift/touchpad_layout.h>

static size_t last_overlay;
static bool capture_overlay(const uint8_t *data, size_t size)
{
    (void)data;
    last_overlay = size;
    return true;
}

#define rl_channel_overlay capture_overlay
#define clock_gettime frame_clock
#include "../menu_host.c"
#undef clock_gettime
#undef rl_channel_overlay


_Static_assert(RL_WIRE_RAW_PAD == 10, "raw pad wire kind");
static void deliver(uint32_t kind, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t words[] = {kind, a, b, c};
    uint8_t bytes[16];
    for (unsigned i = 0; i < sizeof bytes; ++i)
        bytes[i] = (uint8_t)(words[i / 4] >> (8 * (i % 4)));
    event(bytes);
}

static int failures;
#define EXPECT(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); failures++; } } while (0)

static void quiet_frame(void)
{
    EXPECT(rl_wasm_menu_frame());
    rl_input_snapshot guest;
    rl_input_sample(&guest);
    const rl_input_pad *p = &guest.pads[0];
    EXPECT(p->connected);
    EXPECT(!p->buttons && !p->lx && !p->ly && !p->rx && !p->ry);
}

static int closes;
static void count_close(int next)
{
    EXPECT(rl_menu_state() == RL_MENU_CLOSED);
    ++closes;
    menu_closed(next);
}

static int game;
int rl_wasm_is_game(void);
int rl_wasm_is_game(void) { return game; }

int main(void)
{
    if (!getenv("XDG_DATA_HOME") || getenv("XDG_DATA_HOME")[0] != '/')
        return 2;
    rl_settings_declare_runtime();
    rl_settings_set_app("wasm-measure-test");
    rl_settings_set_game("measure");

    rl_settings_set("input.left_stick_dead_zone", "15");
    rl_settings_set("input.right_stick_dead_zone", "15");
    EXPECT(rl_setting_int("input.left_stick_dead_zone") == 15);
    EXPECT(rl_setting_int("input.right_stick_dead_zone") == 15);
    rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
    deliver(RL_WIRE_VIEW, 640, 480, 1000);
    const rl_control_decl action = {"jump", RL_CONTROL_BUTTON, "key:z", "Jump"};
    const rl_port_decl port = {"pad", "Test pad", 1, &action};
    rl_wasm_input_declare(&port, 1);
    rl_control_ref jump = rl_ports_find("pad", "jump");
    deliver(RL_WIRE_HID_KEY, 29, 1, 0);
    rl_menu_wire_tick(frame_ns);
    EXPECT(rl_ports_read(jump) == 1);
    deliver(RL_WIRE_HID_KEY, 29, 0, 0);
    rl_menu_wire_tick(frame_ns);
    EXPECT(rl_ports_read(jump) == 0);
    deliver(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0);
    EXPECT(rl_menu_state() == RL_MENU_PAUSE);
    const int focus = rl_menu_test_focus();
    const uint64_t start = frame_ns;
    rl_input_measure_begin(start);
    EXPECT(rl_menu_input_owner() == RL_OWNER_MEASURE);


    rl_input_snapshot stale = {0};
    stale.pads[0].connected = false;
    stale.pads[0].buttons = 1;
    stale.pads[0].lx = 32767;
    rl_input_publish(&stale);
    deliver(RL_WIRE_RAW_PAD, 1, 32767, 32767);
    deliver(RL_WIRE_PAD, 13, 1, 0);
    deliver(RL_WIRE_AXES, 0, 30000, 0);
    quiet_frame();
    EXPECT(rl_menu_test_focus() == focus);


    frame_ns = start + RL_INPUT_MEASURE_MOVE_NS - 1000000;
    deliver(RL_WIRE_RAW_PAD, 1, 2000, (uint32_t)(uint16_t)-500 << 16);
    quiet_frame();
    frame_ns = start + RL_INPUT_MEASURE_MOVE_NS;
    quiet_frame();
    char status[96];
    rl_input_measure_status(status, sizeof status);
    EXPECT(!strcmp(status, "Let go of both sticks"));
    EXPECT(rl_menu_input_owner() == RL_OWNER_MEASURE);
    EXPECT(rl_menu_test_focus() == focus);
    frame_ns = start + RL_INPUT_MEASURE_NS;
    quiet_frame();
    EXPECT(rl_menu_input_owner() == RL_OWNER_MENU);
    EXPECT(rl_setting_int("input.left_stick_dead_zone") == 9);
    EXPECT(rl_setting_int("input.right_stick_dead_zone") == 4);


    frame_ns += RL_MENU_REPEAT_DELAY * 1000000ull;
    EXPECT(rl_wasm_menu_frame());
    EXPECT(rl_menu_test_focus() == focus);
    deliver(RL_WIRE_PAD, 13, 0, 0);
    deliver(RL_WIRE_AXES, 0, 0, 0);
    deliver(RL_WIRE_PAD, 13, 1, 0);
    EXPECT(rl_menu_test_focus() == focus + 1);


    rl_input_measure_begin(frame_ns);
    deliver(RL_WIRE_PAD, 16, 1, 0);
    EXPECT(rl_menu_state() == RL_MENU_PAUSE);
    deliver(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0);
    EXPECT(rl_menu_state() == RL_MENU_PAUSE);


    deliver(RL_WIRE_RAW_PAD, 0, 0, 0);
    frame_ns += RL_INPUT_MEASURE_MOVE_NS;
    EXPECT(rl_wasm_menu_frame());
    rl_input_snapshot disconnected;
    rl_input_sample(&disconnected);
    EXPECT(!disconnected.pads[0].connected);
    frame_ns += RL_INPUT_MEASURE_NS - RL_INPUT_MEASURE_MOVE_NS;
    EXPECT(rl_wasm_menu_frame());
    EXPECT(rl_menu_input_owner() == RL_OWNER_MENU);
    EXPECT(rl_setting_int("input.left_stick_dead_zone") == 0);
    EXPECT(rl_setting_int("input.right_stick_dead_zone") == 0);
    frame_ns += RL_MENU_REPEAT_DELAY * 1000000ull;
    EXPECT(rl_wasm_menu_frame());
    EXPECT(rl_menu_test_focus() == focus + 1);
    rl_menu_resume();
    static const rl_touchpad_item items[] = { RL_TP_FACE("A", "jump", 1800, 520, 105) };
    static const rl_touchpad_group groups[] = { { "ab", 0, 1 } };
    static const rl_touchpad_guest controller = {
        .name = "test", .picture_width = 160, .picture_height = 144,
        .portrait = RL_TP_LAYOUT(2400, 1080, items, groups),
        .landscape = RL_TP_LAYOUT(2400, 1080, items, groups),
    };
    rl_touchpad_declare(&controller);
    deliver(RL_WIRE_DEVICE, 1, 0, 0);
    deliver(RL_WIRE_VIEW, 844, 390, 1000);
    EXPECT(rl_touchpad_wanted());
    for (int i = 0; i < 30; ++i) {
        frame_ns += 16666667ull;
        EXPECT(!rl_wasm_menu_frame());
    }
    EXPECT(last_overlay > 12);
    deliver(RL_WIRE_SETTINGS, 0, 0, 0);
    EXPECT(rl_wasm_menu_frame());
    rl_menu_resume();
    last_overlay = 0;
    EXPECT(!rl_wasm_menu_frame());
    EXPECT(last_overlay == 12 + 844 * 390 * 4);
    game = 1;
    rl_wasm_menu_start("test", "Test", 0, NULL);
    EXPECT(rl_app_is_game());
    static const rl_menu_host host = { .closed = count_close };
    rl_menu_set_host(&host);
    for (int i = 0; i < 3; i++) {
        rl_touchpad_back();
        deliver(RL_WIRE_TOUCH, 4 | RL_TOUCHPAD_DOWN, 422, 247);
        deliver(RL_WIRE_TOUCH, 4 | RL_TOUCHPAD_UP, 422, 247);
        EXPECT(rl_menu_state() == RL_MENU_SETTINGS);
        EXPECT(rl_touchpad_paused());
        if (!i)
            deliver(RL_WIRE_SETTINGS, 1, 0, 0);
        else if (i == 1)
            deliver(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0);
        else {
            rl_menu_nav(RL_MENU_BACK);
            if (rl_menu_state() != RL_MENU_CLOSED)
                rl_menu_nav(RL_MENU_BACK);
        }
        EXPECT(rl_menu_state() == RL_MENU_CLOSED);
        EXPECT(!rl_wasm_menu_frame());
        EXPECT(closes == i + 1);
    }
    static const rl_touchpad_host local = {0};
    rl_touchpad_set_host(&local);
    rl_touchpad_back();
    deliver(RL_WIRE_TOUCH, 4 | RL_TOUCHPAD_DOWN, 422, 247);
    deliver(RL_WIRE_TOUCH, 4 | RL_TOUCHPAD_UP, 422, 247);
    EXPECT(rl_touchpad_paused());
    EXPECT(rl_menu_state() == RL_MENU_CLOSED);
    rl_touchpad_back();
    rl_touchpad_back();
    EXPECT(!rl_wasm_menu_frame());
    EXPECT(closes == 3);
    rl_touchpad_set_host(NULL);
    deliver(RL_WIRE_SETTINGS, 0, 0, 0);
    deliver(RL_WIRE_SETTINGS, 1, 0, 0);
    EXPECT(!rl_wasm_menu_frame());
    EXPECT(closes == 4);
    game = 0;
    rl_wasm_menu_start("test", "Test", 0, NULL);
    EXPECT(!rl_app_is_game());
    return failures ? 1 : 0;
}
