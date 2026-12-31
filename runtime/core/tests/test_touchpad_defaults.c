/**
 * @file test_touchpad_defaults.c
 * @brief The generated controller must operate every declared button and no others.
 */
#include "runner.h"
#include "touchpad_matrix.h"

#include <relift/ports.h>
#include <relift/touchpad_layout.h>

#define BUTTON(id) { id, RL_CONTROL_BUTTON, NULL, NULL }

static const rl_control_decl buttons[] = {
    BUTTON("down"), BUTTON("up"), BUTTON("left"), BUTTON("right"), BUTTON("b"), BUTTON("a"), BUTTON("start"),
    BUTTON("select"), BUTTON("x"), BUTTON("y"), BUTTON("c"), BUTTON("z"), BUTTON("kstar"),
};

TEST(touchpad_builds_pairs_diamonds_and_rows_and_rejects_partial_pads)
{
    rl_touchpad_defaults defaults;
    rl_port_decl port = { "pad", "Joypad", 0, buttons };
    const tpm_picture pic = { 160, 160, true };
    for (unsigned n = 1; n <= RL_TP_COUNT(buttons); n++) {
        port.count = n;
        const rl_touchpad_guest *gu = rl_touchpad_build(&defaults, &port, n == 12 ? "rows" : n == 10 ? "diamond" : "pair", 160, 160, NULL);
        if (n != 6 && n != 7 && n != 8 && n != 10 && n != 12) {
            CHECK(!gu);
            continue;
        }
        CHECK(gu);
        CHECK_EQ(gu->portrait.nitems, n - 1);
        CHECK_EQ(gu->landscape.nitems, n - 1);
        CHECK_EQ(tpm_run(gu, &pic, 1), 0);
    }
}

TEST(touchpad_attach_rejects_an_unregistered_pad_and_unknown_controls)
{
    rl_touchpad_reset();
    rl_ports_reset();
    rl_settings_reset();
    rl_port_decl pad = { "p1", "Joypad", 8, buttons };
    CHECK(!rl_touchpad_attach(&pad, "test", 160, 160, NULL));
    pad.count = RL_TP_COUNT(buttons);
    CHECK(rl_ports_declare(&pad, 1));
    CHECK(!rl_touchpad_attach(&pad, "test", 160, 160, NULL));
    CHECK(!rl_touchpad_current());
    CHECK_EQ(rl_ports_control_count(RL_TOUCHPAD_PORT), 0);
    rl_ports_reset();
}

TEST(touchpad_defaults_reach_the_pad_on_touch_screens_and_desktop)
{
    static const rl_control_decl controls[] = {
        BUTTON("up"), BUTTON("right"), BUTTON("down"), BUTTON("left"), BUTTON("ii"), BUTTON("i"), BUTTON("run"),
    };
    static const rl_port_decl pad = { "pad", "Joypad", RL_TP_COUNT(controls), controls };
    for (int touch = 0; touch < 2; touch++) {
        rl_touchpad_reset();
        rl_settings_reset();
        rl_ports_reset();
        rl_touchpad_set_touch_screen(touch != 0);
        CHECK(rl_ports_declare(&pad, 1));
        CHECK(rl_touchpad_attach(&pad, "test", 160, 160, NULL));
        rl_ports_bind_defaults();
        CHECK_EQ(rl_touchpad_wanted(), touch);
        CHECK_EQ(rl_settings_set("input.touch_pad.show", "always"), RL_SETTING_OK);
        CHECK(rl_touchpad_wanted());
        rl_touchpad_view(1920, 1080, 2.625f, NULL);
        rl_touchpad_rect rects[16];
        uint32_t count = rl_touchpad_placed(rects, 16);
        CHECK_EQ(count, 6u);
        CHECK(!strcmp(rects[3].control, "i"));
        rl_touchpad_finger(1, RL_TOUCHPAD_DOWN, (rects[3].x0 + rects[3].x1) / 2, (rects[3].y0 + rects[3].y1) / 2);
        rl_input_snapshot s = { 0 };
        rl_touchpad_fill(s.touch_pad, RL_INPUT_TOUCH_PAD);
        CHECK(rl_ports_eval(rl_ports_find("pad", "i"), &s) == 1.0f);
        CHECK(rl_ports_eval(rl_ports_find("pad", "ii"), &s) == 0.0f);
        CHECK(rl_ports_bind("touchpad", "i", ""));
        CHECK(rl_ports_eval(rl_ports_find("pad", "i"), &s) == 0.0f);
    }
    rl_touchpad_reset();
    rl_settings_reset();
    rl_ports_reset();
}

TEST(touchpad_analog_pair_is_at_least_as_large_as_secondary_directions)
{
    static const rl_control_decl keys[] = {
        BUTTON("up"), BUTTON("right"), BUTTON("down"), BUTTON("left"), BUTTON("a"), BUTTON("b"),
        BUTTON("c_up"), BUTTON("c_down"), BUTTON("c_left"), BUTTON("c_right"), BUTTON("l"), BUTTON("r"), BUTTON("z"),
        { "stick_x", RL_CONTROL_AXIS, NULL, NULL }, { "stick_y", RL_CONTROL_AXIS, NULL, NULL },
    };
    rl_port_decl pad = { "p1", "Pad", RL_TP_COUNT(keys), keys };
    rl_touchpad_defaults defaults;
    const rl_touchpad_guest *gu = rl_touchpad_build(&defaults, &pad, "analog", 320, 240, NULL);
    CHECK(gu);
    for (int side = 0; side < 2; side++) {
        const rl_touchpad_layout *layout = side ? &gu->portrait : &gu->landscape;
        float primary = 0, secondary = 0;
        for (unsigned i = 0; i < layout->nitems; i++) {
            const rl_touchpad_item *item = &layout->items[i];
            if (item->shape != RL_TOUCHPAD_BUTTON)
                continue;
            if (!strcmp(item->controls[0], "a"))
                primary = item->w;
            if (!strcmp(item->controls[0], "c_right"))
                secondary = item->w;
        }
        CHECK(secondary > 0 && primary >= secondary);
    }
}

TEST(touchpad_three_button_arcs_roll_without_overlapping)
{
    static const rl_control_decl rows[] = {
        BUTTON("up"), BUTTON("right"), BUTTON("down"), BUTTON("left"), BUTTON("a"), BUTTON("b"), BUTTON("c"),
        BUTTON("x"), BUTTON("y"), BUTTON("z"),
    };
    const tpm_picture pic = { 320, 224, true };
    for (unsigned count = 3; count <= 6; count += 3) {
        rl_port_decl pad = { "p1", "Joypad", 4 + count, rows };
        rl_touchpad_defaults defaults;
        const rl_touchpad_guest *gu = rl_touchpad_build(&defaults, &pad, "arcs", 320, 224, NULL);
        CHECK(gu);
        CHECK_EQ(tpm_run(gu, &pic, 1), 0);
        rl_ports_reset();
        rl_settings_reset();
        CHECK(rl_ports_declare(&pad, 1));
        CHECK(rl_touchpad_attach(&pad, "arcs", 320, 224, NULL));
        rl_touchpad_set_touch_screen(true);
        for (unsigned v = 0; v < RL_TP_COUNT(g_tpm_views); v++) {
            rl_touchpad_set_clock((uint64_t)(100 * count + v) * 1000000000ull);
            rl_touchpad_view(g_tpm_views[v].w, g_tpm_views[v].h, g_tpm_views[v].ppd, g_tpm_views[v].safe);
            rl_touchpad_rect rects[16];
            CHECK_EQ(rl_touchpad_placed(rects, 16), 3 + count);
            rl_touchpad_rect *face = &rects[3];
            for (unsigned i = 0; i < count; i++) {
                if (i >= 3)
                    CHECK(face[i].x1 - face[i].x0 < face[i - 3].x1 - face[i - 3].x0);
                if (i % 3 == 0) {
                    CHECK(face[i].y0 > face[i + 1].y0 && face[i + 1].y0 > face[i + 2].y0);
                    CHECK(face[i].y0 - face[i + 1].y0 > face[i + 1].y0 - face[i + 2].y0);
                }
                for (unsigned j = 0; j < i; j++) {
                    tpm_shape a = { true, face[i].hit_x0, face[i].hit_y0, face[i].hit_x1, face[i].hit_y1 };
                    tpm_shape b = { true, face[j].hit_x0, face[j].hit_y0, face[j].hit_x1, face[j].hit_y1 };
                    CHECK(!tpm_meet(&a, &b));
                }
            }
            for (unsigned i = 0; i < count; i++) {
                rl_touchpad_finger(1, i ? RL_TOUCHPAD_MOVE : RL_TOUCHPAD_DOWN, (face[i].x0 + face[i].x1) / 2,
                                   (face[i].y0 + face[i].y1) / 2);
                rl_input_snapshot snapshot = { 0 };
                rl_touchpad_fill(snapshot.touch_pad, RL_INPUT_TOUCH_PAD);
                for (unsigned j = 0; j < count; j++)
                    CHECK_EQ(rl_ports_eval(rl_ports_find("p1", rows[4 + j].id), &snapshot), i == j);
            }
            rl_touchpad_finger(1, RL_TOUCHPAD_CANCEL, 0, 0);
        }
    }
    rl_touchpad_reset();
    rl_touchpad_set_clock(0);
    rl_touchpad_set_touch_screen(false);
    rl_settings_reset();
    rl_ports_reset();
}
