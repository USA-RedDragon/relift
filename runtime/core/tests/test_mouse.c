/**
 * @file test_mouse.c
 * @brief The mouse as a stick or a camera delta, and the controller family
 * for button prompts.
 */
#include "runner.h"

#include <relift/input.h>
#include <relift/mouse.h>
#include <relift/override.h>
#include <relift/ports.h>
#include <relift/settings.h>

#include <math.h>
#include <string.h>
#include <unistd.h>

#define MS INT64_C(1000000)

static const rl_control_decl look_controls[] = {
    { "rx", RL_CONTROL_AXIS, "gamepad:right_x,mouse:look_x", NULL },
    { "ry", RL_CONTROL_AXIS, "gamepad:right_y,mouse:look_y", NULL },
};
static const rl_port_decl look_ports[] = { { "p1", "Test pad", 2, look_controls } };

static bool near(float a, float b) { return fabsf(a - b) < 0.01f; }

static void setup(const char *mode)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_mouse_reset();
    CHECK_EQ(rl_settings_set("input.mouse.mode", mode), RL_SETTING_OK);
}

TEST(mouse_the_modes_and_their_defaults)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_mouse_mode(), RL_MOUSE_MODE_OFF);
    CHECK(rl_mouse_sensitivity() == 1.0);
    CHECK_EQ(rl_settings_set("input.mouse.mode", "stick"), RL_SETTING_OK);
    CHECK_EQ(rl_mouse_mode(), RL_MOUSE_MODE_STICK);
    CHECK_EQ(rl_settings_set("input.mouse.mode", "delta"), RL_SETTING_OK);
    CHECK_EQ(rl_mouse_mode(), RL_MOUSE_MODE_DELTA);
    CHECK_EQ(rl_settings_set("input.mouse.sensitivity", "9"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("input.mouse.sensitivity", "2.5"), RL_SETTING_OK);
    CHECK(rl_mouse_sensitivity() == 2.5);
}

TEST(mouse_off_ignores_motion)
{
    setup("off");
    rl_mouse_set_captured(true);
    rl_mouse_motion(100, 100);
    float x, y;
    rl_mouse_look(0, &x, &y);
    CHECK(x == 0 && y == 0);
    int32_t dx, dy;
    CHECK(!rl_mouse_take(&dx, &dy));
    CHECK(dx == 0 && dy == 0);
}

TEST(mouse_look_follows_motion_and_settles_when_it_stops)
{
    setup("stick");
    rl_mouse_set_captured(true);
    rl_mouse_motion(10, 0);
    float x, y;
    rl_mouse_look(0, &x, &y);
    CHECK(near(x, 0.3f));
    CHECK(near(y, 0.0f));
    int64_t t = 10 * MS;
    float prev = x;
    int settled = 0;
    for (int i = 0; i < 40 && !settled; i++, t += 10 * MS) {
        rl_mouse_look(t, &x, &y);
        CHECK(x <= prev + 1e-6f);
        prev = x;
        settled = x < 0.02f;
    }
    CHECK(settled);
    CHECK(t <= 300 * MS);
}

TEST(mouse_look_lifts_a_small_motion_past_the_dead_zone_and_clamps_a_big_one)
{
    setup("stick");
    rl_mouse_set_captured(true);
    rl_mouse_motion(1, 0);
    float x, y;
    rl_mouse_look(0, &x, &y);
    CHECK(near(x, 0.2f));
    rl_mouse_reset();
    rl_mouse_set_captured(true);
    rl_mouse_motion(2000, -2000);
    rl_mouse_look(0, &x, &y);
    CHECK(near(x, 0.7071f));
    CHECK(near(y, 0.7071f));
}

TEST(mouse_look_up_is_positive_and_inversion_flips_each_axis)
{
    setup("stick");
    rl_mouse_set_captured(true);
    rl_mouse_motion(0, -10);
    float x, y;
    rl_mouse_look(0, &x, &y);
    CHECK(near(y, 0.3f));
    CHECK_EQ(rl_settings_set("input.mouse.invert_y", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("input.mouse.invert_x", "true"), RL_SETTING_OK);
    rl_mouse_reset();
    rl_mouse_set_captured(true);
    rl_mouse_motion(10, -10);
    rl_mouse_look(0, &x, &y);
    CHECK(near(x, -0.3f));
    CHECK(near(y, -0.3f));
}

TEST(mouse_look_scales_with_sensitivity)
{
    setup("stick");
    CHECK_EQ(rl_settings_set("input.mouse.sensitivity", "2.0"), RL_SETTING_OK);
    rl_mouse_set_captured(true);
    rl_mouse_motion(10, 0);
    float x, y;
    rl_mouse_look(0, &x, &y);
    CHECK(near(x, 0.6f));
}

TEST(mouse_look_is_zero_when_not_captured_or_released)
{
    setup("stick");
    rl_mouse_motion(50, 50);
    float x, y;
    rl_mouse_look(0, &x, &y);
    CHECK(x == 0 && y == 0);
    rl_mouse_set_captured(true);
    rl_mouse_motion(50, 0);
    rl_mouse_set_captured(false);
    rl_mouse_look(10 * MS, &x, &y);
    CHECK(x == 0 && y == 0);
}

TEST(mouse_look_after_a_long_pause_starts_afresh)
{
    setup("stick");
    rl_mouse_set_captured(true);
    rl_mouse_motion(10, 0);
    float x, y;
    rl_mouse_look(0, &x, &y);
    rl_mouse_look(5000 * MS, &x, &y);
    CHECK(near(x, 0.24f));
    rl_mouse_look(5010 * MS, &x, &y);
    CHECK(x < 0.03f);
}

TEST(mouse_look_bindings_read_the_snapshot_and_merge_with_the_pad)
{
    setup("stick");
    rl_ports_reset();
    CHECK(rl_ports_declare(look_ports, 1));
    CHECK(rl_ports_valid_binding("mouse:look_x,mouse:look_y-"));
    CHECK(!rl_ports_valid_binding("mouse:look_z"));
    CHECK(rl_ports_look_bound());
    rl_control_ref rx = rl_ports_find("p1", "rx"), ry = rl_ports_find("p1", "ry");
    rl_input_snapshot s;
    memset(&s, 0, sizeof s);
    s.pads[0].connected = true;
    s.pointer.look_x = 0.5f;
    s.pointer.look_y = -0.75f;
    CHECK(near(rl_ports_eval(rx, &s), 0.5f));
    CHECK(near(rl_ports_eval(ry, &s), -0.75f));
    s.pads[0].rx = 32767;
    CHECK(near(rl_ports_eval(rx, &s), 1.0f));
    CHECK(rl_ports_bind("p1", "rx", "gamepad:right_x"));
    CHECK(rl_ports_bind("p1", "ry", ""));
    CHECK(!rl_ports_look_bound());
}

TEST(mouse_a_click_captures_only_when_something_reads_the_motion)
{
    setup("stick");
    rl_ports_reset();
    CHECK(!rl_mouse_wanted());
    CHECK(rl_ports_declare(look_ports, 1));
    CHECK(rl_mouse_wanted());
    CHECK_EQ(rl_settings_set("input.mouse.capture", "false"), RL_SETTING_OK);
    CHECK(!rl_mouse_wanted());
    CHECK_EQ(rl_settings_set("input.mouse.capture", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("input.mouse.mode", "off"), RL_SETTING_OK);
    CHECK(!rl_mouse_wanted());
}

TEST(mouse_delta_is_taken_once_and_scaled)
{
    setup("delta");
    rl_ports_reset();
    float x, y;
    CHECK(!relift_mouse_delta(&x, &y));
    CHECK(rl_mouse_wanted());
    rl_mouse_set_captured(true);
    rl_mouse_motion(4, 6);
    rl_mouse_motion(1, -2);
    int32_t dx, dy;
    CHECK(rl_mouse_take(&dx, &dy));
    CHECK_EQ(dx, 5);
    CHECK_EQ(dy, 4);
    CHECK(rl_mouse_take(&dx, &dy));
    CHECK(dx == 0 && dy == 0);
    CHECK_EQ(rl_settings_set("input.mouse.sensitivity", "2.0"), RL_SETTING_OK);
    rl_mouse_motion(3, 5);
    CHECK(relift_mouse_delta(&x, &y));
    CHECK(near(x, 6.0f));
    CHECK(near(y, -10.0f));
    CHECK_EQ(rl_settings_set("input.mouse.invert_y", "true"), RL_SETTING_OK);
    rl_mouse_motion(0, 5);
    CHECK(relift_mouse_delta(&x, &y));
    CHECK(near(y, 10.0f));
}

TEST(mouse_delta_mode_leaves_the_look_at_rest_while_a_program_takes_the_motion)
{
    setup("delta");
    rl_mouse_set_captured(true);
    float x, y;
    CHECK(relift_mouse_delta(&x, &y));
    rl_mouse_motion(50, 50);
    rl_mouse_look(0, &x, &y);
    CHECK(x == 0 && y == 0);
    CHECK(relift_mouse_delta(&x, &y));
    CHECK(near(x, 50.0f));
}

TEST(mouse_delta_mode_is_the_stick_when_no_program_takes_the_motion)
{
    setup("delta");
    rl_mouse_set_captured(true);
    rl_mouse_motion(10, 0);
    float x, y;
    rl_mouse_look(0, &x, &y);
    CHECK(near(x, 0.3f));
    CHECK(relift_mouse_delta(&x, &y));
    CHECK(x == 0 && y == 0);
    usleep(200000);
    rl_mouse_motion(10, 0);
    rl_mouse_look(100 * MS, &x, &y);
    CHECK(x > 0.2f);
    rl_mouse_look(110 * MS, &x, &y);
    CHECK(relift_mouse_delta(&x, &y));
    CHECK(x == 0 && y == 0);
}

TEST(mouse_delta_a_program_may_give_motion_back_to_the_stick)
{
    setup("delta");
    CHECK_EQ(rl_settings_set("input.mouse.sensitivity", "2.0"), RL_SETTING_OK);
    rl_mouse_set_captured(true);
    rl_mouse_motion(5, -5);
    float x, y;
    CHECK(relift_mouse_delta(&x, &y));
    relift_mouse_give_back(x, y);
    float lx, ly;
    rl_mouse_look(0, &lx, &ly);
    CHECK(near(lx, 0.3f));
    CHECK(near(ly, 0.3f));
    relift_mouse_give_back(0, 0);
    setup("off");
    rl_mouse_set_captured(true);
    relift_mouse_give_back(5, 5);
    rl_mouse_look(0, &lx, &ly);
    CHECK(lx == 0 && ly == 0);
}

TEST(mouse_sensitivity_steps_stay_in_range)
{
    setup("stick");
    rl_mouse_sensitivity_step(1);
    CHECK(near((float)rl_mouse_sensitivity(), 1.3f));
    rl_mouse_sensitivity_step(-1);
    rl_mouse_sensitivity_step(-1);
    CHECK(near((float)rl_mouse_sensitivity(), 0.8f));
    for (int i = 0; i < 40; i++)
        rl_mouse_sensitivity_step(-1);
    CHECK(near((float)rl_mouse_sensitivity(), 0.1f));
    for (int i = 0; i < 60; i++)
        rl_mouse_sensitivity_step(1);
    CHECK(near((float)rl_mouse_sensitivity(), 5.0f));
}

static void pad_source(void *user, rl_input_snapshot *out)
{
    const unsigned *families = user;
    for (int i = 0; i < 3; i++) {
        out->pads[i].connected = true;
        out->pads[i].family = (uint8_t)families[i];
    }
}

TEST(input_family_starts_from_the_first_pad_with_a_family)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_input_use_reset();
    unsigned fam[3] = { 0, RL_FAMILY_PLAYSTATION5, RL_FAMILY_SWITCH };
    rl_input_set_source(pad_source, fam);
    CHECK_EQ(rl_input_family(), RL_FAMILY_PLAYSTATION5);
    CHECK_EQ(relift_input_family(), RL_FAMILY_PLAYSTATION5);
    rl_input_use_reset();
    fam[1] = 0;
    CHECK_EQ(rl_input_family(), RL_FAMILY_SWITCH);
    rl_input_use_reset();
    fam[2] = 0;
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    rl_input_set_source(NULL, NULL);
    rl_input_use_reset();
}

TEST(input_use_rule_names_the_family_a_device_switches_to)
{
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_KEY, 0, 0), RL_FAMILY_KEYBOARD);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_MOUSE_BUTTON, RL_FAMILY_XBOX, 0), RL_FAMILY_KEYBOARD);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_MOUSE_MOTION, 0, 30000), RL_FAMILY_COUNT);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_TOUCH, 0, 0), RL_FAMILY_COUNT);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_PAD_BUTTON, RL_FAMILY_PLAYSTATION5, 0), RL_FAMILY_PLAYSTATION5);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_PAD_BUTTON, 0, 0), RL_FAMILY_XBOX);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_PAD_BUTTON, 99, 0), RL_FAMILY_XBOX);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_PAD_AXIS, RL_FAMILY_SWITCH, RL_INPUT_USE_DEADZONE - 1), RL_FAMILY_COUNT);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_PAD_AXIS, RL_FAMILY_SWITCH, -(RL_INPUT_USE_DEADZONE - 1)), RL_FAMILY_COUNT);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_PAD_AXIS, RL_FAMILY_SWITCH, RL_INPUT_USE_DEADZONE), RL_FAMILY_SWITCH);
    CHECK_EQ(rl_input_use_family(RL_INPUT_USE_PAD_AXIS, RL_FAMILY_SWITCH, -32768), RL_FAMILY_SWITCH);
}

TEST(input_family_follows_the_device_last_used)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_input_use_reset();
    unsigned fam[3] = { 0, 0, 0 };
    rl_input_set_source(pad_source, fam);
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    uint32_t s0 = rl_input_family_serial();
    /* A pad that connects switches nothing until it sends input. */
    fam[0] = RL_FAMILY_XBOX;
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    CHECK_EQ(rl_input_family_serial(), s0);
    /* A stick resting inside the deadzone is not input; past it, it is. */
    rl_input_used(RL_INPUT_USE_PAD_AXIS, RL_FAMILY_XBOX, 3000);
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    rl_input_used(RL_INPUT_USE_PAD_AXIS, RL_FAMILY_XBOX, -20000);
    CHECK_EQ(rl_input_family(), RL_FAMILY_XBOX);
    uint32_t s1 = rl_input_family_serial();
    CHECK(s1 != s0);
    /* Mouse motion alone keeps the pad's; a click or a key takes the keyboard's. */
    rl_input_used(RL_INPUT_USE_MOUSE_MOTION, 0, 0);
    CHECK_EQ(rl_input_family(), RL_FAMILY_XBOX);
    CHECK_EQ(rl_input_family_serial(), s1);
    rl_input_used(RL_INPUT_USE_MOUSE_BUTTON, 0, 0);
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    rl_input_used(RL_INPUT_USE_PAD_BUTTON, RL_FAMILY_PLAYSTATION4, 0);
    CHECK_EQ(rl_input_family(), RL_FAMILY_PLAYSTATION4);
    rl_input_used(RL_INPUT_USE_KEY, 0, 0);
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    /* The setting still forces a family. */
    CHECK_EQ(rl_settings_set("input.prompts", "steam"), RL_SETTING_OK);
    rl_input_used(RL_INPUT_USE_PAD_BUTTON, RL_FAMILY_XBOX, 0);
    CHECK_EQ(rl_input_family(), RL_FAMILY_STEAM);
    CHECK_EQ(rl_settings_set("input.prompts", "auto"), RL_SETTING_OK);
    CHECK_EQ(rl_input_family(), RL_FAMILY_XBOX);
    rl_input_set_source(NULL, NULL);
    rl_input_use_reset();
}

TEST(input_family_setting_overrides_the_pad_and_the_serial_counts_changes)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_input_use_reset();
    unsigned fam[3] = { RL_FAMILY_XBOX, 0, 0 };
    rl_input_set_source(pad_source, fam);
    uint32_t s0 = rl_input_family_serial();
    CHECK_EQ(rl_input_family_serial(), s0);
    CHECK_EQ(rl_settings_set("input.prompts", "playstation4"), RL_SETTING_OK);
    CHECK_EQ(rl_input_family(), RL_FAMILY_PLAYSTATION4);
    uint32_t s1 = rl_input_family_serial();
    CHECK(s1 != s0);
    CHECK_EQ(relift_input_family_serial(), s1);
    CHECK_EQ(rl_settings_set("input.prompts", "keyboard"), RL_SETTING_OK);
    CHECK_EQ(rl_input_family(), RL_FAMILY_KEYBOARD);
    CHECK_EQ(rl_settings_set("input.prompts", "auto"), RL_SETTING_OK);
    CHECK_EQ(rl_input_family(), RL_FAMILY_XBOX);
    CHECK(!strcmp(rl_input_family_name(RL_FAMILY_STEAM), "steam"));
    CHECK(!strcmp(rl_input_family_name(99), "unknown"));
    rl_input_set_source(NULL, NULL);
}

static const rl_control_decl prompt_controls[] = {
    { "a", RL_CONTROL_BUTTON, "key:l,gamepad:east,key:space", NULL },
    { "b", RL_CONTROL_BUTTON, "mouse:right,gamepad2:south,gamepad:west", NULL },
    { "stick_x", RL_CONTROL_AXIS, "gamepad:left_x,key:d+,key:a-", NULL },
    { "left", RL_CONTROL_BUTTON, "gamepad:left_x-", NULL },
    { "none", RL_CONTROL_BUTTON, NULL, NULL },
};
static const rl_port_decl prompt_ports[] = { { "p1", "Test pad", 5, prompt_controls } };

TEST(prompts_name_the_first_binding_of_the_asked_device)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(prompt_ports, 1));
    rl_prompt p;
    CHECK(rl_ports_prompt("p1", "a", false, &p));
    CHECK_EQ(p.kind, RL_PROMPT_PAD_BUTTON);
    CHECK_EQ(p.value, RL_BTN_EAST);
    CHECK_EQ(p.half, 0);
    CHECK(rl_ports_prompt("p1", "a", true, &p));
    CHECK_EQ(p.kind, RL_PROMPT_KEY);
    CHECK_EQ(p.value, 15);
    CHECK(rl_ports_prompt("p1", "b", true, &p));
    CHECK_EQ(p.kind, RL_PROMPT_MOUSE);
    CHECK_EQ(p.value, RL_PTR_RIGHT);
    CHECK(rl_ports_prompt("p1", "b", false, &p));
    CHECK_EQ(p.value, RL_BTN_SOUTH);
    CHECK(rl_ports_prompt("p1", "stick_x", false, &p));
    CHECK_EQ(p.kind, RL_PROMPT_PAD_AXIS);
    CHECK_EQ(p.value, 0);
    CHECK(rl_ports_prompt("p1", "stick_x", true, &p));
    CHECK_EQ(p.kind, RL_PROMPT_KEY);
    CHECK_EQ(p.half, 1);
    CHECK(rl_ports_prompt("p1", "left", false, &p));
    CHECK_EQ(p.half, -1);
    CHECK(!rl_ports_prompt("p1", "left", true, &p));
    CHECK_EQ(p.kind, RL_PROMPT_NONE);
    CHECK(!rl_ports_prompt("p1", "none", false, &p));
    CHECK(!rl_ports_prompt("p1", "missing", false, &p));
    CHECK(!rl_ports_prompt("p9", "a", false, &p));
}

TEST(a_prompt_of_one_half_takes_that_halfs_binding)
{
    rl_ports_reset();
    CHECK(rl_ports_declare(prompt_ports, 1));
    rl_prompt p;
    CHECK(rl_ports_prompt_half("p1", "stick_x", true, -1, &p));
    CHECK_EQ(p.kind, RL_PROMPT_KEY);
    CHECK_EQ(p.value, 4);
    CHECK(rl_ports_prompt_half("p1", "stick_x", true, 1, &p));
    CHECK_EQ(p.value, 7);
    CHECK(rl_ports_prompt_half("p1", "stick_x", false, -1, &p));
    CHECK_EQ(p.kind, RL_PROMPT_PAD_AXIS);
    CHECK_EQ(p.half, 0);
}

TEST(prompts_follow_rebinding_and_the_family)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(prompt_ports, 1));
    rl_prompt p;
    CHECK(relift_input_prompt("p1", "a", &p));
    CHECK_EQ(p.kind, RL_PROMPT_KEY);
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    CHECK(relift_input_prompt("p1", "a", &p));
    CHECK_EQ(p.kind, RL_PROMPT_PAD_BUTTON);
    CHECK(rl_ports_bind("p1", "a", "gamepad:north"));
    CHECK(relift_input_prompt("p1", "a", &p));
    CHECK_EQ(p.value, RL_BTN_NORTH);
}

TEST(mouse_pointer_gives_the_point_over_the_picture_and_its_size)
{
    setup("off");
    uint32_t w, h;
    CHECK(!relift_picture_size(&w, &h));
    CHECK(w == 0 && h == 0);
    float x, y;
    uint32_t held, pressed;
    int32_t wheel;
    rl_mouse_point(true, 0.25f, 0.75f, 1u << RL_PTR_LEFT, 1920, 1080);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK(near(x, 0.25f) && near(y, 0.75f));
    CHECK_EQ(held, 1u << RL_PTR_LEFT);
    CHECK_EQ(pressed, 0u);
    CHECK_EQ(wheel, 0);
    CHECK(relift_picture_size(&w, &h));
    CHECK(w == 1920 && h == 1080);
    rl_mouse_point(false, 0, 0, 0, 1920, 1080);
    CHECK(!relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK(x == 0 && y == 0 && held == 0);
    CHECK(relift_picture_size(&w, &h));
    rl_mouse_point(true, 1.5f, 0.5f, 0, 1920, 1080);
    CHECK(!relift_pointer(&x, &y, &held, &pressed, &wheel));
}

TEST(mouse_pointer_presses_count_once_and_only_while_a_program_points)
{
    setup("off");
    float x, y;
    uint32_t held, pressed;
    int32_t wheel;
    rl_mouse_point(true, 0.5f, 0.5f, 0, 640, 480);
    rl_mouse_press(RL_PTR_LEFT);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(pressed, 0u);
    rl_mouse_press(RL_PTR_LEFT);
    rl_mouse_press(RL_PTR_RIGHT);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(pressed, (1u << RL_PTR_LEFT) | (1u << RL_PTR_RIGHT));
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(pressed, 0u);
    rl_mouse_press(RL_PTR_MIDDLE);
    rl_mouse_point(false, 0, 0, 0, 640, 480);
    CHECK(!relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(pressed, 0u);
    rl_mouse_point(true, 0.5f, 0.5f, 0, 640, 480);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(pressed, 0u);
    usleep(200000);
    CHECK(!rl_mouse_pointing());
    rl_mouse_press(RL_PTR_LEFT);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(pressed, 0u);
}

TEST(mouse_wheel_adds_up_notches_while_a_program_reads_them)
{
    setup("off");
    float x, y;
    uint32_t held, pressed;
    int32_t wheel;
    rl_mouse_point(true, 0.5f, 0.5f, 0, 640, 480);
    rl_mouse_wheel(1.0f);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(wheel, 0);
    rl_mouse_wheel(1.0f);
    rl_mouse_wheel(1.0f);
    rl_mouse_wheel(-0.5f);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(wheel, 1);
    rl_mouse_wheel(0.5f);
    CHECK_EQ(relift_wheel(), 1);
    rl_mouse_wheel(-2.0f);
    CHECK_EQ(relift_wheel(), -2);
    CHECK_EQ(relift_wheel(), 0);
    usleep(200000);
    rl_mouse_wheel(3.0f);
    CHECK_EQ(relift_wheel(), 0);
}

TEST(mouse_wheel_alone_leaves_the_mouse_to_the_camera)
{
    setup("delta");
    float x, y;
    CHECK(!relift_mouse_delta(&x, &y));
    rl_mouse_set_captured(true);
    CHECK_EQ(relift_wheel(), 0);
    rl_mouse_wheel(-1.0f);
    CHECK_EQ(relift_wheel(), -1);
    CHECK(!rl_mouse_pointing());
    CHECK(rl_mouse_wanted());
}

TEST(mouse_pointing_lets_the_mouse_go_and_capture_comes_back_after)
{
    setup("delta");
    float x, y;
    uint32_t held, pressed;
    int32_t wheel;
    CHECK(!relift_mouse_delta(&x, &y));
    CHECK(rl_mouse_wanted());
    rl_mouse_set_captured(true);
    rl_mouse_point(true, 0.5f, 0.5f, 0, 640, 480);
    CHECK(!relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK(rl_mouse_pointing());
    CHECK(!rl_mouse_wanted());
    rl_mouse_set_captured(false);
    rl_mouse_press(RL_PTR_LEFT);
    CHECK(relift_pointer(&x, &y, &held, &pressed, &wheel));
    CHECK_EQ(pressed, 1u << RL_PTR_LEFT);
    CHECK(relift_mouse_delta(&x, &y) == false);
    usleep(200000);
    CHECK(!rl_mouse_pointing());
    CHECK(!relift_mouse_delta(&x, &y));
    CHECK(rl_mouse_wanted());
}
