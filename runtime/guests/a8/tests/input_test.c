/**
 * @file input_test.c
 * @brief Host input through the machine: keys into POKEY's scan with SHIFT
 * and CONTROL, BREAK, console keys, joysticks on the PIA and GTIA, paddles
 * on the pots, and the ASCII key table.
 */
#include "input.h"
#include "runner.h"

static rl_a8_machine m;

static void boot(rl_a8_model model)
{
    rl_a8_config cfg = { model, RL_ATARI_NTSC, 0, false, false, NULL, 0, NULL, NULL, NULL, NULL };
    CHECK(rl_a8_power_on(&m, &cfg));
    rl_a8_write(&m, 0xD20F, 0x03, 10);
    rl_a8_write(&m, 0xD302, 0x3C, 11);
    rl_a8_write(&m, 0xD303, 0x3C, 12);
}

TEST(input_key_reaches_kbcode_with_modifiers_and_irq)
{
    boot(RL_A8_800XL);
    rl_a8_write(&m, 0xD20E, 0x40, 20);
    bool shift = true;
    int code = rl_a8_key_for_ascii('a', &shift);
    CHECK_EQ(code, 0x3F);
    CHECK(!shift);
    rl_a8_modifiers(&m, 100, true, true);
    rl_a8_key(&m, 100, (uint8_t)code, true);
    CHECK(rl_a8_irq(&m, 30000));
    CHECK_EQ(rl_a8_read(&m, 0xD209, 30000), 0xFF);
    CHECK_EQ(rl_a8_read(&m, 0xD20F, 30001) & 0x0C, 0x00);
    rl_a8_key(&m, 30002, (uint8_t)code, false);
    rl_a8_modifiers(&m, 30002, false, false);
    CHECK_EQ(rl_a8_read(&m, 0xD20F, 60000) & 0x0C, 0x0C);
}

TEST(input_break_raises_the_break_irq)
{
    boot(RL_A8_800XL);
    rl_a8_write(&m, 0xD20E, 0x80, 20);
    rl_a8_break(&m, 100, true);
    CHECK(rl_a8_irq(&m, 20000));
    CHECK_EQ(rl_a8_read(&m, 0xD20E, 20000) & 0x80, 0x00);
}

TEST(input_console_keys_read_low_on_consol)
{
    boot(RL_A8_800XL);
    rl_a8_console(&m, 100, RL_GTIA_START | RL_GTIA_OPTION);
    CHECK_EQ(rl_a8_read(&m, 0xD01F, 101) & 0x07, 0x02);
}

TEST(input_joysticks_on_porta_portb_and_triggers)
{
    boot(RL_A8_800);
    rl_a8_write(&m, 0xD302, 0x3C, 13);
    rl_a8_write(&m, 0xD303, 0x3C, 14);
    rl_a8_joystick(&m, 100, 0, RL_A8_UP | RL_A8_LEFT, true);
    rl_a8_joystick(&m, 100, 1, RL_A8_RIGHT, false);
    rl_a8_joystick(&m, 100, 3, RL_A8_DOWN, true);
    CHECK_EQ(rl_a8_read(&m, 0xD300, 101), 0x7A);
    CHECK_EQ(rl_a8_read(&m, 0xD301, 102), 0xDF);
    CHECK_EQ(rl_a8_read(&m, 0xD010, 103) & 1, 0);
    CHECK_EQ(rl_a8_read(&m, 0xD011, 104) & 1, 1);
    CHECK_EQ(rl_a8_read(&m, 0xD013, 105) & 1, 0);
    boot(RL_A8_65XE);
    rl_a8_joystick(&m, 100, 3, RL_A8_DOWN, true);
    CHECK_EQ(rl_a8_read(&m, 0xD012, 106) & 1, 1);
}

TEST(input_paddles_count_on_the_pots_and_buttons_pull_stick_lines)
{
    boot(RL_A8_800XL);
    rl_a8_paddle(&m, 0, 100);
    rl_a8_paddle(&m, 1, 250);
    rl_a8_write(&m, 0xD20B, 0, 1000);
    CHECK_EQ(rl_a8_read(&m, 0xD200, 40000), 100);
    CHECK_EQ(rl_a8_read(&m, 0xD201, 40001), 228);
    CHECK_EQ(rl_a8_read(&m, 0xD204, 40002), 228);
    rl_a8_paddle_button(&m, 40003, 1, true);
    CHECK_EQ(rl_a8_read(&m, 0xD300, 40004), 0xF7);
}

TEST(input_ascii_table_covers_shifted_symbols)
{
    bool shift = false;
    CHECK_EQ(rl_a8_key_for_ascii('!', &shift), 0x1F);
    CHECK(shift);
    CHECK_EQ(rl_a8_key_for_ascii('\n', &shift), RL_A8_KEY_RETURN);
    CHECK(!shift);
    CHECK_EQ(rl_a8_key_for_ascii('~', &shift), -1);
}
