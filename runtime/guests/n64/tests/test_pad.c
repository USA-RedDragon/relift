#include "runner.h"

#include "n64_int.h"

#include <relift/input.h>
#include <relift/menu.h>
#include <relift/mouse.h>
#include <relift/ports.h>
#include <relift/settings.h>

#include <string.h>

static void pads_source(void *user, rl_input_snapshot *snapshot)
{
    *snapshot = *(const rl_input_snapshot *)user;
}

TEST(n64_auxiliary_joybus_ports_follow_distinct_bound_devices)
{
    uint8_t rom[0x2000] = {0};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    rl_input_snapshot snapshot = {0};
    snapshot.pads[1].connected = true;
    snapshot.pads[2].connected = true;
    snapshot.pads[3].connected = true;
    snapshot.pads[1].lx = 32767;
    snapshot.pads[2].ly = -32767;
    snapshot.pads[3].lx = -32767;
    rl_input_set_source(pads_source, &snapshot);
    rl_ports_reset();
    CHECK(rl_ports_declare(rl_n64_ports, rl_n64_ports_count));
    rl_n64_pad_use_ports(m, true);
    rl_ports_bind_defaults();
    uint8_t b[64] = {0};
    for (unsigned port = 0; port < 4; ++port) {
        b[7 * port + 0] = 1;
        b[7 * port + 1] = 4;
        b[7 * port + 2] = 1;
        b[7 * port + 5] = 0xFF;
        b[7 * port + 6] = 0xFF;
    }
    b[28] = 0xFE;
    b[63] = 1;
    rl_n64_rdram_put(m, 0, b, 64);
    rl_n64_pif_dma_write(m, 0x1FC007C0u, 0);
    rl_n64_pif_dma_read(m, 0x1FC007C0u, 0x1000);
    rl_n64_rdram_get(m, 0x1000, b, 64);
    CHECK_EQ(b[8], 4);
    CHECK_EQ(b[12], 85);
    CHECK_EQ(b[19], 0);
    CHECK_EQ(b[20], (uint8_t)-85);
    CHECK_EQ(b[26], (uint8_t)-85);
    snapshot.pads[2].connected = false;
    rl_n64_pif_dma_read(m, 0x1FC007C0u, 0x1000);
    rl_n64_rdram_get(m, 0x1000, b, 64);
    CHECK_EQ(b[8], 4);
    CHECK_EQ(b[15], 0x84);
    CHECK_EQ(b[22], 4);
    rl_input_set_source(NULL, NULL);
    rl_ports_reset();
    rl_n64_destroy(m);
}

TEST(n64_runtime_only_pad_bindings_do_not_add_controls_rows)
{
    uint8_t rom[0x2000] = {0};
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    rl_menu_reset();
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(rl_n64_ports, rl_n64_ports_count));
    rl_menu_view(1920, 1080, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Controls"));
    char before_title[192], after_title[192];
    char before[64][128] = {0}, after[64][128] = {0};
    uint32_t n_before = rl_menu_test_rows(before_title, sizeof before_title, before, 64);
    rl_n64_pad_use_ports(m, true);
    bool has_bindings = rl_settings_def("bind.n64_p2.a") && rl_settings_def("bind.n64_p3.a") &&
                        rl_settings_def("bind.n64_p4.a");
    uint32_t n_after = rl_menu_test_rows(after_title, sizeof after_title, after, 64);
    rl_menu_reset();
    rl_ports_reset();
    rl_settings_reset();
    rl_n64_destroy(m);
    CHECK(has_bindings);
    CHECK(n_before >= 16u && n_before < 64u);
    CHECK_EQ(n_after, n_before);
    CHECK(!strcmp(before_title, after_title));
    CHECK(!memcmp(before, after, sizeof before));
}

static void mouse_joybus(rl_n64 *m, uint8_t cmd, unsigned recv, uint8_t b[64])
{
    memset(b, 0, 64);
    b[0] = 1;
    b[1] = (uint8_t)recv;
    b[2] = cmd;
    b[3 + recv] = 0xFE;
    b[63] = 1;
    rl_n64_rdram_put(m, 0, b, 64);
    rl_n64_pif_dma_write(m, 0x1FC007C0u, 0);
    rl_n64_pif_dma_read(m, 0x1FC007C0u, 0x1000);
    rl_n64_rdram_get(m, 0x1000, b, 64);
}

TEST(n64_mouse_joybus_reports_buttons_and_consumes_relative_motion)
{
    uint8_t rom[0x2000] = {0}, b[64];
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_settings_set("n64.p1.device", "mouse"), RL_SETTING_OK);
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    rl_ports_reset();
    CHECK(rl_ports_declare(rl_n64_ports, rl_n64_ports_count));
    rl_n64_pad_use_ports(m, true);
    mouse_joybus(m, 0, 3, b);
    CHECK_EQ(b[3], 0x02);
    CHECK_EQ(b[4], 0x00);
    CHECK_EQ(b[5], 0x02);
    CHECK(rl_mouse_hid_requested(NULL));
    rl_mouse_set_captured(true);
    rl_input_snapshot snapshot = {.pointer = {.dx = 300, .dy = 9, .buttons = 1u << RL_PTR_RIGHT}};
    rl_input_publish(&snapshot);
    mouse_joybus(m, 0, 3, b);
    mouse_joybus(m, 1, 4, b);
    CHECK_EQ(b[3], 0x40);
    CHECK_EQ(b[4], 0);
    CHECK_EQ(b[5], 127);
    CHECK_EQ(b[6], (uint8_t)-9);
    mouse_joybus(m, 1, 4, b);
    CHECK_EQ(b[3], 0x40);
    CHECK_EQ(b[5], 0);
    CHECK_EQ(b[6], 0);
    mouse_joybus(m, 2, 4, b);
    CHECK_EQ(b[1], 0x84);
    rl_n64_destroy(m);
    CHECK(!rl_mouse_hid_requested(NULL));
    rl_mouse_set_captured(false);
    rl_input_snapshot blank = {0};
    rl_input_publish(&blank);
    rl_ports_reset();
    CHECK_EQ(rl_settings_set("n64.p1.device", "controller"), RL_SETTING_OK);
}

TEST(n64_startup_binding_override_reaches_auxiliary_joybus_port)
{
    static char *argv[] = {"relift-n64-binding-test", "--relift-settings=relift-n64-test-no-settings.toml",
                           "--relift-set=bind.n64_p2.a=gamepad2:north"};
    rl_ports_reset();
    rl_settings_reset();
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_settings_args(sizeof argv / sizeof argv[0], argv), 1);
    uint8_t rom[0x2000] = {0}, b[64] = {0, 1, 4, 1};
    b[8] = 0xFE;
    b[63] = 1;
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    rl_input_snapshot snapshot = {0};
    snapshot.pads[1].connected = true;
    snapshot.pads[1].buttons = 1u << RL_BTN_NORTH;
    rl_input_set_source(pads_source, &snapshot);
    rl_n64_pad_use_ports(m, true);
    rl_n64_rdram_put(m, 0, b, 64);
    rl_n64_pif_dma_write(m, 0x1FC007C0u, 0);
    rl_n64_pif_dma_read(m, 0x1FC007C0u, 0x1000);
    rl_n64_rdram_get(m, 0x1000, b, 64);
    CHECK_EQ(b[2], 4);
    CHECK_EQ(b[4], 0x80);
    rl_input_set_source(NULL, NULL);
    rl_n64_destroy(m);
    rl_ports_reset();
    rl_settings_reset();
}

static void keyboard_joybus(rl_n64 *m, uint8_t command, uint8_t send, uint8_t recv, uint8_t b[64])
{
    memset(b, 0, 64);
    b[3] = send;
    b[4] = recv;
    b[5] = command;
    b[5u + send + recv] = 0xFE;
    b[63] = 1;
    rl_n64_rdram_put(m, 0, b, 64);
    rl_n64_pif_dma_write(m, 0x1FC007C0u, 0);
    rl_n64_pif_dma_read(m, 0x1FC007C0u, 0x1000);
    rl_n64_rdram_get(m, 0x1000, b, 64);
}

TEST(n64_randnet_keyboard_reports_matrix_positions_and_rollover)
{
    uint8_t rom[0x2000] = {0}, b[64];
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_settings_set("n64.p4.device", "keyboard"), RL_SETTING_OK);
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    rl_input_snapshot snapshot = {0};
    rl_input_set_source(pads_source, &snapshot);
    rl_n64_pad_use_ports(m, true);
    keyboard_joybus(m, 0, 1, 3, b);
    const uint8_t id[] = {0, 2, 0};
    CHECK(!memcmp(b + 6, id, sizeof id));
    snapshot.keys[0] = (UINT64_C(1) << 4) | (UINT64_C(1) << 5);
    keyboard_joybus(m, 0x13, 2, 7, b);
    const uint8_t held[] = {7, 8, 13, 7, 0, 0, 0};
    CHECK(!memcmp(b + 7, held, sizeof held));
    snapshot.keys[0] |= (UINT64_C(1) << 6) | (UINT64_C(1) << 7);
    keyboard_joybus(m, 0x13, 2, 7, b);
    const uint8_t rollover[] = {0, 0, 0, 0, 0, 0, 0x10};
    CHECK(!memcmp(b + 7, rollover, sizeof rollover));
    snapshot.keys[0] = 0;
    keyboard_joybus(m, 0x13, 2, 7, b);
    const uint8_t idle[7] = {0};
    CHECK(!memcmp(b + 7, idle, sizeof idle));
    keyboard_joybus(m, 2, 1, 3, b);
    CHECK_EQ(b[4], 0x83);
    rl_input_set_source(NULL, NULL);
    rl_n64_destroy(m);
    rl_ports_reset();
    rl_settings_reset();
}

TEST(n64_train_controller_encodes_levers_and_buttons_without_stick_data)
{
    uint8_t rom[0x2000] = {0}, b[64];
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_settings_set("n64.p1.device", "train"), RL_SETTING_OK);
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    rl_input_snapshot snapshot = {0};
    snapshot.pads[0].connected = true;
    rl_input_set_source(pads_source, &snapshot);
    rl_n64_pad_use_ports(m, true);
    mouse_joybus(m, 0, 3, b);
    const uint8_t id[] = {5, 0, 2};
    CHECK(!memcmp(b + 3, id, sizeof id));
    mouse_joybus(m, 1, 4, b);
    const uint8_t neutral[] = {0x28, 0, 0, 0};
    CHECK(!memcmp(b + 3, neutral, sizeof neutral));
    snapshot.pads[0].lt = 153;
    snapshot.pads[0].rt = 109;
    snapshot.pads[0].buttons = (1u << RL_BTN_SOUTH) | (1u << RL_BTN_START) | (1u << RL_BTN_BACK);
    mouse_joybus(m, 1, 4, b);
    const uint8_t drive[] = {0x59, 0x16, 0, 0};
    CHECK(!memcmp(b + 3, drive, sizeof drive));
    snapshot.pads[0].lt = snapshot.pads[0].rt = 255;
    snapshot.pads[0].buttons = 0;
    mouse_joybus(m, 1, 4, b);
    const uint8_t limit[] = {0x01, 0x0E, 0, 0};
    CHECK(!memcmp(b + 3, limit, sizeof limit));
    mouse_joybus(m, 2, 4, b);
    CHECK_EQ(b[1], 0x84);
    rl_input_set_source(NULL, NULL);
    rl_n64_destroy(m);
    rl_ports_reset();
    rl_settings_reset();
}
