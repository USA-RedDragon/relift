/**
 * @file msx_keys_test.c
 * @brief The MSX1 window controls: the msx1 port set declares the two joysticks and the 88 keys of the matrix in
 * matrix order, a host key (its control) lands on its matrix row and column and reads through the PPI, the oracle's
 * key names find the same positions, and the joystick bits map to p1 and p2.
 */
#include "runner.h"
#include "msxkeys.h"
#include "sms.h"
#include "smsmain.h"

#include <relift/input.h>
#include <relift/menu.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <string.h>

extern const rl_port_decl rl_msx1_ports[];
extern const uint32_t rl_msx1_ports_count;
extern const rl_port_decl rl_sms_ports[];

static sms m;
static uint8_t rom[0x4000];
static uint8_t bios[0x8000];

static void boot(void)
{
    sms_config cfg = {.system = SMS_SYSTEM_MSX1, .region = SMS_REGION_NTSC_J, .mapper = SMS_MAPPER_SEGA, .bios = bios,
                      .bios_len = sizeof bios};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, sizeof rom), 0);
}

static const rl_port_decl *port(const char *id)
{
    for (uint32_t i = 0; i < rl_msx1_ports_count; i++)
        if (!strcmp(rl_msx1_ports[i].id, id))
            return &rl_msx1_ports[i];
    return NULL;
}

TEST(game_gear_on_screen_pad_reaches_player_one)
{
    sms_declare_controls(SMS_SYSTEM_GG);
    CHECK(rl_touchpad_current());
    CHECK_EQ(rl_ports_control_count(RL_TOUCHPAD_PORT), 7);
    char *args[] = { "fixture", "--relift-set", "input.touch_pad.show=always" };
    rl_settings_args(3, args);
    rl_touchpad_view(1920, 1080, 2.625f, NULL);
    rl_touchpad_rect rects[16];
    unsigned n = rl_touchpad_placed(rects, 16);
    for (unsigned i = 0; i < n; i++)
        if (rects[i].control && !strcmp(rects[i].control, "2"))
            rl_touchpad_finger(1, RL_TOUCHPAD_DOWN, (rects[i].x0 + rects[i].x1) / 2, (rects[i].y0 + rects[i].y1) / 2);
    CHECK(rl_ports_read(rl_ports_find("p1", "2")) > 0.5f);
    rl_touchpad_reset();
    rl_ports_reset();
    rl_settings_reset();
}

TEST(msx1_declares_two_joysticks_and_the_keyboard)
{
    CHECK_EQ(rl_msx1_ports_count, 3);
    const rl_port_decl *p1 = port("p1"), *p2 = port("p2"), *kb = port("keyboard");
    CHECK(p1 && p2 && kb);
    CHECK_EQ(p1->count, 6);
    CHECK_EQ(p2->count, 6);
    CHECK_EQ(kb->count, SMS_MSX_KEY_COUNT);
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
        CHECK(!strcmp(kb->controls[i].id, sms_msx_key_id(i)));
}

TEST(msx_every_host_key_lands_on_its_matrix_position_and_reads_through_the_ppi)
{
    boot();
    sms_out(&m, 0xAB, 0x82, 0);
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++) {
        uint8_t rows[SMS_PPI_ROWS] = {0};
        sms_msx_key_press(rows, i);
        sms_msx_keys(&m, rows);
        for (unsigned r = 0; r < SMS_PPI_ROWS; r++) {
            sms_out(&m, 0xAA, (uint8_t)(0x50u | r), 0);
            uint8_t want = r == i / 8u ? (uint8_t)~(1u << (i % 8u)) : 0xFFu;
            CHECK_EQ(sms_in(&m, 0xA9, 0), want);
        }
    }
}

TEST(msx_matrix_names_match_the_international_layout)
{
    static const struct {
        const char *id;
        unsigned row, column;
    } at[] = {
        {"0", 0, 0},     {"7", 0, 7},      {"8", 1, 0},      {"semicolon", 1, 7}, {"a", 2, 6},     {"b", 2, 7},
        {"c", 3, 0},     {"j", 3, 7},      {"k", 4, 0},      {"r", 4, 7},         {"s", 5, 0},     {"z", 5, 7},
        {"shift", 6, 0}, {"ctrl", 6, 1},   {"graph", 6, 2},  {"caps", 6, 3},      {"code", 6, 4},  {"f1", 6, 5},
        {"f3", 6, 7},    {"f4", 7, 0},     {"f5", 7, 1},     {"esc", 7, 2},       {"tab", 7, 3},   {"stop", 7, 4},
        {"bs", 7, 5},    {"select", 7, 6}, {"return", 7, 7}, {"space", 8, 0},     {"home", 8, 1},  {"ins", 8, 2},
        {"del", 8, 3},   {"left", 8, 4},   {"up", 8, 5},     {"down", 8, 6},      {"right", 8, 7}, {"kp_multiply", 9, 0},
        {"kp_4", 9, 7},  {"kp_5", 10, 0},  {"kp_period", 10, 7},
    };
    for (unsigned k = 0; k < sizeof at / sizeof at[0]; k++) {
        unsigned found = SMS_MSX_KEY_COUNT;
        for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
            if (!strcmp(sms_msx_key_id(i), at[k].id))
                found = i;
        CHECK(found < SMS_MSX_KEY_COUNT);
        CHECK_EQ(found, at[k].row * 8u + at[k].column);
    }
}

TEST(msx_oracle_key_names_find_the_same_keys)
{
    CHECK_EQ(sms_msx_key_find("a"), 22);
    CHECK_EQ(sms_msx_key_find("SPACE"), 64);
    CHECK_EQ(sms_msx_key_find("return"), 63);
    CHECK_EQ(sms_msx_key_find("kana"), 52);
    CHECK_EQ(sms_msx_key_find("code"), 52);
    CHECK_EQ(sms_msx_key_find("kp5"), 80);
    CHECK_EQ(sms_msx_key_find("esc"), 58);
    CHECK_EQ(sms_msx_key_find("nokey"), -1);
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++) {
        int back = sms_msx_key_find(sms_msx_key_oracle(i));
        CHECK(back == (int)i || (i == 52 && back == 52));
    }
    CHECK(sms_msx_key_id(SMS_MSX_KEY_COUNT) == NULL);
}

TEST(msx_joystick_bits_map_to_p1_and_p2_controls)
{
    static const char *const stick[6] = {"up", "down", "left", "right", "a", "b"};
    for (unsigned bit = 0; bit < SMS_PAD_CONTROLS; bit++) {
        const char *name = sms_pad_control(SMS_SYSTEM_MSX1, "pause", bit);
        bool joystick = bit < 6 || (bit >= 8 && bit < 14);
        CHECK((name != NULL) == joystick);
        if (!name)
            continue;
        const char *want = stick[bit & 7u];
        CHECK(!strcmp(name, want));
        CHECK(!strcmp(sms_pad_port(SMS_SYSTEM_MSX1, bit), bit < 8 ? "p1" : "p2"));
    }
    CHECK(!strcmp(sms_pad_port(SMS_SYSTEM_MS, 3), "p1"));
    CHECK(!strcmp(sms_pad_port(SMS_SYSTEM_CV, 15), "p1"));
}

TEST(msx_pad_mask_reads_through_the_ay_joystick_ports)
{
    boot();
    sms_out(&m, 0xA0, 15, 0);
    sms_out(&m, 0xA1, 0x0F, 0);
    sms_out(&m, 0xA0, 14, 0);
    m.buttons = SMS_BUTTON_UP | SMS_MSX_TRIGGER_B;
    CHECK_EQ(sms_in(&m, 0xA2, 0) & 0x3Fu, 0x1Eu);
    sms_out(&m, 0xA0, 15, 0);
    sms_out(&m, 0xA1, 0x4F, 0);
    sms_out(&m, 0xA0, 14, 0);
    m.buttons = (SMS_BUTTON_LEFT | SMS_MSX_TRIGGER_A) << SMS_MSX_PORT2_SHIFT;
    CHECK_EQ(sms_in(&m, 0xA2, 0) & 0x3Fu, 0x2Bu);
}

static void host_rows(unsigned usage, uint8_t rows[SMS_PPI_ROWS])
{
    rl_input_snapshot s;
    memset(&s, 0, sizeof s);
    s.keys[usage / 64u] |= 1ull << (usage % 64u);
    memset(rows, 0, SMS_PPI_ROWS);
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++) {
        rl_control_ref r = rl_ports_find("keyboard", sms_msx_key_id(i));
        if (r != RL_PORT_NONE && rl_ports_eval(r, &s) >= 0.5f)
            sms_msx_key_press(rows, i);
    }
}

TEST(msx_host_keys_reach_the_msx_key_with_the_same_label)
{
    static const struct {
        unsigned usage;
        const char *id;
    } map[] = {
        {58, "f1"},     {59, "f2"},     {60, "f3"},      {61, "f4"},  {62, "f5"},   {74, "home"},
        {73, "ins"},    {76, "delete"}, {42, "bs"},      {43, "tab"}, {41, "esc"},  {40, "return"},
        {80, "left"},   {82, "up"},     {81, "down"},    {79, "right"}, {57, "caps"}, {44, "space"},
        {72, "stop"},   {77, "select"}, {225, "shift"}, {224, "ctrl"},
    };
    rl_ports_reset();
    sms_declare_controls(SMS_SYSTEM_MSX1);
    for (unsigned k = 0; k < sizeof map / sizeof map[0]; k++) {
        const char *id = strcmp(map[k].id, "delete") ? map[k].id : "del";
        int want = -1;
        for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
            if (!strcmp(sms_msx_key_id(i), id))
                want = (int)i;
        CHECK(want >= 0);
        uint8_t rows[SMS_PPI_ROWS], expect[SMS_PPI_ROWS] = {0};
        host_rows(map[k].usage, rows);
        sms_msx_key_press(expect, (unsigned)want);
        if (memcmp(rows, expect, sizeof rows))
            fprintf(stderr, "host usage %u does not reach only MSX %s\n", map[k].usage, id);
        CHECK(!memcmp(rows, expect, sizeof rows));
    }
    uint8_t rows[SMS_PPI_ROWS];
    host_rows(58, rows);
    CHECK_EQ(rows[6], 1u << 5);
    host_rows(63, rows);
    for (unsigned r = 0; r < SMS_PPI_ROWS; r++)
        CHECK_EQ(rows[r], 0);
    host_rows(69, rows);
    for (unsigned r = 0; r < SMS_PPI_ROWS; r++)
        CHECK_EQ(rows[r], 0);
    rl_ports_reset();
}

TEST(msx_menu_opens_with_f12_and_the_pad_button_not_f1_or_home)
{
    rl_settings_reset();
    rl_ports_reset();
    sms_declare_controls(SMS_SYSTEM_MSX1);
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F1, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F1, true));
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F12, false));
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F12, true));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_INSERT, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_ESCAPE, false));
    CHECK(rl_menu_opens_with(RL_MENU_PAD_HOME, false));
    CHECK_EQ(rl_settings_set("menu.shortcut", "f1"), RL_SETTING_OK);
    CHECK(rl_menu_opens_with(RL_MENU_KEY_F1, false));
    CHECK(!rl_menu_opens_with(RL_MENU_KEY_F12, false));
    rl_settings_reset();
    rl_ports_reset();
}

TEST(sms_cv_sg_and_gg_keep_f1_as_the_menu_key)
{
    static const sms_system systems[] = {SMS_SYSTEM_MS, SMS_SYSTEM_GG, SMS_SYSTEM_SG, SMS_SYSTEM_CV};
    for (unsigned i = 0; i < sizeof systems / sizeof systems[0]; i++) {
        rl_settings_reset();
        rl_ports_reset();
        sms_declare_controls(SMS_SYSTEM_MSX1);
        rl_ports_reset();
        sms_declare_controls(systems[i]);
        CHECK(rl_menu_opens_with(RL_MENU_KEY_F1, false));
        CHECK(!rl_menu_opens_with(RL_MENU_KEY_F12, false));
        CHECK(!rl_menu_opens_with(RL_MENU_KEY_INSERT, false));
        CHECK(rl_menu_opens_with(RL_MENU_PAD_HOME, false));
    }
    rl_settings_reset();
    rl_ports_reset();
}
