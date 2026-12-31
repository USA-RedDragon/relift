#include "runner.h"
#include "run/genesismain.h"
#include <relift/mouse.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <string.h>

static uint8_t pad_id_low(md_io *io, unsigned port, uint64_t now)
{
    md_io_write(io, now, 4 + port, 0x40);
    for (unsigned i = 0; i < 3; ++i) {
        md_io_write(io, now + i * 512u, 1 + port, 0x40);
        md_io_write(io, now + i * 512u + 256u, 1 + port, 0);
    }
    uint8_t low = md_io_read(io, now + 1536u, 1 + port) & 0x0fu;
    md_io_write(io, now + 1792u, 1 + port, 0x40);
    return low;
}

TEST(genesis_on_screen_pad_reaches_player_one)
{
    CHECK(md_declare_pads());
    CHECK(rl_touchpad_current());
    CHECK_EQ(rl_ports_control_count(RL_TOUCHPAD_PORT), 12);
    char *args[] = { "fixture", "--relift-set", "input.touch_pad.show=always" };
    rl_settings_args(3, args);
    rl_touchpad_view(1920, 1080, 2.625f, NULL);
    rl_touchpad_rect rects[16];
    unsigned n = rl_touchpad_placed(rects, 16);
    for (unsigned i = 0; i < n; i++)
        if (rects[i].control && !strcmp(rects[i].control, "z"))
            rl_touchpad_finger(1, RL_TOUCHPAD_DOWN, (rects[i].x0 + rects[i].x1) / 2, (rects[i].y0 + rects[i].y1) / 2);
    CHECK(rl_ports_read(rl_ports_find("p1", "z")) > 0.5f);
    rl_touchpad_reset();
    rl_ports_reset();
    rl_settings_reset();
}

TEST(md_native_pad_mode_held_at_power_on_latches_only_that_pad)
{
    static md_machine m;
    md_accessories accessories = {0};
    md_io_reset(&m.io, 53693175, true, false, true, false);
    CHECK(md_declare_pads());
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p1.device=pad6", "--relift-set", "genesis.p2.device=pad6"};
    rl_settings_args(5, argv);
    md_accessories_attach(&accessories, &m.io);

    rl_input_snapshot input = {0};
    input.pads[0].connected = input.pads[1].connected = true;
    input.pads[0].buttons = 1u << RL_BTN_BACK;
    rl_input_publish(&input);
    md_poll_pads(&m, &accessories, 0);
    uint8_t first[2] = {pad_id_low(&m.io, 0, 0), pad_id_low(&m.io, 1, 0)};

    input.pads[0].buttons = 0;
    input.pads[1].buttons = 1u << RL_BTN_BACK;
    rl_input_publish(&input);
    md_poll_pads(&m, &accessories, 1);
    uint8_t second[2] = {pad_id_low(&m.io, 0, 600000), pad_id_low(&m.io, 1, 600000)};
    rl_input_publish(&(rl_input_snapshot){0});
    md_accessories_free(&accessories, &m.io);

    CHECK_EQ(first[0], 3u);
    CHECK_EQ(first[1], 0u);
    CHECK_EQ(second[0], 3u);
    CHECK_EQ(second[1], 0u);
}

TEST(md_native_ea_tap_routes_four_distinct_host_pads)
{
    static md_machine m;
    md_accessories accessories = {0};
    md_io_reset(&m.io, 53693175, true, false, true, false);
    CHECK(md_declare_pads());
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p1.device=ea-tap", "--relift-set", "bind.p2.up=gamepad2:dpad_right"};
    rl_settings_args(5, argv);
    md_accessories_attach(&accessories, &m.io);

    rl_input_snapshot input = {0};
    const unsigned button[] = {RL_BTN_DPAD_UP, RL_BTN_DPAD_DOWN, RL_BTN_DPAD_LEFT, RL_BTN_DPAD_RIGHT};
    for (unsigned i = 0; i < 4; i++) {
        input.pads[i].connected = true;
        input.pads[i].buttons = 1u << button[i];
    }
    rl_input_publish(&input);
    md_poll_pads(&m, &accessories, 0);
    rl_input_publish(&(rl_input_snapshot){0});

    md_io_write(&m.io, 0, 4, 0x40);
    md_io_write(&m.io, 0, 5, 0x7f);
    md_io_write(&m.io, 0, 1, 0x40);
    const uint8_t expected[] = {0x3e, 0x3d, 0x3b, 0x36};
    for (unsigned i = 0; i < 4; i++) {
        uint64_t t = 1000 + 2000 * i;
        md_io_write(&m.io, t, 2, (uint8_t)(0x0cu | (i << 4)));
        CHECK_EQ(md_io_read(&m.io, t + 1000, 1) & 0x3f, expected[i]);
    }
    md_accessories_free(&accessories, &m.io);
}

static void read_nibbles(md_io *io, unsigned reg, uint64_t t, const uint8_t *packet, unsigned size)
{
    md_io_write(io, t, reg + 3, 0x60);
    md_io_write(io, t, reg, 0x60);
    for (unsigned i = 0; i < size; i++) {
        uint8_t tr = i % 2 ? 0 : 0x20;
        md_io_write(io, t, reg, tr);
        t += 10000;
        CHECK_EQ(md_io_read(io, t, reg) & 31, (tr >> 1) | packet[i]);
    }
    md_io_write(io, t, reg, 0x60);
}

TEST(md_native_mouse_consumes_all_host_motion_once)
{
    static md_machine m;
    md_accessories accessories = {0};
    md_io_reset(&m.io, 53693175, true, false, true, false);
    CHECK(md_declare_pads());
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p1.device=mouse"};
    rl_settings_args(3, argv);
    md_accessories_attach(&accessories, &m.io);

    rl_mouse_hid_request(true);
    rl_input_snapshot report = {0};
    report.pointer.dx = 2;
    report.pointer.dy = -3;
    report.pointer.buttons = 1;
    rl_input_publish(&report);
    report.pointer.dx = 5;
    report.pointer.dy = -6;
    rl_input_publish(&report);
    report.pointer.dx = report.pointer.dy = 0;
    rl_input_publish(&report);

    md_poll_pads(&m, &accessories, 0);
    const uint8_t moved[] = {11, 15, 15, 0, 1, 0, 7, 0, 9};
    read_nibbles(&m.io, 1, 0, moved, sizeof moved);
    md_poll_pads(&m, &accessories, 1);
    const uint8_t held[] = {11, 15, 15, 0, 1, 0, 0, 0, 0};
    read_nibbles(&m.io, 1, 200000, held, sizeof held);
    rl_mouse_hid_request(false);
    rl_input_publish(&(rl_input_snapshot){0});
    md_accessories_free(&accessories, &m.io);
}

TEST(md_native_mouse_keyboard_and_keypad_sample_host_input)
{
    static md_machine m;
    md_accessories accessories = {0};
    md_io_reset(&m.io, 53693175, true, false, true, false);
    CHECK(md_declare_pads());
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p1.device=mouse", "--relift-set", "genesis.p2.device=keyboard",
                    "--relift-set", "genesis.ext.device=keypad"};
    rl_settings_args(7, argv);
    md_accessories_attach(&accessories, &m.io);

    rl_input_snapshot input = {0};
    input.pointer.dx = -17;
    input.pointer.dy = -32;
    input.pointer.buttons = 1;
    input.keys[0] = UINT64_C(1) << 4;
    input.keys[1] = UINT64_C(1) << (0x5a - 64);
    rl_input_publish(&input);
    md_poll_pads(&m, &accessories, 0);

    const uint8_t mouse[] = {11, 15, 15, 1, 1, 14, 15, 2, 0};
    read_nibbles(&m.io, 1, 0, mouse, sizeof mouse);
    const uint8_t key_make[] = {1, 3, 4, 15, 15, 7, 8, 0, 14, 1, 12, 0, 1};
    read_nibbles(&m.io, 2, 0, key_make, sizeof key_make);
    md_io_write(&m.io, 0, 6, 0x60);
    md_io_write(&m.io, 0, 3, 0x60);
    for (unsigned i = 0; i < 20; i++) {
        uint8_t tr = i % 2 ? 0 : 0x20;
        md_io_write(&m.io, 10000 * i, 3, tr);
        CHECK_EQ(md_io_read(&m.io, 10000 * (i + 1), 3) & 15, i == 8 ? 4 : 0);
    }

    rl_input_publish(&(rl_input_snapshot){0});
    md_poll_pads(&m, &accessories, 1);
    const uint8_t mouse_idle[] = {11, 15, 15, 0, 0, 0, 0, 0, 0};
    read_nibbles(&m.io, 1, 250000, mouse_idle, sizeof mouse_idle);
    const uint8_t keypad_make[] = {1, 3, 4, 15, 15, 7, 8, 0, 14, 7, 2, 0, 1};
    read_nibbles(&m.io, 2, 250000, keypad_make, sizeof keypad_make);
    const uint8_t key_break[] = {1, 3, 4, 15, 15, 15, 8, 0, 7, 1, 12, 0, 1};
    read_nibbles(&m.io, 2, 500000, key_break, sizeof key_break);
    md_accessories_free(&accessories, &m.io);
}

TEST(md_native_team_player_samples_pads_and_pointer)
{
    static md_machine m;
    md_accessories accessories = {0};
    md_io_reset(&m.io, 53693175, true, false, true, false);
    CHECK(md_declare_pads());
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p1.device=sega-tap",
                    "--relift-set", "genesis.p1.slot1=pad3", "--relift-set", "genesis.p1.slot3=mouse",
                    "--relift-set", "genesis.p1.slot4=none"};
    rl_settings_args(9, argv);
    md_accessories_attach(&accessories, &m.io);
    rl_input_snapshot input = {0};
    input.pads[0].connected = input.pads[2].connected = true;
    input.pads[0].buttons = 1u << RL_BTN_DPAD_UP | 1u << RL_BTN_SOUTH;
    input.pads[2].buttons = 1u << RL_BTN_START | 1u << RL_BTN_LEFT_SHOULDER;
    input.pointer.dx = -1;
    input.pointer.dy = -3;
    input.pointer.buttons = 1;
    rl_input_publish(&input);
    md_poll_pads(&m, &accessories, 0);
    rl_input_publish(&(rl_input_snapshot){0});
    const uint8_t packet[] = {15, 0, 0, 0, 1, 2, 15, 14, 14, 15, 7, 11, 1, 1, 15, 15, 0, 3};
    read_nibbles(&m.io, 1, 0, packet, sizeof packet);
    md_accessories_free(&accessories, &m.io);
}

TEST(md_native_saturn_keyboard_reports_the_documented_us_scan_codes)
{
    static md_machine m;
    md_accessories accessories = {0};
    md_io_reset(&m.io, 53693175, true, false, true, false);
    CHECK(md_declare_pads());
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p2.device=keyboard"};
    rl_settings_args(3, argv);
    md_accessories_attach(&accessories, &m.io);

    static const struct { uint8_t code, hid; } keys[] = {
        {0x01, 0x42}, {0x03, 0x3e}, {0x04, 0x3c}, {0x05, 0x3a}, {0x06, 0x3b}, {0x07, 0x45},
        {0x09, 0x43}, {0x0a, 0x41}, {0x0b, 0x3f}, {0x0c, 0x3d}, {0x0d, 0x2b}, {0x0e, 0x35},
        {0x11, 0xe2}, {0x12, 0xe1}, {0x14, 0xe0}, {0x15, 0x14}, {0x16, 0x1e}, {0x17, 0xe6},
        {0x18, 0xe4}, {0x19, 0x58}, {0x1a, 0x1d}, {0x1b, 0x16}, {0x1c, 0x04}, {0x1d, 0x1a},
        {0x1e, 0x1f}, {0x1f, 0xe3}, {0x21, 0x06}, {0x22, 0x1b}, {0x23, 0x07}, {0x24, 0x08},
        {0x25, 0x21}, {0x26, 0x20}, {0x27, 0xe7}, {0x29, 0x2c}, {0x2a, 0x19}, {0x2b, 0x09},
        {0x2c, 0x17}, {0x2d, 0x15}, {0x2e, 0x22}, {0x2f, 0x65}, {0x31, 0x11}, {0x32, 0x05},
        {0x33, 0x0b}, {0x34, 0x0a}, {0x35, 0x1c}, {0x36, 0x23}, {0x3a, 0x10}, {0x3b, 0x0d},
        {0x3c, 0x18}, {0x3d, 0x24}, {0x3e, 0x25}, {0x41, 0x36}, {0x42, 0x0e}, {0x43, 0x0c},
        {0x44, 0x12}, {0x45, 0x27}, {0x46, 0x26}, {0x49, 0x37}, {0x4a, 0x38}, {0x4b, 0x0f},
        {0x4c, 0x33}, {0x4d, 0x13}, {0x4e, 0x2d}, {0x52, 0x34}, {0x54, 0x2f}, {0x55, 0x2e},
        {0x58, 0x39}, {0x59, 0xe5}, {0x5a, 0x28}, {0x5b, 0x30}, {0x5d, 0x31}, {0x66, 0x2a},
        {0x69, 0x59}, {0x6b, 0x5c}, {0x6c, 0x5f}, {0x70, 0x62}, {0x71, 0x63}, {0x72, 0x5a},
        {0x73, 0x5d}, {0x74, 0x5e}, {0x75, 0x60}, {0x76, 0x29}, {0x77, 0x53}, {0x78, 0x44},
        {0x79, 0x57}, {0x7a, 0x5b}, {0x7b, 0x56}, {0x7c, 0x55}, {0x7d, 0x61}, {0x7e, 0x47},
        {0x80, 0x54}, {0x81, 0x49}, {0x82, 0x48}, {0x83, 0x40}, {0x84, 0x46}, {0x85, 0x4c},
        {0x86, 0x50}, {0x87, 0x4a}, {0x88, 0x4d}, {0x89, 0x52}, {0x8a, 0x51}, {0x8b, 0x4b},
        {0x8c, 0x4e}, {0x8d, 0x4f},
    };
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        rl_input_snapshot input = {0};
        unsigned hid = keys[i].hid;
        uint8_t packet[] = {1, 3, 4, 15, 15, 15, 8, 0, 14, (uint8_t)(keys[i].code >> 4), (uint8_t)(keys[i].code & 15), 0, 1};
        static const struct { uint8_t code, index, nibble; } compat[] = {
            {0x15, 6, 0}, {0x1a, 4, 11}, {0x1b, 5, 13}, {0x1c, 5, 7}, {0x21, 4, 13}, {0x22, 4, 14},
            {0x23, 5, 14}, {0x24, 5, 11}, {0x76, 4, 7}, {0x86, 3, 11}, {0x89, 3, 14}, {0x8a, 3, 13}, {0x8d, 3, 7},
        };
        for (unsigned j = 0; j < sizeof compat / sizeof compat[0]; j++)
            if (compat[j].code == keys[i].code)
                packet[compat[j].index] = compat[j].nibble;
        input.keys[hid / 64] = UINT64_C(1) << (hid % 64);
        rl_input_publish(&input);
        md_poll_pads(&m, &accessories, (uint64_t)i * 2);
        read_nibbles(&m.io, 2, 260000 * i, packet, sizeof packet);
        rl_input_publish(&(rl_input_snapshot){0});
        md_poll_pads(&m, &accessories, (uint64_t)i * 2 + 1);
        packet[8] = 7;
        for (unsigned j = 3; j < 7; j++)
            packet[j] = j == 6 ? 8 : 15;
        read_nibbles(&m.io, 2, 260000 * i + 130000, packet, sizeof packet);
    }
    md_accessories_free(&accessories, &m.io);
}

static uint8_t keypad_read(md_io *io, unsigned port, uint64_t *now, uint8_t lines)
{
    md_io_write(io, *now, port + 1, lines);
    *now += 112;
    return md_io_read(io, *now, port + 1) & 15u;
}

TEST(md_native_megaanser_reads_each_key_on_its_traced_matrix_pin)
{
    static md_machine m;
    md_accessories accessories = {0};
    md_io_reset(&m.io, 53693175, true, false, true, false);
    CHECK(md_declare_pads());
    CHECK(md_accessories_declare());
    char *argv[] = {"fixture", "--relift-set", "genesis.p1.device=keypad",
                    "--relift-set", "genesis.p2.device=keypad"};
    rl_settings_args(5, argv);
    md_accessories_attach(&accessories, &m.io);

    static const struct { unsigned hid, read, pin; } keys[] = {
        {0x29, 2, 3}, {0x2a, 2, 4}, {0x3e, 6, 2}, {0x4b, 6, 4},
        {0x45, 8, 1}, {0x3f, 8, 3}, {0x58, 8, 4},
        {0x62, 9, 1}, {0x59, 9, 2}, {0x5a, 9, 3}, {0x5b, 9, 4},
        {0x5c, 10, 1}, {0x5d, 10, 2}, {0x5e, 10, 3}, {0x5f, 10, 4},
        {0x60, 11, 1}, {0x61, 11, 2}, {0x57, 12, 4}, {0x55, 13, 1},
        {0x4e, 13, 4}, {0x4f, 15, 2}, {0x52, 15, 3}, {0x50, 19, 1}, {0x51, 20, 2},
    };
    uint64_t clock = 0;
    unsigned frame = 0;
    for (unsigned port = 0; port < 2; ++port) {
        md_io_write(&m.io, clock, port + 4, 0x60);
        for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; ++k) {
            for (unsigned phase = 0; phase < 2; ++phase) {
                rl_input_snapshot input = {0};
                const unsigned hid = keys[k].hid;
                if (phase == 0)
                    input.keys[hid / 64] |= UINT64_C(1) << (hid % 64);
                rl_input_publish(&input);
                md_poll_pads(&m, &accessories, frame++);
                CHECK_EQ(keypad_read(&m.io, port, &clock, 0x60), 0);
                for (unsigned read = 1; read <= 22; ++read) {
                    unsigned matrix_read = (read - 1) % 20 + 1;
                    uint8_t expected = phase == 0 && matrix_read == keys[k].read
                                     ? (uint8_t)(1u << (keys[k].pin - 1)) : 0;
                    uint8_t lines = read & 1u ? 0x20 : 0;
                    CHECK_EQ(keypad_read(&m.io, port, &clock, lines), expected);
                    CHECK_EQ(keypad_read(&m.io, port, &clock, lines), expected);
                }
            }
        }
    }
    rl_input_snapshot cancel = {.keys = {UINT64_C(1) << 0x29}};
    rl_input_publish(&cancel);
    md_poll_pads(&m, &accessories, frame++);
    CHECK_EQ(keypad_read(&m.io, 1, &clock, 0x40), 4);
    CHECK_EQ(keypad_read(&m.io, 1, &clock, 0x60), 0);
    rl_input_publish(&(rl_input_snapshot){0});
    md_accessories_free(&accessories, &m.io);
}
