/**
 * @file test_ports.c
 * @brief Ports, bindings and control values, including an extra port that a
 * game or mod declares and an override reads through relift_input.
 */
#include "runner.h"
#include "gdbstub.h"

#include <relift/frame.h>
#include <relift/input.h>
#include <relift/mods.h>
#include <relift/mouse.h>
#include <relift/override.h>
#include <relift/settings.h>
#include <relift/warmup.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static const rl_control_decl pad_controls[] = {
    { "a", RL_CONTROL_BUTTON, "gamepad:east,key:x", NULL },
    { "b", RL_CONTROL_BUTTON, NULL, NULL },
    { "stick_x", RL_CONTROL_AXIS, "gamepad:left_x", NULL },
    { "zr", RL_CONTROL_TRIGGER, "gamepad:right_trigger", NULL },
};

static const rl_port_decl native[] = {
    { "p1", "Test pad", 4, pad_controls },
    { "p2", "Test pad", 4, pad_controls },
};

static const rl_control_decl dial_controls[] = { { "turn", RL_CONTROL_AXIS, "mouse:left", NULL } };
static const rl_port_decl extra[] = { { "dial", "Rotary dial", 1, dial_controls } };

static rl_input_snapshot blank(void)
{
    rl_input_snapshot s;
    memset(&s, 0, sizeof s);
    s.pads[0].connected = true;
    s.pads[1].connected = true;
    return s;
}

TEST(ports_declare_and_find)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK_EQ(rl_ports_count(), 2);
    CHECK(!strcmp(rl_ports_id(1), "p2"));
    CHECK(rl_ports_id(2) == NULL);
    CHECK_EQ(rl_ports_control_count("p1"), 4);
    CHECK(rl_ports_find("p1", "a") != RL_PORT_NONE);
    CHECK_EQ(rl_ports_find("p1", "nope"), RL_PORT_NONE);
    CHECK_EQ(rl_ports_find("p9", "a"), RL_PORT_NONE);
}

TEST(ports_refuse_bad_declarations)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 1));
    CHECK(!rl_ports_declare(native, 1));
    rl_control_decl bad_default[] = { { "x", RL_CONTROL_BUTTON, "key:nope", NULL } };
    rl_port_decl bd = { "q", "k", 1, bad_default };
    CHECK(!rl_ports_declare(&bd, 1));
    rl_port_decl wrong_kind = { "p1", "Other", 1, dial_controls };
    CHECK(!rl_ports_declare(&wrong_kind, 1));
    CHECK_EQ(rl_ports_count(), 1);
    CHECK_EQ(rl_ports_control_count("p1"), 4);
}

TEST(ports_a_port_gains_extra_controls)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 1));
    rl_control_decl more[] = { { "turbo", RL_CONTROL_BUTTON, "key:t", NULL } };
    rl_port_decl p = { "p1", "Test pad", 1, more };
    CHECK(rl_ports_declare(&p, 1));
    CHECK_EQ(rl_ports_control_count("p1"), 5);
    rl_input_snapshot s = blank();
    s.keys[0] |= 1ull << 23;
    CHECK(rl_ports_eval(rl_ports_find("p1", "turbo"), &s) == 1.0f);
}

TEST(ports_default_bindings_resolve_per_port_pad)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 2));
    rl_input_snapshot s = blank();
    s.pads[1].buttons = 1u << RL_BTN_EAST;
    CHECK(rl_ports_eval(rl_ports_find("p1", "a"), &s) == 0.0f);
    CHECK(rl_ports_eval(rl_ports_find("p2", "a"), &s) == 1.0f);
    s.pads[0].lx = 16384;
    CHECK(rl_ports_eval(rl_ports_find("p1", "stick_x"), &s) > 0.49f);
    s.pads[0].lx = -32768;
    CHECK(rl_ports_eval(rl_ports_find("p1", "stick_x"), &s) == -1.0f);
}

TEST(ports_rebinding_and_settings)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 2));
    rl_control_ref b = rl_ports_find("p1", "b");
    rl_input_snapshot s = blank();
    CHECK(rl_ports_bind("p1", "b", "key:z, gamepad2:south"));
    s.keys[0] |= 1ull << 29;
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    s.keys[0] = 0;
    s.pads[1].buttons = 1u << RL_BTN_SOUTH;
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    CHECK(rl_ports_apply_setting("bind.p1.b", "mouse:right"));
    s.pads[1].buttons = 0;
    s.pointer.buttons = 1u << RL_PTR_RIGHT;
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    CHECK(!rl_ports_apply_setting("fullscreen", "true"));
    CHECK(!rl_ports_apply_setting("bind.p1.zz", "key:z"));
    CHECK(!rl_ports_apply_setting("bind.p1.b", "key:bogus"));
    CHECK(rl_ports_apply_setting("bind.p1.b", ""));
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    rl_ports_bind_defaults();
    s.pads[0].buttons = 1u << RL_BTN_EAST;
    CHECK(rl_ports_eval(rl_ports_find("p1", "a"), &s) == 1.0f);
}

TEST(ports_trigger_depth_is_analog_only_for_trigger_controls)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 1));
    rl_input_snapshot s = blank();
    s.pads[0].rt = 64;
    CHECK(rl_ports_eval(rl_ports_find("p1", "zr"), &s) == 64.0f / 255.0f);
    CHECK(rl_ports_bind("p1", "a", "gamepad:right_trigger"));
    CHECK(rl_ports_eval(rl_ports_find("p1", "a"), &s) == 0.0f);
    s.pads[0].rt = 0;
    s.pads[0].buttons |= 1u << RL_BTN_RIGHT_TRIGGER;
    CHECK(rl_ports_eval(rl_ports_find("p1", "zr"), &s) == 1.0f);
}

TEST(ports_axis_halves_and_triggers)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 1));
    rl_input_snapshot s = blank();
    s.pads[0].lx = -32767;
    CHECK(rl_ports_bind("p1", "a", "gamepad:left_x-"));
    CHECK(rl_ports_eval(rl_ports_find("p1", "a"), &s) == 1.0f);
    CHECK(rl_ports_bind("p1", "stick_x", "gamepad:left_x+"));
    CHECK(rl_ports_eval(rl_ports_find("p1", "stick_x"), &s) == 0.0f);
    CHECK(rl_ports_bind("p1", "stick_x", "key:left-,key:right+"));
    s.keys[1] |= 1ull << (80 % 64);
    CHECK(rl_ports_eval(rl_ports_find("p1", "stick_x"), &s) == -1.0f);
}

TEST(ports_reject_nine_binding_alternatives)
{
    const char *eight = "key:a,key:b,key:c,key:d,key:e,key:f,key:g,key:h";
    const char *nine = "key:a,key:b,key:c,key:d,key:e,key:f,key:g,key:h,key:i";
    CHECK(rl_ports_valid_binding(eight));
    CHECK(!rl_ports_valid_binding(nine));
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 1));
    CHECK(rl_ports_bind("p1", "a", eight));
    CHECK(!rl_ports_bind("p1", "a", nine));
    rl_input_snapshot s = blank();
    s.keys[0] = 1ull << 11; /* HID usage for H, the eighth alternative */
    CHECK_EQ(rl_ports_eval(rl_ports_find("p1", "a"), &s), 1.0f);
}

TEST(ports_menu_chord_parses_names_without_accepting_unknown_buttons)
{
    CHECK(rl_ports_valid_binding("gamepad:touchpad,gamepad:left_paddle1,gamepad:back&gamepad:start"));
    CHECK(!rl_ports_valid_binding("gamepad:back&gamepad:no_such_button"));
    CHECK(!rl_ports_valid_binding("gamepad:back&"));
    CHECK(!rl_ports_valid_binding("key:a&key:b&key:c&key:d&key:e"));
    char binding[80] = "gamepad:back&gamepad:start,key:a";
    CHECK(rl_ports_remove_button(binding, "gamepad:start", 0));
    CHECK(!strcmp(binding, "key:a"));
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_bind("p1", "b", "gamepad:back&gamepad:start"));
    rl_control_ref ref = rl_ports_find("p1", "b");
    rl_input_snapshot s = blank();
    s.pads[0].buttons = 1u << RL_BTN_BACK;
    s.pads[1].buttons = 1u << RL_BTN_START;
    CHECK(rl_ports_eval(ref, &s) == 0.0f);
    const rl_input_snapshot split = s;
    s.pads[0].buttons |= 1u << RL_BTN_START;
    CHECK(rl_ports_eval(ref, &s) == 1.0f);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:back&gamepad:start"), RL_SETTING_OK);
    const char *shortcut = rl_setting_binding("input.menu");
    CHECK(rl_ports_binding_pressed(shortcut, &split, &s));
    CHECK(!rl_ports_binding_pressed(shortcut, &s, &s));
    CHECK(!rl_ports_binding_pressed(shortcut, &s, &split));
    CHECK_EQ(rl_settings_set("input.menu", "gamepad:touchpad,gamepad:left_paddle1"), RL_SETTING_OK);
    s = blank();
    s.pads[0].buttons = 1u << RL_BTN_TOUCHPAD;
    CHECK(rl_ports_binding_pressed(rl_setting_binding("input.menu"), NULL, &s));
    s.pads[0].buttons = 1u << RL_BTN_LEFT_PADDLE1;
    CHECK(rl_ports_binding_pressed(rl_setting_binding("input.menu"), NULL, &s));
    rl_settings_reset();
}

TEST(ports_menu_hold_suffix_is_valid_only_inside_supported_bounds)
{
    CHECK(rl_ports_valid_binding("gamepad:back&gamepad:start@250ms"));
    CHECK(rl_ports_valid_binding("key:f5@1.25s"));
    CHECK(!rl_ports_valid_binding("key:f5@0ms"));
    CHECK(!rl_ports_valid_binding("key:f5@60001ms"));
    CHECK(!rl_ports_valid_binding("key:f5@1.0011s"));
    CHECK(!rl_ports_valid_binding("key:f5@99999999999999999999999ms"));
    CHECK(!rl_ports_valid_binding("key:f5@0.0001s"));
}

TEST(ports_menu_hold_fires_at_deadline_once_and_restarts_after_release)
{
    const char *binding = "gamepad:back&gamepad:start@250ms";
    const uint64_t ms = 1000000;
    rl_binding_state *state = rl_binding_state_new();
    CHECK(state);
    rl_input_snapshot released = blank(), partial = blank(), down = blank();
    partial.pads[0].buttons = 1u << RL_BTN_BACK;
    down.pads[0].buttons = partial.pads[0].buttons | 1u << RL_BTN_START;
    CHECK(!rl_ports_binding_pressed(binding, &released, &down));
    CHECK(!rl_binding_poll(state, binding, &released, &down, 100 * ms));
    CHECK(!rl_binding_poll(state, binding, &down, &down, 350 * ms - 1));
    CHECK(rl_binding_poll(state, binding, &down, &down, 350 * ms));
    CHECK(!rl_binding_poll(state, binding, &down, &down, 351 * ms));
    CHECK(!rl_binding_poll(state, binding, &down, &partial, 400 * ms));
    CHECK(!rl_binding_poll(state, binding, &partial, &down, 500 * ms));
    CHECK(!rl_binding_poll(state, binding, &down, &partial, 749 * ms));
    CHECK(!rl_binding_poll(state, binding, &partial, &down, 750 * ms));
    CHECK(rl_binding_poll(state, binding, &down, &down, 1000 * ms));
    CHECK(!rl_binding_poll(state, "gamepad:back&gamepad:start@300ms", &down, &down, 1001 * ms));
    CHECK(rl_binding_poll(state, "gamepad:back&gamepad:start@300ms", &down, &down, 1301 * ms));
    rl_binding_state_free(state);
}

static void source(void *user, rl_input_snapshot *out)
{
    (void)user;
    out->pads[0].connected = true;
    out->pointer.buttons = 1u << RL_PTR_LEFT;
}

TEST(ports_an_extra_port_is_readable_through_the_override_api)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 1));
    CHECK(rl_ports_declare(extra, 1));
    CHECK_EQ(rl_ports_count(), 2);
    rl_input_set_source(source, NULL);
    CHECK(relift_input("dial", "turn") == 1.0f);
    CHECK(relift_input("dial", "missing") == 0.0f);
    CHECK(relift_input("p1", "a") == 0.0f);
    CHECK(rl_ports_bind("dial", "turn", "mouse:right"));
    CHECK(relift_input("dial", "turn") == 0.0f);
    rl_input_set_source(NULL, NULL);
}

TEST(ports_controls_are_key_binding_settings)
{
    rl_settings_reset();
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(!strcmp(rl_setting_binding("bind.p1.a"), "gamepad:east,key:x"));
    CHECK_EQ(rl_settings_set("bind.p2.b", "key:q"), RL_SETTING_OK);
    CHECK(!strcmp(rl_setting_binding("bind.p2.b"), "key:q"));
    rl_input_snapshot s = blank();
    s.keys[0] |= 1ull << 20;
    CHECK(rl_ports_eval(rl_ports_find("p2", "b"), &s) == 1.0f);
    CHECK(rl_ports_eval(rl_ports_find("p1", "b"), &s) == 0.0f);
    CHECK_EQ(rl_settings_set("bind.p2.b", "key:nope"), RL_SETTING_INVALID);
    CHECK(rl_ports_eval(rl_ports_find("p2", "b"), &s) == 1.0f);
    char buf[8192];
    rl_settings_schema_json(buf, sizeof buf);
    CHECK(strstr(buf, "\"key\":\"bind.p1.stick_x\",\"type\":\"key_binding\""));
    CHECK(strstr(buf, "\"default\":\"gamepad:east,key:x\""));
}

TEST(ports_a_held_control_reads_its_value_until_released_or_left)
{
    rl_settings_reset();
    rl_ports_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 2));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a"), x = rl_ports_find("p1", "stick_x");
    relift_input_hold("p1", "a", 1.0f);
    relift_input_hold("p1", "stick_x", -0.25f);
    relift_input_hold("p1", "missing", 1.0f);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    CHECK(rl_ports_eval(x, &s) == -0.25f);
    CHECK(rl_ports_eval(rl_ports_find("p2", "a"), &s) == 0.0f);
    s.pads[0].buttons = 1u << RL_BTN_EAST;
    relift_input_hold("p1", "a", 0.0f);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    relift_input_release("p1", "a");
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    for (int i = 0; i < 30; i++)
        rl_frame_presented();
    CHECK(rl_ports_eval(x, &s) == -0.25f);
    rl_frame_presented();
    CHECK(rl_ports_eval(x, &s) == 0.0f);
    relift_input_hold("p1", "stick_x", 0.5f);
    CHECK(rl_ports_eval(x, &s) == 0.5f);
    rl_ports_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_eval(rl_ports_find("p1", "stick_x"), &s) == 0.0f);
}

TEST(ports_claimed_inputs_drive_no_control_but_stay_readable)
{
    rl_settings_reset();
    rl_ports_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK_EQ(rl_settings_set("bind.p2.b", "gamepad:east"), RL_SETTING_OK);
    rl_input_snapshot s = blank();
    s.pads[0].buttons = 1u << RL_BTN_EAST;
    s.pads[1].buttons = 1u << RL_BTN_EAST;
    rl_control_ref a = rl_ports_find("p1", "a");
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    relift_input_claim("bind.p2.b");
    relift_input_claim("no.such.key");
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    CHECK(rl_ports_eval(rl_ports_find("p2", "a"), &s) == 1.0f);
    s.keys[0] |= 1ull << 27;
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    s.keys[0] = 0;
    for (int i = 0; i < 31; i++)
        rl_frame_presented();
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    relift_input_claim("bind.p2.b");
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    relift_input_unclaim("bind.p2.b");
    CHECK(rl_ports_eval(a, &s) == 1.0f);
}

TEST(ports_claiming_one_component_suppresses_the_whole_chord)
{
    rl_settings_reset();
    rl_ports_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_bind("p1", "b", "gamepad:back&gamepad:start"));
    CHECK_EQ(rl_settings_set("bind.p2.b", "gamepad1:start"), RL_SETTING_OK);
    rl_input_snapshot s = blank();
    s.pads[0].buttons = (1u << RL_BTN_BACK) | (1u << RL_BTN_START);
    rl_control_ref b = rl_ports_find("p1", "b");
    CHECK_EQ(rl_ports_eval(b, &s), 1.0f);
    relift_input_claim("bind.p2.b");
    float claimed = rl_ports_eval(b, &s);
    relift_input_unclaim("bind.p2.b");
    CHECK_EQ(claimed, 0.0f);
    CHECK_EQ(rl_ports_eval(b, &s), 1.0f);
}

TEST(ports_a_value_set_before_the_declaration_applies)
{
    rl_settings_reset();
    rl_ports_reset();
    CHECK(rl_ports_declare(extra, 1));
    CHECK_EQ(rl_settings_set("bind.dial.turn", "key:z"), RL_SETTING_OK);
    rl_ports_reset();
    CHECK(rl_ports_declare(extra, 1));
    rl_input_snapshot s = blank();
    s.keys[0] |= 1ull << 29;
    CHECK(rl_ports_eval(rl_ports_find("dial", "turn"), &s) == 1.0f);
}

TEST(ports_extras_may_be_declared_before_the_native_ports)
{
    rl_ports_reset();
    rl_control_decl more[] = { { "turbo", RL_CONTROL_BUTTON, "key:t", NULL } };
    rl_port_decl p = { "p1", "Test pad", 1, more };
    CHECK(rl_ports_declare(&p, 1));
    CHECK(rl_ports_declare(native, 2));
    CHECK_EQ(rl_ports_count(), 2);
    CHECK_EQ(rl_ports_control_count("p1"), 5);
    CHECK(rl_ports_find("p1", "turbo") != RL_PORT_NONE);
    CHECK(rl_ports_find("p1", "a") != RL_PORT_NONE);
}

TEST(script_frame_gives_the_input_scripts_frame)
{
    rl_ports_reset();
    rl_ports_script_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_set_script("10:p1.a"));
    CHECK_EQ(rl_script_frame(), 0ull);
    rl_ports_script_frame(7);
    CHECK_EQ(rl_script_frame(), 7ull);
    rl_ports_script_frame(42);
    CHECK_EQ(rl_script_frame(), 42ull);
    rl_ports_script_reset();
    CHECK_EQ(rl_script_frame(), 0ull);
}

TEST(ports_input_script_holds_controls_at_guest_frames)
{
    rl_ports_reset();
    rl_ports_script_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_set_script("10:p1.a, 12+3:p2.b,20+2:p1.stick_x=-0.5,30:p1.zr=-1"));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a");
    rl_control_ref b = rl_ports_find("p2", "b");
    rl_control_ref x = rl_ports_find("p1", "stick_x");
    rl_control_ref zr = rl_ports_find("p1", "zr");
    rl_ports_script_frame(9);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_frame(10);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    rl_ports_script_frame(14);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    rl_ports_script_frame(15);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    rl_ports_script_frame(16);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_frame(21);
    CHECK(rl_ports_eval(x, &s) == -0.5f);
    rl_ports_script_frame(22);
    CHECK(rl_ports_eval(x, &s) == 0.0f);
    rl_ports_script_frame(30);
    CHECK(rl_ports_eval(zr, &s) == 0.0f);
    rl_ports_script_reset();
}

TEST(ports_input_script_present_hold_has_exact_boundaries)
{
    rl_ports_reset();
    rl_ports_script_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_set_script("p2+p2:p1.a"));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a");
    rl_frame_presented();
    rl_ports_script_frame(10);
    CHECK(rl_ports_eval(a, &s) == 0.0f); /* present 1 */
    rl_frame_presented();
    for (uint64_t frame = 11; frame <= 18; frame++) {
        rl_ports_script_frame(frame);
        CHECK(rl_ports_eval(a, &s) == 1.0f); /* present 2, across polls */
    }
    rl_frame_presented();
    rl_ports_script_frame(18); /* present 3, without advancing the script frame */
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    rl_ports_script_frame(19);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    rl_frame_presented();
    rl_ports_script_frame(19); /* present 4, exclusive end */
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_frame(20);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_reset();
    rl_frame_reset();
}

TEST(ports_input_script_present_hold_can_end_without_a_new_script_frame)
{
    rl_ports_reset();
    rl_ports_script_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_set_script("p1+p1:p1.a"));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a");
    rl_ports_script_frame(10);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_frame_presented();
    rl_ports_script_frame(10);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    rl_frame_presented();
    rl_ports_script_frame(10);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_reset();
    rl_frame_reset();
}

TEST(ports_input_script_mixes_frame_and_present_start_and_duration)
{
    rl_ports_reset();
    rl_ports_script_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_set_script("2+p1:p1.a,p2+2:p2.b"));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a"), b = rl_ports_find("p2", "b");
    rl_frame_presented();
    rl_ports_script_frame(1);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    rl_ports_script_frame(2);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    rl_ports_script_frame(9);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    rl_frame_presented();
    rl_ports_script_frame(10);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    rl_ports_script_frame(11);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    rl_ports_script_frame(12);
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    rl_ports_script_reset();
    rl_frame_reset();
}

TEST(ports_input_script_follow_reads_past_waiting_present_steps)
{
    rl_ports_reset();
    rl_ports_script_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 2));
    char path[512];
    snprintf(path, sizeof path, "%s/rl_present_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    CHECK(rl_ports_follow_script(path));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a"), b = rl_ports_find("p2", "b");
    rl_control_ref x = rl_ports_find("p1", "stick_x");
    CHECK(fputs("p10000+p5:p1.a\n1+2:p2.b\np2+p2:p1.stick_x=-0.5\n", f) >= 0);
    CHECK_EQ(fflush(f), 0);
    rl_frame_presented();
    rl_ports_script_frame(1);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    CHECK(rl_ports_eval(x, &s) == 0.0f);
    CHECK(fputs("2+1:p2.b\n", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    /* The original frame step is now expired; the late appended step is consumed despite the waiting p10000. */
    rl_frame_presented();
    rl_ports_script_frame(3);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    CHECK(rl_ports_eval(x, &s) == -0.5f);
    rl_ports_script_frame(4);
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    CHECK(rl_ports_eval(x, &s) == -0.5f);
    rl_frame_presented();
    rl_ports_script_frame(5);
    CHECK(rl_ports_eval(x, &s) == -0.5f);
    rl_frame_presented();
    rl_ports_script_frame(6);
    CHECK(rl_ports_eval(x, &s) == 0.0f);
    rl_ports_script_reset();
    rl_frame_reset();
    unlink(path);
}

TEST(ports_input_script_points_clicks_and_turns_the_wheel)
{
    rl_ports_script_reset();
    CHECK(rl_ports_set_script("5:mouse.x=0.25,5:mouse.y=0.75,6+3:mouse.left,8:mouse.wheel=-1"));
    float x = 0, y = 0;
    uint32_t held = 0, pressed = 0;
    int32_t wheel = 0;
    rl_ports_script_frame(4);
    rl_mouse_pointer(&x, &y, &held, &pressed, &wheel);
    rl_ports_script_frame(5);
    CHECK(rl_mouse_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK(x == 0.25f && y == 0.75f && held == 0 && pressed == 0);
    rl_ports_script_frame(6);
    CHECK(rl_mouse_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(held, 1u << RL_PTR_LEFT);
    CHECK_EQ(pressed, 1u << RL_PTR_LEFT);
    rl_ports_script_frame(7);
    CHECK(rl_mouse_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(held, 1u << RL_PTR_LEFT);
    CHECK_EQ(pressed, 0u);
    rl_ports_script_frame(8);
    CHECK(rl_mouse_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(wheel, -1);
    rl_ports_script_frame(9);
    CHECK(rl_mouse_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK(held == 0 && wheel == 0 && x == 0.25f);
    uint32_t w = 0, h = 0;
    CHECK(rl_mouse_picture_size(&w, &h));
    rl_ports_script_reset();
}

TEST(ports_input_script_holds_host_keys)
{
    rl_ports_script_reset();
    CHECK(rl_ports_set_script("10+2:key.j,10:key.nosuchkey"));
    uint64_t keys[4] = { 0 };
    rl_ports_script_frame(9);
    rl_ports_script_keys(keys);
    CHECK(!keys[0] && !keys[1] && !keys[2] && !keys[3]);
    rl_ports_script_frame(10);
    CHECK(rl_ports_read_binding("key:j", 0) == 1.0f);
    CHECK(rl_ports_read_binding("key:k", 0) == 0.0f);
    rl_ports_script_frame(12);
    CHECK(rl_ports_read_binding("key:j", 0) == 0.0f);
    rl_ports_script_reset();
}

TEST(ports_input_script_sets_settings_at_guest_frames)
{
    static const rl_setting_def defs[] = {
        { .key = "mod.fly", .type = RL_SETTING_BOOL },
        { .key = "speed", .type = RL_SETTING_INT, .min_int = 0, .max_int = 9 },
    };
    rl_settings_reset();
    rl_ports_reset();
    rl_ports_script_reset();
    CHECK_EQ(rl_settings_declare(defs, 2), 2);
    CHECK(rl_ports_valid_script("5:set:mod.fly=true"));
    CHECK(!rl_ports_valid_script("5:set:mod.fly"));
    CHECK(!rl_ports_valid_script("5:set:=1"));
    CHECK(rl_ports_set_script("5:set:mod.fly=true,8:set:speed=3,9:set:mod.fly=false"));
    rl_ports_script_frame(4);
    CHECK(!rl_setting_bool("mod.fly"));
    rl_ports_script_frame(5);
    CHECK(rl_setting_bool("mod.fly"));
    CHECK_EQ(rl_settings_set("mod.fly", "false"), RL_SETTING_OK);
    rl_ports_script_frame(6);
    CHECK(!rl_setting_bool("mod.fly"));
    rl_ports_script_frame(10);
    CHECK_EQ(rl_setting_int("speed"), 3);
    CHECK(!rl_setting_bool("mod.fly"));
    rl_ports_script_reset();
    rl_settings_reset();
}

TEST(ports_input_script_frames_behind_the_blocking_warm_up_screen_do_not_count)
{
    rl_ports_reset();
    rl_ports_script_reset();
    rl_warmup_reset();
    CHECK(rl_ports_declare(native, 2));
    CHECK(rl_ports_set_script("10:p1.a"));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a");
    rl_ports_script_frame(5);
    rl_warmup_begin(100, RL_WARMUP_BLOCKING);
    CHECK(rl_warmup_blocking());
    rl_ports_script_frame(6);
    rl_ports_script_frame(500);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_warmup_progress(100, 0);
    rl_warmup_saving();
    rl_warmup_end();
    rl_warmup_game_started();
    CHECK(!rl_warmup_blocking());
    /* The 495 frames from 6 to 500 passed behind the screen: guest frame 505 is the script's frame 10. */
    rl_ports_script_frame(504);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_frame(505);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    rl_ports_script_reset();
    rl_warmup_reset();
}

TEST(ports_input_script_refuses_bad_steps)
{
    rl_ports_script_reset();
    CHECK(rl_ports_valid_script(""));
    CHECK(rl_ports_valid_script("0:p1.a"));
    CHECK(rl_ports_valid_script("5+1:p1.a=0.25, 7:p2.lstick_x=-1,"));
    CHECK(!rl_ports_valid_script("p1.a"));
    CHECK(!rl_ports_valid_script("5:p1"));
    CHECK(!rl_ports_valid_script("5+0:p1.a"));
    CHECK(!rl_ports_valid_script("5:p1.a=2"));
    CHECK(!rl_ports_valid_script("5:P1.a"));
    CHECK(!rl_ports_valid_script("-1:p1.a"));
    CHECK(rl_ports_set_script("1:p1.a"));
    CHECK(!rl_ports_set_script("x"));
    rl_ports_script_frame(1);
    float v = 0.0f;
    CHECK(rl_ports_script_value("p1", "a", &v));
    CHECK(v == 1.0f);
    rl_ports_script_reset();
}

TEST(ports_input_script_reads_the_environment_at_the_first_frame)
{
    rl_ports_script_reset();
    setenv("RELIFT_INPUT_SCRIPT", "3:p1.b", 1);
    float v = 0.0f;
    rl_ports_script_frame(3);
    unsetenv("RELIFT_INPUT_SCRIPT");
    CHECK(rl_ports_script_value("p1", "b", &v));
    CHECK(!rl_ports_script_value("p1", "a", &v));
    rl_ports_script_reset();
}

TEST(ports_input_script_follows_a_file)
{
    rl_ports_reset();
    rl_ports_script_reset();
    CHECK(rl_ports_declare(native, 2));
    char path[512];
    snprintf(path, sizeof path, "%s/rl_script_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    CHECK(rl_ports_follow_script(path));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a");
    rl_control_ref b = rl_ports_find("p2", "b");
    fputs("2+2:p1.a\n5:p2", f);
    fflush(f);
    rl_ports_script_frame(1);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_frame(2);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    fputs(".b\n1+3:p1.a,", f);
    fflush(f);
    rl_ports_script_frame(4);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    rl_ports_script_frame(5);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    rl_ports_script_frame(7);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    fputs("\nbad\n", f);
    fclose(f);
    rl_ports_script_frame(8);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    rl_ports_script_reset();
    unlink(path);
    CHECK(!rl_ports_follow_script(path));
}

TEST(ports_input_script_replays_every_step_of_a_long_file)
{
    rl_ports_script_reset();
    char path[512];
    snprintf(path, sizeof path, "%s/rl_long_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    for (unsigned i = 0; i < 4096; i++)
        CHECK(fprintf(f, "%u+1:p1.c%u%c", 2 * i, i, i % 2 ? ',' : '\n') > 0);
    CHECK(fputs("#8192 pos end\n8192+1:p1.", f) >= 0);
    CHECK_EQ(fflush(f), 0);
    CHECK(rl_ports_follow_script(path));
    float value = 0;
    for (unsigned i = 0; i < 4096; i++) {
        char control[32];
        snprintf(control, sizeof control, "c%u", i);
        rl_ports_script_frame(2 * i);
        CHECK(rl_ports_script_value("p1", control, &value));
        rl_ports_script_frame(2 * i + 1);
        CHECK(!rl_ports_script_value("p1", control, &value));
    }
    CHECK(fputs("b\n", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    rl_ports_script_frame(8192);
    CHECK(rl_ports_script_value("p1", "b", &value));
    char text[32];
    CHECK(relift_record_expected("pos", text, sizeof text, NULL));
    CHECK(!strcmp(text, "end"));
    rl_ports_script_reset();
    unlink(path);
}

TEST(ports_input_script_skips_bad_lines_and_keeps_the_next_step)
{
    rl_ports_script_reset();
    char path[512];
    snprintf(path, sizeof path, "%s/rl_bad_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    CHECK(fprintf(f, "bad\n%05000d:p1.a\n2:p1.b\n", 1) > 0);
    CHECK_EQ(fclose(f), 0);
    CHECK(rl_ports_follow_script(path));
    rl_ports_script_frame(1);
#if defined(RL_DEBUG_STUB)
    char log[1024];
    rl_log_tail(log, sizeof log, 2);
    const char *first = strstr(log, "invalid step");
    CHECK(first && strstr(first + 1, "invalid step"));
#endif
    float value = 0;
    CHECK(!rl_ports_script_value("p1", "a", &value));
    rl_ports_script_frame(2);
    CHECK(rl_ports_script_value("p1", "b", &value));
    rl_ports_script_reset();
    unlink(path);
}

TEST(ports_input_script_keeps_notes_local_to_the_followed_file)
{
    rl_ports_script_reset();
    char path[512];
    snprintf(path, sizeof path, "%s/rl_switch_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    CHECK(fputs("#1 pos old\n#2 pos partial", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    CHECK(rl_ports_follow_script(path));
    rl_ports_script_frame(1);
    f = fopen(path, "w");
    CHECK(f != NULL);
    CHECK(fputs("1:p1.a\n", f) >= 0);
    CHECK_EQ(fclose(f), 0);
    CHECK(rl_ports_follow_script(path));
    rl_ports_script_frame(1);
    float value = 0;
    CHECK(rl_ports_script_value("p1", "a", &value));
    char text[32];
    CHECK(!relift_record_expected("pos", text, sizeof text, NULL));
    rl_ports_script_reset();
    unlink(path);
}

TEST(ports_input_script_rejects_overflowing_note_frames)
{
    rl_ports_script_reset();
    char path[512];
    snprintf(path, sizeof path, "%s/rl_note_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    fputs("#18446744073709551616 pos overflow\n", f);
    fclose(f);
    CHECK(rl_ports_follow_script(path));
    rl_ports_script_frame(UINT64_MAX);
    char text[64];
    uint64_t frame;
    CHECK(!relift_record_expected("pos", text, sizeof text, &frame));
    rl_ports_script_reset();
    unlink(path);
}

TEST(ports_input_script_accepts_maximum_note_frame)
{
    rl_ports_script_reset();
    char path[512];
    snprintf(path, sizeof path, "%s/rl_note_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    fputs("#18446744073709551615 pos boundary\n", f);
    fclose(f);
    CHECK(rl_ports_follow_script(path));
    rl_ports_script_frame(UINT64_MAX);
    char text[64];
    uint64_t frame = 0;
    CHECK(relift_record_expected("pos", text, sizeof text, &frame));
    CHECK(frame == UINT64_MAX);
    CHECK(!strcmp(text, "boundary"));
    rl_ports_script_reset();
    unlink(path);
}

TEST(ports_input_recording_plays_back_as_a_script_with_its_notes)
{
    rl_ports_reset();
    rl_ports_script_reset();
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_ports_declare(native, 2));
    char path[512];
    snprintf(path, sizeof path, "%s/rl_record_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    CHECK_EQ(rl_settings_set("debug.input_record", path), RL_SETTING_OK);
    CHECK(rl_ports_set_script("3+3:p1.a,4+2:p2.stick_x=-0.25"));
    for (uint64_t f = 1; f <= 8; f++) {
        rl_ports_script_frame(f);
        if (f == 4)
            relift_record_note("pos", "1.5 2.5, 3.5");
    }
    CHECK(relift_recording());
    rl_input_record_stop();
    CHECK(!relift_recording());
    char text[1024] = "";
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    CHECK(strstr(text, "3+3:p1.a=1\n") != NULL);
    CHECK(strstr(text, "4+2:p2.stick_x=-0.25\n") != NULL);
    CHECK(strstr(text, "#4 pos 1.5 2.5  3.5\n") != NULL);
    CHECK_EQ(rl_settings_set("debug.input_record", ""), RL_SETTING_OK);
    rl_ports_script_reset();
    CHECK(rl_ports_follow_script(path));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a"), x = rl_ports_find("p2", "stick_x");
    char got[64];
    uint64_t at = 0;
    rl_ports_script_frame(2);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    CHECK(!relift_record_expected("pos", got, sizeof got, &at));
    rl_ports_script_frame(4);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    CHECK(rl_ports_eval(x, &s) == -0.25f);
    CHECK(relift_record_expected("pos", got, sizeof got, &at));
    CHECK_EQ(at, 4u);
    CHECK(!strcmp(got, "1.5 2.5  3.5"));
    CHECK(!relift_record_expected("pos", got, sizeof got, &at));
    rl_ports_script_frame(6);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_reset();
    rl_settings_reset();
    unlink(path);
}

TEST(ports_input_script_host_steps_and_a_followed_settings_file_change_prompts_live)
{
    rl_ports_reset();
    rl_ports_script_reset();
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_input_use_reset();
    CHECK(rl_ports_declare(native, 2));
    char path[512];
    snprintf(path, sizeof path, "%s/rl_settings_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    CHECK(setenv("RELIFT_SETTINGS_FOLLOW", path, 1) == 0);
    CHECK(rl_ports_set_script("2:host.use_xbox,4:host.use_keyboard,5:host.use_nothing"));
    rl_ports_script_frame(1);
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    rl_ports_script_frame(2);
    CHECK_EQ(rl_input_family(), RL_FAMILY_XBOX);
    fputs("input.prompts=playstation5\ninput.prompts=", f);
    fflush(f);
    rl_ports_script_frame(3);
    CHECK_EQ(rl_input_family(), RL_FAMILY_PLAYSTATION5);
    fputs("auto\n", f);
    fflush(f);
    rl_ports_script_frame(4);
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    rl_prompt pr;
    fputs("bind.p1.a=key:q\n", f);
    fflush(f);
    rl_ports_script_frame(5);
    CHECK(rl_ports_prompt("p1", "a", true, &pr));
    CHECK_EQ(pr.kind, RL_PROMPT_KEY);
    CHECK_EQ(pr.value, 20);
    fclose(f);
    unsetenv("RELIFT_SETTINGS_FOLLOW");
    rl_ports_script_reset();
    rl_input_use_reset();
    rl_settings_reset();
    unlink(path);
}

TEST(ports_input_script_adds_a_last_step_with_no_separator_after)
{
    rl_ports_reset();
    rl_ports_script_reset();
    CHECK(rl_ports_declare(native, 2));
    char path[512];
    snprintf(path, sizeof path, "%s/rl_script_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w");
    CHECK(f != NULL);
    CHECK(rl_ports_follow_script(path));
    rl_input_snapshot s = blank();
    rl_control_ref a = rl_ports_find("p1", "a");
    rl_control_ref b = rl_ports_find("p2", "b");
    fputs("1+4:p1.a", f);
    fflush(f);
    rl_ports_script_frame(1);
    CHECK(rl_ports_eval(a, &s) == 0.0f);
    rl_ports_script_frame(2);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    fputs(",3:p2", f);
    fflush(f);
    rl_ports_script_frame(3);
    rl_ports_script_frame(4);
    CHECK(rl_ports_eval(b, &s) == 0.0f);
    fputs(".b", f);
    fflush(f);
    rl_ports_script_frame(5);
    rl_ports_script_frame(6);
    CHECK(rl_ports_eval(b, &s) == 1.0f);
    fclose(f);
    rl_ports_script_reset();
    unlink(path);
}

TEST(input_host_events_are_counted_by_kind)
{
    uint64_t all = rl_input_host_events(RL_INPUT_HOST_KINDS);
    uint64_t key = rl_input_host_events(RL_INPUT_HOST_KEY), pad = rl_input_host_events(RL_INPUT_HOST_PAD);
    rl_input_host_event(RL_INPUT_HOST_KEY);
    rl_input_host_event(RL_INPUT_HOST_KEY);
    rl_input_host_event(RL_INPUT_HOST_PAD);
    rl_input_host_event(RL_INPUT_HOST_KINDS);
    CHECK_EQ(rl_input_host_events(RL_INPUT_HOST_KEY), key + 2);
    CHECK_EQ(rl_input_host_events(RL_INPUT_HOST_PAD), pad + 1);
    CHECK_EQ(rl_input_host_events(RL_INPUT_HOST_KINDS), all + 3);
}

static void scripted(void *user, rl_input_snapshot *out)
{
    (void)user;
    out->pads[0].connected = true;
    out->pads[0].buttons = 1u << RL_BTN_SOUTH;
}

TEST(input_a_source_or_published_snapshot_is_not_host_input)
{
    uint64_t all = rl_input_host_events(RL_INPUT_HOST_KINDS);
    rl_input_snapshot s = blank();
    s.pads[0].buttons = 1u << RL_BTN_EAST;
    rl_input_publish(&s);
    rl_input_set_source(scripted, NULL);
    rl_input_sample(&s);
    rl_input_set_source(NULL, NULL);
    CHECK_EQ(rl_input_host_events(RL_INPUT_HOST_KINDS), all);
}

TEST(ports_a_key_tilt_scales_only_keys_on_axes_until_left)
{
    rl_ports_reset();
    rl_frame_reset();
    CHECK(rl_ports_declare(native, 1));
    CHECK(rl_ports_bind("p1", "stick_x", "gamepad:left_x,key:left-,key:right+"));
    rl_control_ref x = rl_ports_find("p1", "stick_x"), a = rl_ports_find("p1", "a");
    rl_input_snapshot s = blank();
    s.keys[1] |= 1ull << (80 % 64);
    s.keys[0] |= 1ull << 27;
    relift_input_key_tilt(0.45f);
    CHECK(fabsf(rl_ports_eval(x, &s) + 0.45f) < 1e-6f);
    CHECK(rl_ports_eval(a, &s) == 1.0f);
    CHECK(rl_ports_read_binding("key:left", 0) == 0.0f || rl_ports_read_binding("key:left", 0) == 1.0f);
    s.pads[0].lx = 32767;
    CHECK(rl_ports_eval(x, &s) == 1.0f);
    s.pads[0].lx = 0;
    for (int i = 0; i < 31; i++)
        rl_frame_presented();
    CHECK(rl_ports_eval(x, &s) == -1.0f);
    relift_input_key_tilt(0.5f);
    CHECK(rl_ports_eval(x, &s) == -0.5f);
    relift_input_key_tilt(1.0f);
    CHECK(rl_ports_eval(x, &s) == -1.0f);
    rl_ports_reset();
}

TEST(input_stick_dead_zones_cut_a_circle_of_each_stick_by_its_own_setting)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_input_snapshot s = blank();
    s.pads[0].lx = 3000;
    s.pads[0].ly = -3000;
    s.pads[0].rx = 3000;
    s.pads[1].ly = 6000;
    rl_input_dead_zone(&s);
    CHECK(s.pads[0].lx == 3000 && s.pads[0].ly == -3000 && s.pads[0].rx == 3000);
    CHECK_EQ(rl_settings_set("input.left_stick_dead_zone", "15"), RL_SETTING_OK);
    rl_input_dead_zone(&s);
    CHECK(s.pads[0].lx == 0 && s.pads[0].ly == 0);
    CHECK(s.pads[0].rx == 3000 && s.pads[0].ry == 0);
    CHECK(s.pads[1].ly == 6000);
    CHECK_EQ(rl_settings_set("input.right_stick_dead_zone", "10"), RL_SETTING_OK);
    rl_input_dead_zone(&s);
    CHECK(s.pads[0].rx == 0);
    s.pads[1].lx = 4000;
    s.pads[1].ly = 4000;
    rl_input_dead_zone(&s);
    CHECK(s.pads[1].lx == 4000 && s.pads[1].ly == 4000);
    rl_settings_reset();
}

/** @brief Feeds sticks at (l, r) on pad 0 every 10 ms from from_ns to to_ns. */
static void feed(int16_t lx, int16_t rx, uint64_t from_ns, uint64_t to_ns)
{
    for (uint64_t t = from_ns; t < to_ns; t += 10000000ull) {
        rl_input_snapshot s = blank();
        s.pads[0].lx = lx;
        s.pads[0].rx = rx;
        rl_input_measure_sample(&s, t);
    }
}

TEST(input_measure_sets_each_stick_just_past_where_it_rests)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    const uint64_t s0 = 1000000000ull;
    rl_input_measure_begin(s0);
    CHECK(rl_input_measuring());
    /* moving: every value is ignored, the far ones too */
    feed(32767, -32767, s0, s0 + RL_INPUT_MEASURE_MOVE_NS);
    CHECK_EQ(rl_setting_int("input.left_stick_dead_zone"), 0);
    /* hands off: the left stick rests at 6.1% (2000), the right at 1.5% (500) */
    feed(2000, 500, s0 + RL_INPUT_MEASURE_MOVE_NS, s0 + RL_INPUT_MEASURE_NS);
    feed(0, 0, s0 + RL_INPUT_MEASURE_NS, s0 + RL_INPUT_MEASURE_NS + 20000000ull);
    CHECK(!rl_input_measuring());
    CHECK_EQ(rl_setting_int("input.left_stick_dead_zone"), 9);
    CHECK_EQ(rl_setting_int("input.right_stick_dead_zone"), 4);
    char st[128];
    rl_input_measure_status(st, sizeof st);
    CHECK(strstr(st, "9") && strstr(st, "4"));
    rl_settings_reset();
}

TEST(input_measure_starts_from_its_button)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_input_measure_watch();
    CHECK(!rl_input_measuring());
    CHECK_EQ(rl_settings_set("input.measure_dead_zones", "press"), RL_SETTING_OK);
    CHECK(rl_input_measuring());
    rl_settings_reset();
}
TEST(ports_clear_override_restores_the_full_binding_default)
{
    char defaults[301];
    memset(defaults, ' ', sizeof defaults - 1);
    memcpy(defaults + sizeof defaults - sizeof "gamepad:east", "gamepad:east", sizeof "gamepad:east");
    const rl_control_decl controls[] = { { "action", RL_CONTROL_BUTTON, defaults, NULL } };
    const rl_port_decl port = { "p1", "Test pad", 1, controls };
    const char *key = "bind.p1.action";
    rl_input_snapshot s = blank();
    s.pads[0].buttons = 1u << RL_BTN_EAST;

    rl_settings_reset();
    rl_ports_reset();
    CHECK(rl_ports_declare(&port, 1));
    rl_control_ref button = rl_ports_find("p1", "action");
    CHECK(rl_ports_eval(button, &s) == 1.0f);

    char path[512];
    int fd = t_mkstemp(path, sizeof path, "long-binding-XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "{}\n", 3), 3);
    CHECK_EQ(close(fd), 0);
    char *argv[] = { "x", "--relift-settings", path, NULL };
    rl_settings_args(3, argv);
    CHECK(rl_settings_save(key, "gamepad:west"));
    CHECK(!strcmp(rl_setting_binding(key), "gamepad:west"));
    CHECK(rl_ports_eval(button, &s) == 0.0f);
    CHECK(rl_settings_save(key, NULL));
    unlink(path);

    CHECK(!strcmp(rl_setting_binding(key), defaults));
    CHECK(rl_ports_eval(button, &s) == 1.0f);
    char schema[8192];
    rl_settings_schema_json(schema, sizeof schema);
    CHECK(strstr(schema, defaults));
}

TEST(ports_refresh_defaults_without_replacing_empty_overrides)
{
    char text[320];
    memset(text, ' ', sizeof text);
    strcpy(text + 300, "gamepad:east");
    rl_control_decl ctrl = { "fire", RL_CONTROL_BUTTON, text, NULL };
    rl_port_decl port = { "p1", "Pad", 1, &ctrl };
    const char *key = "bind.p1.fire";
    rl_settings_reset();
    rl_ports_reset();
    CHECK(rl_ports_declare(&port, 1));
    CHECK(!strcmp(rl_setting_binding(key), text));
    rl_ports_reset();
    ctrl.defaults = "gamepad:west";
    CHECK(rl_ports_declare(&port, 1));
    CHECK(!strcmp(rl_setting_binding(key), ctrl.defaults));
    CHECK(rl_settings_set(key, "") == RL_SETTING_OK);
    rl_ports_reset();
    ctrl.defaults = "gamepad:east";
    CHECK(rl_ports_declare(&port, 1));
    CHECK(!strcmp(rl_settings_def(key)->def_str, ctrl.defaults));
    CHECK(!*rl_setting_binding(key));
    rl_input_snapshot snapshot = blank();
    snapshot.pads[0].buttons = 1u << RL_BTN_EAST;
    CHECK(rl_ports_eval(rl_ports_find("p1", "fire"), &snapshot) == 0.0f);
    rl_ports_reset();
    rl_settings_reset();
}
