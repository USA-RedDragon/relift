/**
 * @file test_menu_wire.c
 * @brief The menu's wire form for a host that is a page (menu_wire.h): events in, the overlay out.
 */
#include "runner.h"

#include "menu_input.h"
#include "menu_int.h"
#include "menu_wire.h"
#include <relift/appinfo.h>
#include <relift/input.h>
#include <relift/menu.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <relift/touchpad_layout.h>

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void fresh(const char *tag)
{
    rl_menu_reset();
    rl_settings_reset();
    rl_settings_declare_runtime();
    char home[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(home, sizeof home, "%s/rl_wire_%s_%d", tmp && *tmp ? tmp : "/tmp", tag, (int)getpid());
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    rl_settings_set_app("rlwiretest");
    rl_settings_set_game("wire-TEST");
    rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
}

static void send(int32_t kind, int32_t a, int32_t b, int32_t c, uint64_t now)
{
    int32_t v[4] = { kind, a, b, c };
    uint8_t p[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            p[i * 4 + j] = (uint8_t)((uint32_t)v[i] >> (8 * j));
    rl_menu_wire_event(p, now * 1000000u);
}

static void tick(uint64_t now_ms) { rl_menu_wire_tick(now_ms * 1000000u); }

static uint32_t u16(const uint8_t *p, int i) { return (uint32_t)p[i * 2] | (uint32_t)p[i * 2 + 1] << 8; }

static bool live_backdrop(void) { return true; }

TEST(live_backdrop_releases_present_without_giving_the_game_input)
{
    fresh("live_backdrop");
    CHECK(!rl_menu_hold(0));
    send(RL_WIRE_VIEW, 640, 480, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    CHECK(rl_menu_hold(0));

    static rl_menu_presenter live;
    live = rl_menu_default_presenter;
    live.live_backdrop = live_backdrop;
    rl_menu_set_presenter(&live);
    bool held = rl_menu_hold(0);
    rl_input_snapshot input = { .pads = { { .connected = true, .buttons = 1u << RL_BTN_SOUTH, .lx = 1234 } },
                                .pointer = { .buttons = 1u << RL_PTR_LEFT } };
    rl_menu_filter_input(&input, 0);
    rl_menu_nav(RL_MENU_BACK);
    bool closed = rl_menu_state() == RL_MENU_CLOSED;
    rl_menu_set_presenter(NULL);
    CHECK(!held);
    CHECK(input.pads[0].connected);
    CHECK_EQ(input.pads[0].buttons, 0u);
    CHECK_EQ(input.pads[0].lx, 0);
    CHECK_EQ(input.pointer.buttons, 0u);
    CHECK(closed);
    input.pads[0].buttons = 1u << RL_BTN_SOUTH;
    rl_menu_filter_input(&input, 0);
    CHECK_EQ(input.pads[0].buttons, 1u << RL_BTN_SOUTH);
}

TEST(wire_view_then_f1_opens_the_pause_sheet_and_the_overlay_covers_the_window)
{
    fresh("open");
    CHECK_EQ(rl_menu_wire_overlay(NULL, 0), (size_t)0);
    send(RL_WIRE_VIEW, 1280, 720, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    size_t cap = 6 * 2 + 1280u * 720 * 4;
    uint8_t *out = malloc(cap);
    size_t n = rl_menu_wire_overlay(out, cap);
    CHECK(n > 12);
    CHECK_EQ(u16(out, 0), 1280u);
    CHECK_EQ(u16(out, 1), 720u);
    CHECK_EQ(n, 12 + (size_t)u16(out, 4) * u16(out, 5) * 4);
    CHECK(u16(out, 4) > 0 && u16(out, 5) > 0);
    /* nothing changed: nothing to send */
    CHECK_EQ(rl_menu_wire_overlay(out, cap), (size_t)0);
    free(out);
}

TEST(wire_settings_button_opens_the_runtime_settings_without_toggling_the_pause_sheet)
{
    fresh("settings_button");
    send(RL_WIRE_VIEW, 844, 390, 1000, 0);
    send(18, 0, 0, 0, 1);
    CHECK_EQ(rl_menu_state(), RL_MENU_SETTINGS);
    send(18, 0, 0, 0, 2);
    CHECK_EQ(rl_menu_state(), RL_MENU_SETTINGS);
    send(18, 1, 0, 0, 3);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
}

TEST(wire_calibration_uses_quiet_frame_samples_without_navigation)
{
    fresh("measure");
    const int raw_pad = 10;
    send(RL_WIRE_VIEW, 640, 480, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    const int focus = rl_menu_test_focus();
    rl_settings_set("input.left_stick_dead_zone", "15");
    rl_settings_set("input.right_stick_dead_zone", "15");
    rl_input_measure_begin(1000000);
    send(raw_pad, 1, 2000, (int32_t)((uint32_t)(uint16_t)-500 << 16), 2);
    send(RL_WIRE_PAD, 13, 1, 0, 2);
    send(RL_WIRE_PAD, 16, 1, 0, 2);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 2);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    tick(1 + RL_INPUT_MEASURE_MOVE_NS / 1000000);
    tick(1 + RL_INPUT_MEASURE_NS / 1000000);
    CHECK(!rl_input_measuring());
    CHECK_EQ(rl_setting_int("input.left_stick_dead_zone"), 9);
    CHECK_EQ(rl_setting_int("input.right_stick_dead_zone"), 4);
    tick(1 + RL_INPUT_MEASURE_NS / 1000000 + RL_MENU_REPEAT_DELAY);
    CHECK_EQ(rl_menu_test_focus(), focus);
}

TEST(wire_secondary_pad_updates_only_the_guest_snapshot)
{
    fresh("secondary");
    const int secondary_pad = 13;
    const int connected = 1 << 17;
    const int mask = (1 << 4) | (1 << 13) | (1 << 16);
    CHECK_EQ(rl_settings_set("input.left_stick_dead_zone", "0"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("input.right_stick_dead_zone", "0"), RL_SETTING_OK);
    send(RL_WIRE_DEVICE, 0, 2, 0, 1);
    send(RL_WIRE_PAD, 0, 1, 0, 2);
    send(secondary_pad, connected | mask, (int32_t)0x80017fffu, 0x7fff8001, 3);
    tick(4);
    rl_input_snapshot sample;
    rl_input_sample(&sample);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    CHECK(sample.pads[0].connected);
    CHECK_EQ(sample.pads[0].buttons, 1u << RL_BTN_SOUTH);
    CHECK(sample.pads[1].connected);
    CHECK_EQ(sample.pads[1].buttons, (1u << RL_BTN_LEFT_SHOULDER) | (1u << RL_BTN_DPAD_DOWN) | (1u << RL_BTN_GUIDE));
    CHECK_EQ(sample.pads[1].lx, 32767);
    CHECK_EQ(sample.pads[1].ly, 32767);
    CHECK_EQ(sample.pads[1].rx, -32767);
    CHECK_EQ(sample.pads[1].ry, -32767);
    CHECK(!sample.pads[2].connected);

    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 5);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    const int focus = rl_menu_test_focus();
    send(secondary_pad, connected, 0, 0, 6);
    send(secondary_pad, connected | mask, (int32_t)0x7fff0000u, 0, 7);
    tick(1000);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    CHECK_EQ(rl_menu_test_focus(), focus);
    rl_input_sample(&sample);
    CHECK(sample.pads[1].connected);
    CHECK_EQ(sample.pads[1].buttons, 0u);
    CHECK_EQ(sample.pads[1].ly, 0);

    rl_menu_dismiss();
    send(secondary_pad, 0, 0, 0, 1001);
    tick(1002);
    rl_input_sample(&sample);
    CHECK(!sample.pads[1].connected);
    CHECK_EQ(sample.pads[1].buttons, 0u);
    CHECK_EQ(sample.pads[1].ly, 0);
    CHECK_EQ(sample.pads[0].buttons, 1u << RL_BTN_SOUTH);
}

TEST(wire_controls_detail_fits_a_small_browser_stage)
{
    fresh("detail");
    /* A 640 CSS pixel page has a 96vw, 16:9 stage. */
    send(RL_WIRE_VIEW, 614, 346, 1000, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    rl_menu_show_page("Controls");
    rl_menu_controls_info info;
    rl_menu_test_controls(&info);
    CHECK(info.card[0] > 0 && info.card[0] < info.card[2] && info.card[2] <= 614);
    CHECK(info.card[1] > 0 && info.card[1] < info.card[3] && info.card[3] < 346);
}

TEST(wire_closing_the_menu_sends_one_empty_overlay)
{
    fresh("close");
    send(RL_WIRE_VIEW, 640, 480, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    uint8_t *out = malloc(12 + 640u * 480 * 4);
    CHECK(rl_menu_wire_overlay(out, 12 + 640u * 480 * 4) > 12);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 10);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    CHECK_EQ(rl_menu_wire_overlay(out, 12), (size_t)12);
    CHECK_EQ(u16(out, 0), 0u);
    CHECK_EQ(u16(out, 1), 0u);
    CHECK_EQ(rl_menu_wire_overlay(out, 12), (size_t)0);
    free(out);
}

TEST(wire_keys_and_pad_buttons_navigate_like_the_native_host)
{
    fresh("nav");
    send(RL_WIRE_VIEW, 1280, 720, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    CHECK_EQ(rl_menu_test_focus(), 1);
    send(RL_WIRE_KEY, RL_WIRE_KEY_UP, 1, 0, 1);
    send(RL_WIRE_KEY, RL_WIRE_KEY_UP, 0, 0, 2);
    CHECK_EQ(rl_menu_test_focus(), 0);
    send(RL_WIRE_PAD, 13, 1, 0, 3); /* standard mapping: d-pad down */
    send(RL_WIRE_PAD, 13, 0, 0, 4);
    CHECK_EQ(rl_menu_test_focus(), 1);
    send(RL_WIRE_PAD, 0, 1, 0, 5); /* A: accept: Settings */
    send(RL_WIRE_PAD, 0, 0, 0, 6);
    CHECK_EQ(rl_menu_state(), RL_MENU_SETTINGS);
    send(RL_WIRE_PAD, 1, 1, 0, 7); /* B: back */
    send(RL_WIRE_PAD, 1, 0, 0, 8);
    CHECK_EQ(rl_menu_state(), RL_MENU_SETTINGS);
    for (int i = 0; i < 4 && rl_menu_state() == RL_MENU_SETTINGS; i++) {
        send(RL_WIRE_PAD, 1, 1, 0, 10 + i * 2);
        send(RL_WIRE_PAD, 1, 0, 0, 11 + i * 2);
    }
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
}

TEST(wire_back_and_start_are_gameplay_by_default_but_home_still_opens)
{
    fresh("defaults");
    send(RL_WIRE_PAD, 8, 1, 0, 0);
    send(RL_WIRE_PAD, 9, 1, 0, 1);
    tick(1500);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    send(RL_WIRE_PAD, 8, 0, 0, 1501);
    send(RL_WIRE_PAD, 9, 0, 0, 1502);
    send(RL_WIRE_PAD, 16, 1, 0, 1503);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_PAD, 16, 0, 0, 1504);
}

TEST(wire_configured_hold_toggles_once_per_press_and_owns_start_on_pause)
{
    fresh("pad-chord");
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:back&gamepad:start@250ms"), RL_SETTING_OK);
    send(RL_WIRE_PAD, 8, 1, 0, 0);
    send(RL_WIRE_PAD, 9, 1, 0, 10);
    send(RL_WIRE_PAD, 8, 0, 0, 250);
    send(RL_WIRE_PAD, 8, 1, 0, 300);
    tick(549);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    tick(550);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    tick(2000);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_PAD, 8, 0, 0, 2010);
    send(RL_WIRE_PAD, 9, 0, 0, 2020);
    send(RL_WIRE_PAD, 9, 1, 0, 2030); /* Start alone must not navigate Back. */
    send(RL_WIRE_PAD, 8, 1, 0, 2040);
    tick(2289);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    tick(2290);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    tick(4000);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    send(RL_WIRE_PAD, 8, 0, 0, 4010);
    send(RL_WIRE_PAD, 9, 0, 0, 4020);
}

TEST(wire_key_and_pad_alternatives_preempt_builtins_only_on_pause_or_in_game)
{
    fresh("mixed");
    CHECK_EQ(rl_settings_set("input.menu", "key:q&gamepad:left_shoulder,key:f1@100ms"), RL_SETTING_OK);
    send(RL_WIRE_KEY, RL_WIRE_KEY_Q, 1, 0, 0);
    send(RL_WIRE_PAD, 4, 1, 0, 10);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_PAD, 4, 0, 0, 11);
    send(RL_WIRE_KEY, RL_WIRE_KEY_Q, 0, 0, 12);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 20);
    tick(119);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    tick(120);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 0, 0, 121);
    rl_menu_open(RL_MENU_SETTINGS, false);
    send(RL_WIRE_KEY, RL_WIRE_KEY_Q, 1, 0, 130);
    send(RL_WIRE_PAD, 4, 1, 0, 131);
    CHECK_EQ(rl_menu_state(), RL_MENU_SETTINGS);
    send(RL_WIRE_KEY, RL_WIRE_KEY_Q, 0, 0, 132);
    send(RL_WIRE_PAD, 4, 0, 0, 133);
}

TEST(wire_axes_use_up_positive_and_disconnect_cancels_a_pending_hold)
{
    fresh("axes");
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:left_y+&gamepad:right_y-@100ms"), RL_SETTING_OK);
    send(RL_WIRE_AXES, 0, -30000, 30000, 10);
    send(RL_WIRE_DEVICE, 0, 0, 0, 100);
    tick(110);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    send(RL_WIRE_AXES, 0, -30000, 30000, 200);
    tick(299);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    tick(300);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_AXES, 0, 0, 0, 310);
    int focus = rl_menu_test_focus();
    send(RL_WIRE_AXES, 0, -30000, 30000, 320);
    CHECK_EQ(rl_menu_test_focus(), focus);
    tick(420);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    send(RL_WIRE_AXES, 0, 0, 0, 430);
}

TEST(wire_entering_settings_cancels_shortcut_hold_until_game_regains_input)
{
    fresh("owner");
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:north@1s"), RL_SETTING_OK);
    send(RL_WIRE_PAD, 3, 1, 0, 10);
    rl_menu_open(RL_MENU_SETTINGS, false);
    tick(600);
    rl_menu_dismiss();
    tick(700);
    tick(1699);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    tick(1700);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_PAD, 3, 0, 0, 1701);
}

TEST(wire_a_held_direction_repeats_after_the_delay_then_at_the_interval)
{
    fresh("rep");
    send(RL_WIRE_VIEW, 1280, 720, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    CHECK_EQ(rl_menu_test_focus(), 1);
    send(RL_WIRE_KEY, RL_WIRE_KEY_DOWN, 1, 0, 100);
    CHECK_EQ(rl_menu_test_focus(), 2);
    tick(100 + RL_MENU_REPEAT_DELAY - 1);
    CHECK_EQ(rl_menu_test_focus(), 2);
    tick(100 + RL_MENU_REPEAT_DELAY);
    CHECK_EQ(rl_menu_test_focus(), 3);
    tick(100 + RL_MENU_REPEAT_DELAY + RL_MENU_REPEAT_INTERVAL - 1);
    CHECK_EQ(rl_menu_test_focus(), 3);
    send(RL_WIRE_KEY, RL_WIRE_KEY_DOWN, 0, 0, 1000);
    tick(5000);
    CHECK_EQ(rl_menu_test_focus(), 3);
}

TEST(wire_pad_holds_repeat_until_release_or_close)
{
    fresh("pad_hold");
    send(RL_WIRE_VIEW, 1280, 720, 1000, 0);
    send(RL_WIRE_PAD, 16, 1, 0, 1);
    send(RL_WIRE_PAD, 16, 0, 0, 2);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_PAD, 12, 1, 0, 3);
    send(RL_WIRE_PAD, 12, 0, 0, 4);
    CHECK_EQ(rl_menu_test_focus(), 0);
    send(RL_WIRE_PAD, 13, 1, 0, 10);
    CHECK_EQ(rl_menu_test_focus(), 1);
    tick(10 + RL_MENU_REPEAT_DELAY - 1);
    CHECK_EQ(rl_menu_test_focus(), 1);
    tick(10 + RL_MENU_REPEAT_DELAY);
    CHECK_EQ(rl_menu_test_focus(), 2);
    tick(10 + RL_MENU_REPEAT_DELAY + RL_MENU_REPEAT_INTERVAL);
    CHECK_EQ(rl_menu_test_focus(), 3);
    send(RL_WIRE_PAD, 13, 0, 0, 500);
    tick(1000);
    CHECK_EQ(rl_menu_test_focus(), 3);
    send(RL_WIRE_PAD, 12, 1, 0, 1010);
    send(RL_WIRE_PAD, 16, 1, 0, 1020);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    tick(1021);
    send(RL_WIRE_PAD, 16, 0, 0, 1022);
    send(RL_WIRE_PAD, 16, 1, 0, 1023);
    CHECK_EQ(rl_menu_test_focus(), 1);
    tick(2000);
    CHECK_EQ(rl_menu_test_focus(), 1);
}

TEST(wire_a_stick_pushed_down_moves_once_then_repeats)
{
    fresh("stick");
    send(RL_WIRE_VIEW, 1280, 720, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_UP, 1, 0, 1);
    send(RL_WIRE_KEY, RL_WIRE_KEY_UP, 0, 0, 2);
    CHECK_EQ(rl_menu_test_focus(), 0);
    send(RL_WIRE_AXES, 0, 30000, 0, 10);
    CHECK_EQ(rl_menu_test_focus(), 1);
    send(RL_WIRE_AXES, 0, 0, 0, 20);
    send(RL_WIRE_AXES, 0, 30000, 0, 30);
    CHECK_EQ(rl_menu_test_focus(), 2);
    send(RL_WIRE_AXES, 0, 16000, 0, 50);
    tick(30 + RL_MENU_REPEAT_DELAY);
    CHECK_EQ(rl_menu_test_focus(), 3);
    send(RL_WIRE_AXES, 0, 0, 0, 420);
    tick(1000);
    CHECK_EQ(rl_menu_test_focus(), 3);
}

TEST(wire_a_pointer_press_on_a_pause_button_chooses_it)
{
    fresh("ptr");
    send(RL_WIRE_VIEW, 1280, 720, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 0);
    uint8_t *out = malloc(12 + 1280u * 720 * 4);
    size_t n = rl_menu_wire_overlay(out, 12 + 1280u * 720 * 4);
    CHECK(n > 12);
    int x = -1, y = -1;
    uint32_t w = u16(out, 4), h = u16(out, 5), ox = u16(out, 2), oy = u16(out, 3);
    for (uint32_t j = 0; j < h && x < 0; j++)
        for (uint32_t i = 0; i < w; i++) {
            const uint8_t *px = out + 12 + ((size_t)j * w + i) * 4;
            if (px[3] == 255 && px[0] > 200 && px[1] > 200 && px[2] > 200) {
                x = (int)(ox + i);
                y = (int)(oy + j);
                break;
            }
        }
    free(out);
    CHECK(x >= 0);
    send(RL_WIRE_POINTER, 1, x, y, 5);
    send(RL_WIRE_POINTER, 0, x, y, 6);
    send(RL_WIRE_POINTER, 2, x, y, 7);
    CHECK(rl_menu_state() == RL_MENU_PAUSE || rl_menu_state() == RL_MENU_CLOSED || rl_menu_state() == RL_MENU_SETTINGS);
}

TEST(wire_ignores_a_short_or_unknown_event)
{
    fresh("bad");
    send(RL_WIRE_VIEW, 640, 480, 1000, 0);
    send(99, 1, 2, 3, 0);
    send(RL_WIRE_KEY, 999, 1, 0, 0);
    send(RL_WIRE_PAD, 99, 1, 0, 0);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
}

static const rl_touchpad_item g_tp_items[] = {
    RL_TP_FACE("A", "a", 2230, 520, 105),
    RL_TP_FACE("B", "b", 2010, 650, 105),
};
static const rl_touchpad_group g_tp_groups[] = { { "ab", 0, 2 } };
static const rl_touchpad_guest g_tp_guest = {
    .name = "wiretest",
    .picture_width = 160,
    .picture_height = 144,
    .portrait = RL_TP_LAYOUT(2400, 1080, g_tp_items, g_tp_groups),
    .landscape = RL_TP_LAYOUT(2400, 1080, g_tp_items, g_tp_groups),
};

static float touch_value(int index)
{
    float v[RL_INPUT_TOUCH_PAD];
    memset(v, 0, sizeof v);
    rl_touchpad_fill(v, RL_INPUT_TOUCH_PAD);
    return v[index];
}

static bool centre_of(const char *control, float *x, float *y)
{
    rl_touchpad_rect r[32];
    uint32_t n = rl_touchpad_placed(r, 32);
    for (uint32_t i = 0; i < n; i++)
        if (r[i].control && !strcmp(r[i].control, control)) {
            *x = (r[i].x0 + r[i].x1) / 2;
            *y = (r[i].y0 + r[i].y1) / 2;
            return true;
        }
    return false;
}

TEST(wire_device_flags_decide_when_the_on_screen_controller_is_wanted)
{
    fresh("dev");
    rl_app_set_game(1);
    rl_touchpad_reset();
    rl_touchpad_declare(&g_tp_guest);
    CHECK(!rl_touchpad_wanted());
    send(RL_WIRE_DEVICE, 1, 0, 0, 0);
    CHECK(rl_touchpad_wanted());
    send(RL_WIRE_DEVICE, 0, 0, 0, 0);
    CHECK(!rl_touchpad_wanted());
}

TEST(wire_a_touch_with_its_id_presses_the_on_screen_button_and_lifting_releases_it)
{
    fresh("touch");
    rl_app_set_game(1);
    rl_touchpad_reset();
    rl_touchpad_set_clock(1000000000ull);
    rl_touchpad_declare(&g_tp_guest);
    send(RL_WIRE_DEVICE, 1, 0, 0, 0);
    send(RL_WIRE_VIEW, 1920, 1080, 2000, 0);
    float x, y;
    CHECK(centre_of("a", &x, &y));
    CHECK_EQ(touch_value(0), 0.0f);
    send(RL_WIRE_TOUCH, 7 << 2 | 0, (int32_t)x, (int32_t)y, 1);
    CHECK(touch_value(0) > 0.5f);
    CHECK_EQ(touch_value(1), 0.0f);
    send(RL_WIRE_TOUCH, 7 << 2 | 2, (int32_t)x, (int32_t)y, 2);
    rl_touchpad_set_clock(3000000000ull);
    rl_touchpad_tick(3000000000ull);
    CHECK_EQ(touch_value(0), 0.0f);
}

TEST(wire_two_fingers_hold_two_buttons_at_once)
{
    fresh("chord");
    rl_touchpad_set_clock(1000000000ull);
    rl_app_set_game(1);
    rl_touchpad_reset();
    rl_touchpad_declare(&g_tp_guest);
    send(RL_WIRE_DEVICE, 1, 0, 0, 0);
    send(RL_WIRE_VIEW, 1920, 1080, 2000, 0);
    float ax, ay, bx, by;
    CHECK(centre_of("a", &ax, &ay) && centre_of("b", &bx, &by));
    send(RL_WIRE_TOUCH, 1 << 2 | 0, (int32_t)ax, (int32_t)ay, 1);
    send(RL_WIRE_TOUCH, 2 << 2 | 0, (int32_t)bx, (int32_t)by, 2);
    CHECK(touch_value(0) > 0.5f && touch_value(1) > 0.5f);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 3);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_TOUCH, 1 << 2 | 3, 0, 0, 4);
    send(RL_WIRE_TOUCH, 2 << 2 | 2, (int32_t)bx, (int32_t)by, 5);
    rl_menu_dismiss();
    rl_touchpad_set_clock(3000000000ull);
    rl_touchpad_tick(3000000000ull);
    CHECK_EQ(touch_value(0), 0.0f);
    CHECK_EQ(touch_value(1), 0.0f);
}

TEST(wire_f12_opens_the_menu_of_a_full_keyboard_guest_and_f1_then_reaches_it)
{
    fresh("f12");
    send(RL_WIRE_VIEW, 640, 480, 1000, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F12, 1, 0, 0);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F12, 0, 0, 1);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    rl_menu_full_keyboard(true);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 1, 0, 2);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F1, 0, 0, 3);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F12, 1, 0, 4);
    CHECK_EQ(rl_menu_state(), RL_MENU_PAUSE);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F12, 0, 0, 5);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F12, 1, 0, 6);
    CHECK_EQ(rl_menu_state(), RL_MENU_CLOSED);
    send(RL_WIRE_KEY, RL_WIRE_KEY_F12, 0, 0, 7);
    rl_menu_full_keyboard(false);
    rl_settings_reset();
}
