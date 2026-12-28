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

static void keyboard_joybus(rl_n64 *m, uint8_t command, uint8_t arg, uint8_t send, uint8_t recv, uint8_t b[64])
{
    memset(b, 0, 64);
    b[3] = send;
    b[4] = recv;
    b[5] = command;
    if (send == 2)
        b[6] = arg;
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
    keyboard_joybus(m, 0, 0, 1, 3, b);
    const uint8_t id[] = {0, 2, 0};
    CHECK(!memcmp(b + 6, id, sizeof id));
    snapshot.keys[0] = (UINT64_C(1) << 4) | (UINT64_C(1) << 5);
    keyboard_joybus(m, 0x13, 0, 2, 7, b);
    const uint8_t held[] = {7, 8, 13, 7, 0, 0, 0};
    CHECK(!memcmp(b + 7, held, sizeof held));
    snapshot.keys[0] |= (UINT64_C(1) << 6) | (UINT64_C(1) << 7);
    keyboard_joybus(m, 0x13, 0, 2, 7, b);
    const uint8_t rollover[] = {0, 0, 0, 0, 0, 0, 0x10};
    CHECK(!memcmp(b + 7, rollover, sizeof rollover));
    snapshot.keys[0] = 0;
    keyboard_joybus(m, 0x13, 0, 2, 7, b);
    const uint8_t idle[7] = {0};
    CHECK(!memcmp(b + 7, idle, sizeof idle));
    keyboard_joybus(m, 2, 0, 1, 3, b);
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
    static const uint8_t brake_trigger[] = {109, 118, 128, 118, 109};
    static const uint8_t brake_reply[] = {6, 0x0F, 7, 0x0F, 6};
    for (unsigned i = 0; i < sizeof brake_trigger; ++i) {
        snapshot.pads[0].rt = brake_trigger[i];
        mouse_joybus(m, 1, 4, b);
        CHECK_EQ(b[3], 0x28u);
        CHECK_EQ(b[4], brake_reply[i]);
        CHECK_EQ(b[5] | b[6], 0u);
    }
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

static rl_n64 *keyboard_fixture(rl_input_snapshot *snapshot)
{
    static const uint8_t rom[0x2000];
    rl_n64_declare_settings(NULL);
    if (rl_settings_set("n64.p4.device", "keyboard") != RL_SETTING_OK)
        return NULL;
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    if (m) {
        rl_input_set_source(pads_source, snapshot);
        rl_n64_pad_use_ports(m, true);
    }
    return m;
}

static void keyboard_fixture_destroy(rl_n64 *m)
{
    rl_input_set_source(NULL, NULL);
    rl_n64_destroy(m);
    rl_ports_reset();
    rl_settings_reset();
}

TEST(n64_randnet_keyboard_answers_id_on_port_three)
{
    static const uint8_t rom[0x2000];
    rl_input_snapshot snapshot = {0};
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_setting_enum("n64.p3.device"), 0u);
    CHECK_EQ(rl_setting_enum("n64.p4.device"), 0u);
    CHECK_EQ(rl_settings_set("n64.p1.device", "keyboard"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("n64.p2.device", "keyboard"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("n64.p3.device", "keyboard"), RL_SETTING_OK);
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    rl_input_set_source(pads_source, &snapshot);
    rl_n64_pad_use_ports(m, true);
    uint8_t b[64] = {0, 0, 1, 3, 0, 0, 0, 0, 0xFE};
    b[63] = 1;
    rl_n64_rdram_put(m, 0, b, 64);
    rl_n64_pif_dma_write(m, 0x1FC007C0u, 0);
    rl_n64_pif_dma_read(m, 0x1FC007C0u, 0x1000);
    rl_n64_rdram_get(m, 0x1000, b, 64);
    CHECK_EQ(b[3], 3u);
    CHECK_EQ(b[5], 0u);
    CHECK_EQ(b[6], 2u);
    CHECK_EQ(b[7], 0u);
    CHECK_EQ(rl_settings_set("n64.p4.device", "keyboard"), RL_SETTING_OK);
    rl_n64_pad_refresh(m);
    const uint8_t poll_three[] = {0x13, 5};
    const uint8_t poll_four[] = {0x13, 2};
    CHECK_EQ(rl_n64_pad_comm(m, 2, 2, 7, poll_three, b), 1u);
    CHECK_EQ(rl_n64_pad_comm(m, 3, 2, 7, poll_four, b), 1u);
    CHECK_EQ(m->pif.keyboard_leds[2], 5u);
    CHECK_EQ(m->pif.keyboard_leds[3], 2u);
    CHECK_EQ(rl_settings_set("n64.p3.device", "controller"), RL_SETTING_OK);
    rl_n64_pad_refresh(m);
    CHECK_EQ(m->pif.keyboard_leds[2], 0u);
    CHECK_EQ(m->pif.keyboard_leds[3], 2u);
    keyboard_fixture_destroy(m);
}

static void vru_joybus(rl_n64 *m, const uint8_t *tx, unsigned send, unsigned recv, uint8_t block[64])
{
    memset(block, 0, 64);
    block[3] = (uint8_t)send;
    block[4] = (uint8_t)recv;
    memcpy(block + 5, tx, send);
    block[5 + send + recv] = 0xFE;
    block[63] = 1;
    rl_n64_rdram_put(m, 0, block, 64);
    rl_n64_pif_dma_write(m, 0x1FC007C0u, 0);
    rl_n64_pif_dma_read(m, 0x1FC007C0u, 0x1000);
    rl_n64_rdram_get(m, 0x1000, block, 64);
}

TEST(n64_vru_accepts_documented_init_status_and_dictionary_frames)
{
    static const uint8_t rom[0x2000];
    rl_n64_declare_settings(NULL);
    CHECK_EQ(rl_setting_enum("n64.p4.device"), 0u);
    CHECK_EQ(rl_settings_set("n64.p3.device", "vru"), RL_SETTING_INVALID);
    CHECK_EQ(rl_settings_set("n64.p4.device", "vru"), RL_SETTING_OK);
    rl_n64 *m = rl_n64_create(rom, sizeof rom);
    CHECK(m);
    rl_n64_pad_use_ports(m, true);
    uint8_t b[64];
    const uint8_t id[] = {0}, reset[] = {0xFF};
    vru_joybus(m, id, sizeof id, 3, b);
    CHECK_EQ(b[4], 3u);
    CHECK_EQ(b[6], 0u);
    CHECK_EQ(b[7], 1u);
    vru_joybus(m, reset, sizeof reset, 3, b);
    CHECK_EQ(b[4], 3u);
    CHECK_EQ(b[6], 0u);
    CHECK_EQ(b[7], 1u);
    static const uint8_t init[][3] = {
        {0x0D, 0, 0xF0}, {0x0D, 3, 0x70}, {0x0D, 0, 0x40}, {0x0D, 2, 0xB0}, {0x0D, 0, 0x18},
    };
    for (unsigned i = 0; i < sizeof init / sizeof init[0]; ++i) {
        vru_joybus(m, init[i], sizeof init[i], 1, b);
        CHECK_EQ(b[4], 1u);
        CHECK_EQ(b[8] & 1u, 0u);
    }
    const uint8_t config[] = {0x0C, 0, 0, 0, 0, 1, 0};
    vru_joybus(m, config, sizeof config, 1, b);
    CHECK_EQ(b[4], 1u);
    CHECK_EQ(b[12], 0x97u);
    const uint8_t status[] = {0x0B, 0, 0};
    vru_joybus(m, status, sizeof status, 3, b);
    CHECK_EQ(b[4], 3u);
    CHECK_EQ(b[8], 0u);
    CHECK_EQ(b[9], 0u);
    CHECK_EQ(b[10], 0u);
    const uint8_t dictionary[23] = {0x0A, [13] = 3, [17] = 0xE4, 0x82, 0xAB, 0x82, 0, 0};
    vru_joybus(m, dictionary, sizeof dictionary, 1, b);
    CHECK_EQ(b[4], 1u);
    CHECK_EQ(b[28], 8u);
    const uint8_t mask[23] = {0x0A, [19] = 4, 0, 0x66, 0};
    vru_joybus(m, mask, sizeof mask, 1, b);
    CHECK_EQ(b[4], 1u);
    CHECK_EQ(b[28], 0x31u);
    vru_joybus(m, config, sizeof config - 1, 1, b);
    CHECK_EQ(b[4], 0x81u);
    const uint8_t query[] = {0x09, 0, 0};
    const uint8_t result[37] = {
        0x80, 0, 0x0F, 0, 0, 0, 1, 0, 0xF3, 3, 0x76, 9, 0x60, 4, 0, 0, 0x4B, 3, 3,
        0, 2, 4, 7, 0, 0x79, 4, 4, 0, 0xC9, 4, 0xFF, 0x7F, 0x29, 7, 0x40, 0, 0x98,
    };
    CHECK(rl_n64_vru_supply_result(m, result));
    CHECK(!rl_n64_vru_supply_result(m, result));
    vru_joybus(m, query, sizeof query, 37, b);
    CHECK_EQ(b[4], 37u);
    CHECK(!memcmp(b + 8, result, sizeof result));
    CHECK(!rl_n64_vru_result_unavailable(m));
    vru_joybus(m, query, sizeof query, 37, b);
    CHECK_EQ(b[4], 0xA5u);
    CHECK(rl_n64_vru_result_unavailable(m));
    keyboard_fixture_destroy(m);
}

TEST(n64_randnet_keyboard_latches_poll_led_bits)
{
    rl_input_snapshot snapshot = {0};
    uint8_t b[64];
    rl_n64 *m = keyboard_fixture(&snapshot);
    CHECK(m);
    CHECK_EQ(m->pif.keyboard_leds[3], 0);
    const uint8_t led_writes[] = {4, 2, 1, 0xFF, 0xF8};
    for (unsigned i = 0; i < sizeof led_writes; ++i) {
        keyboard_joybus(m, 0x13, led_writes[i], 2, 7, b);
        CHECK_EQ(b[4], 7);
        CHECK_EQ(m->pif.keyboard_leds[3], led_writes[i] & 7);
        const uint8_t idle[7] = {0};
        CHECK(!memcmp(b + 7, idle, sizeof idle));
    }
    keyboard_joybus(m, 0x13, 7, 2, 7, b);
    keyboard_joybus(m, 0x13, 0, 1, 7, b);
    CHECK_EQ(b[4], 0x87);
    CHECK_EQ(m->pif.keyboard_leds[3], 7);
    keyboard_joybus(m, 0, 0, 1, 3, b);
    CHECK_EQ(m->pif.keyboard_leds[3], 7);
    rl_n64_pad_use_ports(m, false);
    CHECK_EQ(m->pif.keyboard_leds[3], 0);
    keyboard_fixture_destroy(m);
}

TEST(n64_randnet_keyboard_reports_japanese_matrix_positions)
{
    rl_input_snapshot snapshot = {0};
    uint8_t b[64];
    rl_n64 *m = keyboard_fixture(&snapshot);
    CHECK(m);
    static const struct {
        unsigned usage;
        uint8_t x, y;
    } keys[] = {
        {85, 6, 3}, {148, 13, 5}, {136, 16, 6}, {137, 17, 5}, {138, 14, 2}, {139, 16, 2},
    };
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        unsigned usage = keys[i].usage;
        snapshot.keys[usage / 64] = UINT64_C(1) << (usage % 64);
        keyboard_joybus(m, 0x13, 0, 2, 7, b);
        CHECK_EQ(b[7], keys[i].x);
        CHECK_EQ(b[8], keys[i].y);
        const uint8_t unused[5] = {0};
        CHECK(!memcmp(b + 9, unused, sizeof unused));
        snapshot.keys[usage / 64] = 0;
    }
    keyboard_fixture_destroy(m);
}

TEST(n64_randnet_keyboard_home_is_a_status_bit_not_a_matrix_key)
{
    rl_input_snapshot snapshot = {0};
    uint8_t b[64];
    rl_n64 *m = keyboard_fixture(&snapshot);
    CHECK(m);
    snapshot.keys[1] = UINT64_C(1) << (74 - 64);
    keyboard_joybus(m, 0x13, 0, 2, 7, b);
    CHECK_EQ(b[13], 1);
    const uint8_t home[] = {0, 0, 0, 0, 0, 0, 1};
    CHECK(!memcmp(b + 7, home, sizeof home));
    snapshot.keys[0] = 0x70;
    keyboard_joybus(m, 0x13, 0, 2, 7, b);
    const uint8_t three[] = {5, 8, 7, 8, 13, 7, 1};
    CHECK(!memcmp(b + 7, three, sizeof three));
    snapshot.keys[0] = 0xF0;
    keyboard_joybus(m, 0x13, 0, 2, 7, b);
    const uint8_t rollover[] = {0, 0, 0, 0, 0, 0, 0x11};
    CHECK(!memcmp(b + 7, rollover, sizeof rollover));
    snapshot.keys[1] = 0;
    keyboard_joybus(m, 0x13, 0, 2, 7, b);
    CHECK_EQ(b[13], 0x10);
    keyboard_fixture_destroy(m);
}
