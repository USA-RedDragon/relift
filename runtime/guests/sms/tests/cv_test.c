/**
 * @file cv_test.c
 * @brief The ColecoVision machine: the BIOS, open bus, RAM mirroring, the
 * plain and MegaCart boards, both controller modes, the VDP's frame
 * interrupt on the NMI edge, and that SMS inputs leave the NMI alone.
 */
#include "runner.h"
#include "sms.h"
#include "smsmain.h"

#include <relift/ports.h>
#include <string.h>

extern const rl_port_decl rl_cv_ports[];
extern const uint32_t rl_cv_ports_count;
extern const rl_port_decl rl_sms_ports[];
extern const rl_port_decl rl_sg1000_ports[];
extern const uint32_t rl_sg1000_ports_count;

static sms m;
static uint8_t rom[0x20000];
static uint8_t bios[0x2000];

static void cv_boot(sms_mapper mapper, size_t len)
{
    for (size_t i = 0; i < sizeof bios; i++)
        bios[i] = (uint8_t)(0xB0u ^ (i >> 8));
    for (size_t b = 0; b < len / 0x4000; b++)
        for (size_t o = 0; o < 0x4000; o++)
            rom[b * 0x4000 + o] = (uint8_t)(b | (o & 0xF0));
    sms_config cfg = {.system = SMS_SYSTEM_CV, .region = SMS_REGION_NTSC_U, .mapper = mapper,
                      .bios = bios, .bios_len = sizeof bios};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, len), 0);
}

static uint8_t at(unsigned bank, unsigned o) { return (uint8_t)(bank | (o & 0xF0u)); }

TEST(cv_maps_the_bios_open_bus_and_mirrored_ram)
{
    cv_boot(SMS_MAPPER_SEGA, 0x8000);
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0xB0);
    CHECK_EQ(sms_read(&m, 0x1FFF, 0), (uint8_t)(0xB0 ^ 0x1F));
    sms_write(&m, 0x0010, 0x12, 0);
    CHECK_EQ(sms_read(&m, 0x0010, 0), 0xB0);
    CHECK_EQ(sms_read(&m, 0x2000, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0x5FFF, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0x6000, 0), 0x00);
    sms_write(&m, 0x6005, 0x5A, 0);
    CHECK_EQ(sms_read(&m, 0x6405, 0), 0x5A);
    CHECK_EQ(sms_read(&m, 0x7C05, 0), 0x5A);
    sms_write(&m, 0x7FFF, 0xA5, 0);
    CHECK_EQ(sms_read(&m, 0x63FF, 0), 0xA5);
    CHECK_EQ(m.ram[0x3FF], 0xA5);
    sms_write(&m, 0xC000, 0x77, 0);
    CHECK_EQ(sms_read(&m, 0xC000, 0), at(1, 0));
    CHECK_EQ(sms_read(&m, 0x8010, 0), at(0, 0x10));
    CHECK_EQ(sms_read(&m, 0xFFF0, 0), at(1, 0x3FF0));
    CHECK_EQ(sms_slot_bank(&m, 0), -1);
    CHECK_EQ(sms_slot_bank(&m, 1), -1);
    CHECK_EQ(sms_slot_bank(&m, 2), 0);
    CHECK_EQ(sms_slot_bank(&m, 3), 1);
}

TEST(cv_a_short_bios_reads_open_bus_past_its_end)
{
    sms_config cfg = {.system = SMS_SYSTEM_CV, .region = SMS_REGION_NTSC_U, .mapper = SMS_MAPPER_SEGA,
                      .bios = bios, .bios_len = 0x10};
    bios[0x0F] = 0x3C;
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, 0x4000), 0);
    CHECK_EQ(sms_read(&m, 0x000F, 0), 0x3C);
    CHECK_EQ(sms_read(&m, 0x0010, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0xC000, 0), at(0, 0));
    CHECK_EQ(sms_slot_bank(&m, 3), 0);
}

TEST(cv_megacart_fixes_the_last_bank_and_switches_on_reads)
{
    cv_boot(SMS_MAPPER_MEGACART, 0x20000);
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(7, 0));
    CHECK_EQ(sms_read(&m, 0xC000, 0), at(0, 0));
    CHECK_EQ(sms_peek(&m, 0xFFC3), 3);
    CHECK_EQ(sms_read(&m, 0xC000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0xFFC5, 0), 5);
    CHECK_EQ(sms_read(&m, 0xC020, 0), at(5, 0x20));
    CHECK_EQ(sms_read(&m, 0xBFFF, 0), at(7, 0x3FF0));
    CHECK_EQ(sms_slot_bank(&m, 2), 7);
    CHECK_EQ(sms_slot_bank(&m, 3), 5);
    CHECK_EQ(sms_read(&m, 0xFFFE, 0), 6);
    CHECK_EQ(sms_read(&m, 0xC000, 0), at(6, 0));
    sms_write(&m, 0xFFC1, 0, 0);
    CHECK_EQ(sms_slot_bank(&m, 3), 6);
}

TEST(cv_controllers_read_the_keypad_or_the_stick)
{
    cv_boot(SMS_MAPPER_SEGA, 0x8000);
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x7F);
    m.buttons = SMS_CV_KEY_5 | SMS_CV_KEY_9 | SMS_BUTTON_UP | SMS_CV_FIRE_LEFT;
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x73);
    CHECK_EQ(sms_in(&m, 0xFF, 0), 0x7F);
    m.buttons = SMS_CV_KEY_POUND | SMS_CV_FIRE_RIGHT;
    CHECK_EQ(sms_in(&m, 0xE0, 0), 0x36);
    m.buttons = SMS_CV_KEY_STAR;
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x79);
    m.buttons = SMS_CV_KEY_0;
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x7A);
    sms_out(&m, 0xC0, 0, 0);
    m.buttons = SMS_BUTTON_UP | SMS_BUTTON_LEFT | SMS_CV_FIRE_RIGHT | SMS_CV_KEY_1;
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x76);
    m.buttons = SMS_BUTTON_DOWN | SMS_BUTTON_RIGHT | SMS_CV_FIRE_LEFT;
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x39);
    CHECK_EQ(sms_in(&m, 0xFE, 0), 0x7F);
    sms_out(&m, 0x80, 0, 0);
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x7F);
    CHECK_EQ(sms_in(&m, 0x40, 0), 0xFF);
}

TEST(cv_controller_2_reads_its_own_stick_and_fire_buttons)
{
    cv_boot(SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0xC0, 0, 0);
    CHECK_EQ(sms_in(&m, 0xFF, 0), 0x7F);
    m.buttons = SMS_CV_P2_UP | SMS_CV_P2_FIRE_LEFT;
    CHECK_EQ(sms_in(&m, 0xFF, 0), 0x3E);
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x7F);
    m.buttons = SMS_CV_P2_DOWN | SMS_CV_P2_RIGHT | SMS_BUTTON_LEFT;
    CHECK_EQ(sms_in(&m, 0xFF, 0), 0x79);
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x77);
    sms_out(&m, 0x80, 0, 0);
    m.buttons = SMS_CV_P2_FIRE_RIGHT | SMS_CV_KEY_5;
    CHECK_EQ(sms_in(&m, 0xFF, 0), 0x3F);
    CHECK_EQ(sms_in(&m, 0xFC, 0), 0x73);
}

static bool declares(const rl_port_decl *port, const char *name)
{
    for (uint32_t i = 0; i < port->count; i++)
        if (!strcmp(port->controls[i].id, name))
            return true;
    return false;
}

TEST(cv_window_controls_map_every_bit_of_the_mask_to_a_declared_control)
{
    CHECK_EQ(rl_cv_ports_count, 1);
    CHECK_EQ(rl_cv_ports[0].count, 18);
    unsigned named = 0;
    for (unsigned bit = 0; bit < SMS_PAD_CONTROLS; bit++) {
        const char *name = sms_pad_control(SMS_SYSTEM_CV, "pause", bit);
        if (!name)
            continue;
        named++;
        CHECK(declares(&rl_cv_ports[0], name));
    }
    CHECK_EQ(named, 18);
    CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_CV, "pause", 4), "fire"));
    CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_CV, "pause", 5), "fire2"));
    CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_CV, "pause", 8), "k0"));
    CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_CV, "pause", 17), "k9"));
    CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_CV, "pause", 18), "kstar"));
    CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_CV, "pause", 19), "kpound"));
    CHECK(sms_pad_control(SMS_SYSTEM_CV, "pause", 6) == NULL);
    CHECK(sms_pad_control(SMS_SYSTEM_CV, "pause", 20) == NULL);
}

TEST(cv_window_keypad_bits_match_the_buttons_the_machine_reads)
{
    CHECK_EQ(SMS_CV_KEY_0, 1u << 8);
    CHECK_EQ(SMS_CV_KEY_9, 1u << 17);
    CHECK_EQ(SMS_CV_KEY_STAR, 1u << 18);
    CHECK_EQ(SMS_CV_KEY_POUND, 1u << 19);
    CHECK_EQ(SMS_CV_FIRE_LEFT, 1u << 4);
    CHECK_EQ(SMS_CV_FIRE_RIGHT, 1u << 5);
}

TEST(sms_and_sg_window_controls_keep_their_eight_bits)
{
    static const char *const sms[8] = {"up", "down", "left", "right", "1", "2", "pause", "reset"};
    for (unsigned bit = 0; bit < 8; bit++) {
        CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_MS, "pause", bit), sms[bit]));
        CHECK(declares(&rl_sms_ports[0], sms[bit]));
    }
    for (unsigned bit = 8; bit < SMS_PAD_CONTROLS; bit++)
        CHECK(sms_pad_control(SMS_SYSTEM_MS, "pause", bit) == NULL);
    CHECK(!strcmp(sms_pad_control(SMS_SYSTEM_GG, "start", 6), "start"));
    CHECK(sms_pad_control(SMS_SYSTEM_SG, "pause", 7) != NULL);
    CHECK(declares(&rl_sg1000_ports[0], "pause"));
}

TEST(sg_second_pad_resolves_six_controls_in_its_own_port)
{
    static const char *const names[] = {"up", "down", "left", "right", "1", "2"};
    for (unsigned bit = 0; bit < sizeof names / sizeof names[0]; ++bit) {
        const char *p1 = sms_pad_control(SMS_SYSTEM_SG, "pause", bit);
        const char *p2 = sms_pad_control(SMS_SYSTEM_SG, "pause", bit + 8u);
        CHECK(p1 != NULL && !strcmp(p1, names[bit]));
        CHECK(p2 != NULL && !strcmp(p2, names[bit]));
        CHECK(!strcmp(sms_pad_port(SMS_SYSTEM_SG, bit), "p1"));
        CHECK(!strcmp(sms_pad_port(SMS_SYSTEM_SG, bit + 8u), "p2"));
    }
    CHECK_EQ(rl_sg1000_ports_count, 2);
    CHECK(!strcmp(rl_sg1000_ports[1].id, "p2"));
    for (unsigned bit = 0; bit < sizeof names / sizeof names[0]; ++bit)
        CHECK(declares(&rl_sg1000_ports[1], names[bit]));
    CHECK(!declares(&rl_sg1000_ports[1], "pause"));
    CHECK(sms_pad_control(SMS_SYSTEM_SG, "pause", 14) == NULL);
}

static uint64_t frame_irq_cycle(void) { return sms_cycle_of(&m, 192u * SMS_TMS_LINE); }

TEST(cv_the_frame_interrupt_raises_one_nmi_until_the_status_is_read)
{
    cv_boot(SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0xBF, 0x20, 0);
    sms_out(&m, 0xBF, 0x81, 0);
    CHECK(m.tms.frame_enable);
    uint64_t t = frame_irq_cycle();
    CHECK(!sms_int_line(&m, t - 1));
    CHECK(!m.nmi);
    sms_catch_up(&m, t);
    CHECK(m.tms.irq_level);
    CHECK(m.nmi);
    CHECK(!sms_int_line(&m, t));
    m.nmi = false;
    uint64_t next = sms_cycle_of(&m, (262u + 192u) * SMS_TMS_LINE);
    sms_catch_up(&m, next);
    CHECK(m.tms.irq_level);
    CHECK(!m.nmi);
    CHECK_EQ(sms_in(&m, 0xBF, next) & 0x80, 0x80);
    CHECK(!m.tms.irq_level);
    CHECK(!m.nmi);
    sms_catch_up(&m, sms_cycle_of(&m, (2u * 262u + 192u) * SMS_TMS_LINE));
    CHECK(m.nmi);
}

TEST(cv_enabling_the_interrupt_with_the_flag_set_is_an_nmi_edge)
{
    cv_boot(SMS_MAPPER_SEGA, 0x8000);
    uint64_t t = frame_irq_cycle();
    sms_catch_up(&m, t);
    CHECK(m.tms.frame_pending);
    CHECK(!m.nmi);
    sms_out(&m, 0xBF, 0x20, t);
    sms_out(&m, 0xA1, 0x81, t);
    CHECK(m.nmi);
}

TEST(cv_pause_and_reset_buttons_raise_no_nmi)
{
    cv_boot(SMS_MAPPER_SEGA, 0x8000);
    m.buttons = SMS_BUTTON_START | SMS_BUTTON_RESET;
    sms_catch_up(&m, frame_irq_cycle());
    CHECK(!m.nmi);
    uint32_t w, h;
    sms_screen(&m, &w, &h);
    CHECK_EQ(w, 256u);
    CHECK_EQ(h, 192u);
    sms_free(&m);
}
