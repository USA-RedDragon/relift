/** @file test_wii_bt.c
 * @brief USB transfers from the guest Bluetooth stack's perspective.
 */
#include "input_wire.h"
#include "runner.h"
#include "wii_bt.h"
#include <string.h>
#include <relift/mouse.h>
#include <relift/ports.h>
#include <relift/pad_audio.h>
#include <relift/settings.h>
#include "wii_input.h"
#include "wii_settings.h"

TEST(wii_bindings_and_motion_are_per_player)
{
    rl_wii_controls controls = {0};
    rl_wii_controls_init(&controls);
    rl_input_snapshot s = {0};
    s.keys[0] = 1ull << 27; /* X */
    s.pads[1].connected = true;
    s.pads[1].buttons = (1u << RL_BTN_EAST) | (1u << RL_BTN_LEFT_SHOULDER);
    s.pads[1].lx = 32767;
    s.pads[1].accel_valid = true;
    s.pads[1].accel[0] = 9.80665f;
    s.pads[1].gyro_valid = true;
    s.pads[1].gyro[1] = 1.0f;
    rl_mouse_script_point(0.25f, 0.5f, 0, 0, 0);
    rl_wii_input a = {0}, b = {0};
    rl_wii_controls_sample(&controls, 0, &s, 5, &a);
    rl_wii_controls_sample(&controls, 1, &s, 5, &b);
    CHECK(a.buttons == 8 && a.visible && a.x == 652 && a.y == 494);
    CHECK(b.buttons == 4 && b.cz == 2 && b.lx == 255);
    CHECK(b.accel[0] == 616 && b.visible && b.x > 512);
    CHECK(rl_ports_find("p4", "wii_shake") != RL_PORT_NONE);
    CHECK(rl_wii_controls_extension(0) == RL_WII_NUNCHUK);
    rl_settings_set("wii.p1.extension", "classic");
    CHECK(rl_wii_controls_extension(0) == RL_WII_CLASSIC);
}

/* The camera position of the Remote's pointer for a pointer at (x, y) over the picture. */
static void aim(float x, float y, int *cx, int *cy)
{
    rl_wii_controls controls = {0};
    rl_wii_controls_init(&controls);
    rl_input_snapshot s = {0};
    rl_mouse_script_point(x, y, 0, 0, 0);
    rl_wii_input in = {0};
    rl_wii_controls_sample(&controls, 0, &s, 5, &in);
    CHECK(in.visible);
    *cx = in.x;
    *cy = in.y;
}

TEST(wii_pointer_covers_the_screen_with_the_bar_above_or_below)
{
    /* The screen is 560 by 420 camera units (Nintendo's DPD convention, as in wiiuse's ir.c); its centre is 110
     * units below the camera's centre when the sensor bar is above the screen and above it when below, so a pointer
     * anywhere on the picture lands inside the box libogc's and the SDK's pointer code accept. */
    rl_wii_declare_settings();
    int x, y;
    aim(0, 0, &x, &y);
    CHECK(x == 792 && y == 284);
    aim(1, 1, &x, &y);
    CHECK(x == 232 && y == 704);
    aim(0.5f, 0.5f, &x, &y);
    CHECK(x == 512 && y == 494);
    rl_settings_set("wii.sensor_bar", "below");
    aim(0, 0, &x, &y);
    CHECK(y == 64);
    aim(1, 1, &x, &y);
    CHECK(y == 484);
    rl_settings_set("wii.sensor_bar", "above");
}

TEST(wii_bt_reset_scan_and_incoming_link)
{
    rl_wii_bt *bt = rl_wii_bt_create();
    CHECK(bt);
    uint8_t p[260];
    CHECK(!rl_wii_bt_transfer(bt, 0x81, p, sizeof p));
    CHECK(rl_wii_bt_transfer(bt, 0, (uint8_t[]){3, 12, 0}, 3) == 3);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, 1) < 0);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6);
    CHECK(!memcmp(p, (uint8_t[]){14, 4, 1, 3, 12, 0}, 6));
    CHECK(rl_wii_bt_transfer(bt, 0, (uint8_t[]){0x1a, 12, 1, 2}, 4) == 4);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6);
    rl_wii_bt_tick(bt, 250);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 12);
    CHECK(!memcmp(p, (uint8_t[]){4, 10, 1, 1, 0, 0, 0, 2, 4, 0x25, 0, 1}, 12));
    CHECK(rl_wii_bt_transfer(bt, 0, (uint8_t[]){9, 4, 7, 1, 1, 0, 0, 0, 2, 0}, 10) == 10);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6 && p[0] == 15);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 13 && p[0] == 3 && p[3] == 1);
    rl_wii_bt_tick(bt, 500);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 16);
    CHECK(!memcmp(p + 8, (uint8_t[]){2, 1, 4, 0, 17, 0, 64, 0}, 8));
    rl_wii_bt_destroy(bt);
}

/* Runs page scan for a second of guest time and counts the Remotes that ask to connect. */
static unsigned remotes_asking(void)
{
    rl_wii_bt *bt = rl_wii_bt_create();
    uint8_t p[260];
    rl_wii_bt_transfer(bt, 0, (uint8_t[]){0x1a, 12, 1, 2}, 4);
    unsigned n = 0;
    for (uint64_t ms = 0; ms <= 1000; ms += 5) {
        rl_wii_bt_tick(bt, ms);
        int got;
        while ((got = rl_wii_bt_transfer(bt, 0x81, p, sizeof p)) > 0)
            n += p[0] == 4;
    }
    rl_wii_bt_destroy(bt);
    return n;
}

TEST(wii_bt_only_connected_remotes_ask_to_connect)
{
    /* Remote 1 is on by default and the others are off, as a console with one Remote turned on. */
    CHECK_EQ(remotes_asking(), 1);
    rl_settings_set("wii.p1.remote", "false");
    CHECK_EQ(remotes_asking(), 0);
    rl_settings_set("wii.p2.remote", "true");
    rl_settings_set("wii.p4.remote", "true");
    CHECK_EQ(remotes_asking(), 2);
    rl_settings_set("wii.p1.remote", "true");
    rl_settings_set("wii.p2.remote", "false");
    rl_settings_set("wii.p4.remote", "false");
}

TEST(wii_bt_rewriting_scan_enable_does_not_hold_back_a_remote)
{
    /* NSMB Wii's Bluetooth stack rewrites Write Scan Enable (page scan on) every few tens of milliseconds while it
     * waits for a Remote. Writing the value already set changes nothing on the controller, so a Remote that is on
     * still asks to connect. */
    rl_wii_bt *bt = rl_wii_bt_create();
    uint8_t p[260];
    unsigned asked = 0;
    for (uint64_t ms = 0; ms <= 1000; ms += 5) {
        if (ms % 40 == 0)
            CHECK(rl_wii_bt_transfer(bt, 0, (uint8_t[]){0x1a, 12, 1, 2}, 4) == 4);
        rl_wii_bt_tick(bt, ms);
        while (rl_wii_bt_transfer(bt, 0x81, p, sizeof p) > 0)
            asked += p[0] == 4;
    }
    CHECK_EQ(asked, 1);
    rl_wii_bt_destroy(bt);
}

TEST(wii_bt_paging_an_absent_remote_times_out)
{
    rl_wii_bt *bt = rl_wii_bt_create();
    uint8_t p[260];
    uint8_t connect[16] = {5, 4, 13, 3, 1, 0, 0, 0, 2};
    CHECK(rl_wii_bt_transfer(bt, 0, connect, sizeof connect) == 16);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6 && p[0] == 15 && p[2] == 0);
    /* Connection Complete with Page Timeout (0x04) and no handle in use. */
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 13 && p[0] == 3 && p[2] == 4);
    rl_wii_bt_destroy(bt);
}

TEST(wii_bt_outgoing_link_l2cap_hid_and_flow_control)
{
    rl_wii_bt *bt = rl_wii_bt_create();
    rl_settings_set("wii.p2.remote", "true");
    uint8_t p[260];
    uint8_t connect[16] = {5, 4, 13, 2, 1, 0, 0, 0, 2};
    CHECK(rl_wii_bt_transfer(bt, 0, connect, sizeof connect) == 16);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 6 && p[0] == 15);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 13 && p[0] == 3 && p[3] == 2);
    uint8_t open[] = {2, 32, 12, 0, 8, 0, 1, 0, 2, 77, 4, 0, 19, 0, 0x88, 0};
    CHECK(rl_wii_bt_transfer(bt, 2, open, sizeof open) == 16);
    CHECK(rl_wii_bt_transfer(bt, 0x81, p, sizeof p) == 7 && p[0] == 19 && p[3] == 2);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 20);
    CHECK(!memcmp(p + 8, (uint8_t[]){3, 77, 8, 0, 65, 0, 0x88, 0, 0, 0, 0, 0}, 12));
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) >= 16 && p[8] == 4 && p[12] == 0x88);
    uint8_t status[] = {2, 32, 7, 0, 3, 0, 65, 0, 0xa2, 0x15, 0};
    CHECK(rl_wii_bt_transfer(bt, 2, status, sizeof status) == 11);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 16);
    CHECK(p[6] == 0x88 && p[8] == 0xa1 && p[9] == 0x20);
    CHECK(rl_wii_bt_transfer(bt, 2, status, 10) < 0);
    CHECK(rl_wii_bt_transfer(bt, 0, connect, 4) < 0);
    uint8_t cfg[] = {2, 32, 12, 0, 8, 0, 1, 0, 4, 8, 4, 0, 65, 0, 0, 0};
    uint8_t ok[] = {2, 32, 14, 0, 10, 0, 1, 0, 5, 1, 6, 0, 65, 0, 0, 0, 0, 0};
    CHECK(rl_wii_bt_transfer(bt, 2, cfg, sizeof cfg) == 16);
    CHECK(rl_wii_bt_transfer(bt, 2, ok, sizeof ok) == 18);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 18 && p[8] == 5);
    rl_input_snapshot s = {0};
    s.pads[1].connected = true;
    s.pads[1].buttons = 1u << RL_BTN_SOUTH;
    rl_input_publish(&s);
    rl_wii_bt_tick(bt, 5);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 12 && p[9] == 0x30 && p[11] == 8);

    uint8_t mode[] = {2, 32, 8, 0, 4, 0, 65, 0, 0xa2, 0x12, 4, 0x32};
    CHECK_EQ(rl_wii_bt_transfer(bt, 2, mode, sizeof mode), sizeof mode);
    CHECK(rl_wii_bt_transfer(bt, 0x82, p, sizeof p) == 14 && p[9] == 0x22);
    CHECK(rl_ports_set_script(input_wire_script));
    static const uint8_t expected[][20] = {
        {2, 32, 16, 0, 12, 0, 0x88, 0, 0xa1, 0x32, 0, 0, 128, 128, 128, 128, 154, 3, 255, 255},
        {2, 32, 16, 0, 12, 0, 0x88, 0, 0xa1, 0x32, 0, 2, 255, 128, 128, 128, 154, 3, 255, 255},
        {2, 32, 16, 0, 12, 0, 0x88, 0, 0xa1, 0x32, 0, 0x0a, 1, 128, 128, 128, 154, 3, 255, 255},
        {2, 32, 16, 0, 12, 0, 0x88, 0, 0xa1, 0x32, 0, 0, 128, 128, 128, 128, 154, 3, 255, 255},
    };
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        input_wire_publish(i);
        rl_ports_script_frame(i);
        rl_wii_bt_tick(bt, 10 + 5 * i);
        CHECK_EQ(rl_wii_bt_transfer(bt, 0x82, p, sizeof p), sizeof expected[i]);
        for (unsigned j = 0; j < sizeof expected[i]; ++j)
            CHECK_EQ(p[j], expected[i][j]);
        CHECK_EQ(rl_wii_bt_transfer(bt, 0x82, p, sizeof p), 0);
    }
    status[9] = 0x10;
    status[10] = 1;
    CHECK(rl_wii_bt_transfer(bt, 2, status, sizeof status) == 11);
    CHECK(rl_pad_haptics_get(1, 0).low_amp == 1);
    rl_wii_bt_destroy(bt);
    CHECK(rl_pad_haptics_get(1, 0).low_amp == 0);
    rl_settings_set("wii.p2.remote", "false");
}
