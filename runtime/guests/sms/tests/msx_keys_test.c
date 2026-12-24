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

#include <relift/ports.h>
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
