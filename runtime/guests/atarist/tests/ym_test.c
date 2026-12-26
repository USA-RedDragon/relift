/**
 * @file ym_test.c
 * @brief The YM2149 (runtime/chips/ay8910) through $FF8800/$FF8802:
 * register select, 8-bit read-back, sample production at 250 kHz, port A
 * as outputs and inputs and the drive and side select it feeds to the
 * floppy wiring.
 */
#include "fixture.h"

static rl_st m;

static void ym_w(uint8_t reg, uint8_t v, uint64_t t)
{
    wr8(&m, YM_SELECT, reg, t);
    wr8(&m, YM_DATA, v, t);
}

static uint8_t ym_r(uint8_t reg, uint64_t t)
{
    wr8(&m, YM_SELECT, reg, t);
    return rd8(&m, YM_SELECT, t);
}

static uint8_t pins[2];
static unsigned pin_changes;

static void on_pins(void *user, uint64_t ns, unsigned port, uint8_t v)
{
    (void)user;
    (void)ns;
    pins[port] = v;
    pin_changes++;
}

static void setup(void)
{
    CHECK_EQ(boot(&m, RL_ST_MODEL_ST, false, false, 512), true);
    rl_st_hooks h = {.ym_port = on_pins};
    rl_st_set_hooks(&m, &h);
    pin_changes = 0;
    pins[0] = pins[1] = 0xFF;
}

TEST(register_write_read_and_masks)
{
    setup();
    ym_w(0, 0x34, 100);
    ym_w(1, 0xFF, 100);
    ym_w(6, 0xFF, 100);
    ym_w(8, 0xFF, 100);
    ym_w(13, 0xFF, 100);
    CHECK_EQ(ym_r(0, 200), 0x34);
    CHECK_EQ(ym_r(1, 200), 0xFF);
    CHECK_EQ(ym_r(6, 200), 0xFF);
    CHECK_EQ(ym_r(8, 200), 0xFF);
    CHECK_EQ(ym_r(13, 200), 0xFF);
    wr8(&m, YM_SELECT, 0x1F, 300);
    wr8(&m, YM_DATA, 0xAB, 300);
    CHECK_EQ(rd8(&m, YM_SELECT, 400), 0xFF);
    rl_st_free(&m);
}

TEST(select_register_read_returns_the_selected_value)
{
    setup();
    ym_w(2, 0x77, 100);
    wr8(&m, YM_SELECT, 2, 100);
    CHECK_EQ(rd8(&m, YM_SELECT, 200), 0x77);
    CHECK_EQ(rd8(&m, YM_DATA, 200), 0xFF);
    CHECK_EQ(rd8(&m, 0xFF8804, 200), 0x77);
    rl_st_free(&m);
}

TEST(tone_channel_makes_samples_at_250khz)
{
    setup();
    ym_w(7, 0x3E, 0);
    ym_w(0, 0x10, 0);
    ym_w(1, 0x00, 0);
    ym_w(8, 0x0F, 0);
    rl_st_run(&m, MS);
    rl_ay_sample s[300];
    size_t n = rl_st_audio_drain(&m, s, 300);
    CHECK_EQ(n, 250u);
    unsigned lo = 0, hi = 0;
    for (size_t i = 0; i < n; i++) {
        CHECK_EQ(s[i].mix, s[i].ch[0] + s[i].ch[1] + s[i].ch[2]);
        if (s[i].ch[0] > 0x100)
            hi++;
        else
            lo++;
    }
    CHECK(hi > 40);
    CHECK(lo > 40);
    rl_st_free(&m);
}

TEST(silent_when_volume_is_zero)
{
    setup();
    ym_w(7, 0x3E, 0);
    ym_w(0, 0x10, 0);
    rl_st_run(&m, MS);
    rl_ay_sample s[300];
    size_t n = rl_st_audio_drain(&m, s, 300);
    CHECK_EQ(n, 250u);
    for (size_t i = 0; i < n; i++)
        CHECK_EQ(s[i].mix, 0);
    rl_st_free(&m);
}

TEST(port_a_is_input_by_default_and_reads_high)
{
    setup();
    CHECK_EQ(ym_r(14, 100), 0xFF);
    CHECK_EQ(ym_r(15, 100), 0xFF);
    rl_st_free(&m);
}

TEST(port_a_output_pins_and_readback)
{
    setup();
    ym_w(14, 0xA5, 100);
    CHECK_EQ(pin_changes, 0u);
    ym_w(7, 0xC0, 200);
    CHECK_EQ(pins[0], 0xA5);
    CHECK_EQ(pins[1], 0x00);
    CHECK_EQ(ym_r(14, 300), 0xA5);
    ym_w(14, 0x5A, 400);
    CHECK_EQ(pins[0], 0x5A);
    CHECK_EQ(ym_r(14, 500), 0x5A);
    CHECK_EQ(ym_r(7, 600), 0xC0);
    ym_w(7, 0x00, 700);
    CHECK_EQ(pins[0], 0xFF);
    rl_st_free(&m);
}

TEST(port_a_selects_drive_and_side)
{
    setup();
    CHECK_EQ(m.drive_sel, -1);
    ym_w(7, 0xC0, 100);
    ym_w(14, 0xFD, 200);
    CHECK_EQ(m.drive_sel, 0);
    CHECK_EQ(m.side, 0u);
    ym_w(14, 0xFA, 300);
    CHECK_EQ(m.drive_sel, 1);
    CHECK_EQ(m.side, 1u);
    ym_w(14, 0xFE, 400);
    CHECK_EQ(m.drive_sel, -1);
    CHECK_EQ(m.side, 1u);
    ym_w(14, 0xF8, 500);
    CHECK_EQ(m.drive_sel, 0);
    ym_w(14, 0xFF, 600);
    CHECK_EQ(m.drive_sel, -1);
    CHECK_EQ(m.side, 0u);
    rl_st_free(&m);
}

TEST(port_a_bits_pass_to_the_machine_hook_for_other_lines)
{
    setup();
    ym_w(7, 0xC0, 100);
    ym_w(14, 0x20, 200);
    CHECK_EQ(pins[0] & 0x20, 0x20);
    ym_w(15, 0x12, 300);
    CHECK_EQ(pins[1], 0x12);
    rl_st_free(&m);
}
