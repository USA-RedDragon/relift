/**
 * @file pad_test.c
 * @brief The standard controllers: the strobe on 0x4016 bit 0, the eight
 * bits shifted out in A, B, Select, Start, Up, Down, Left, Right order, the
 * ones after them, the open bus bits above, and the opposite-direction
 * handling of ares's gamepad. Expected values follow the NESdev wiki's
 * standard controller page.
 */
#include "machine.h"
#include "runner.h"

static rl_nes_machine m;

static uint8_t rd(uint16_t a) { return rl_nes_machine_read(&m, a); }
static void wr(uint16_t a, uint8_t v) { rl_nes_machine_write(&m, a, v); }

static void power(void) { rl_nes_machine_init(&m, RL_NES_NTSC); }

static void strobe(void)
{
    wr(0x4016, 1);
    wr(0x4016, 0);
}

static unsigned shift_out(uint16_t port, unsigned count)
{
    unsigned v = 0;
    for (unsigned i = 0; i < count; i++)
        v |= (rd(port) & 1u) << i;
    return v;
}

TEST(buttons_shift_out_in_the_wiki_order)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_A | RL_NES_PAD_START | RL_NES_PAD_LEFT);
    strobe();
    CHECK_EQ(shift_out(0x4016, 8), 0x01u | 0x08u | 0x40u);
}

TEST(each_bit_position_matches_its_button)
{
    unsigned bits[8] = {RL_NES_PAD_A, RL_NES_PAD_B, RL_NES_PAD_SELECT, RL_NES_PAD_START,
                        RL_NES_PAD_UP, RL_NES_PAD_DOWN, RL_NES_PAD_LEFT, RL_NES_PAD_RIGHT};
    for (unsigned i = 0; i < 8; i++) {
        power();
        rl_nes_machine_set_pad(&m, 0, (uint8_t)bits[i]);
        strobe();
        CHECK_EQ(shift_out(0x4016, 8), 1u << i);
    }
}

TEST(the_second_port_is_read_at_0x4017)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_A);
    rl_nes_machine_set_pad(&m, 1, RL_NES_PAD_B | RL_NES_PAD_RIGHT);
    strobe();
    CHECK_EQ(shift_out(0x4017, 8), 0x02u | 0x80u);
    strobe();
    CHECK_EQ(shift_out(0x4016, 8), 0x01u);
}

TEST(reads_after_the_eighth_return_1)
{
    power();
    strobe();
    CHECK_EQ(shift_out(0x4016, 8), 0u);
    CHECK_EQ(shift_out(0x4016, 4), 0xfu);
}

TEST(while_the_strobe_is_high_a_read_returns_the_live_a_button)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_A);
    wr(0x4016, 1);
    CHECK_EQ(rd(0x4016) & 1, 1);
    CHECK_EQ(rd(0x4016) & 1, 1);
    rl_nes_machine_set_pad(&m, 0, 0);
    CHECK_EQ(rd(0x4016) & 1, 0);
    wr(0x4016, 0);
    CHECK_EQ(rd(0x4016) & 1, 0);
}

TEST(buttons_are_sampled_when_the_strobe_falls)
{
    power();
    wr(0x4016, 1);
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_B);
    wr(0x4016, 0);
    rl_nes_machine_set_pad(&m, 0, 0);
    CHECK_EQ(shift_out(0x4016, 2), 0x2u);
}

TEST(a_write_that_leaves_the_strobe_high_does_not_restart_the_shift)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_B);
    strobe();
    CHECK_EQ(rd(0x4016) & 1, 0);
    wr(0x4016, 0);
    CHECK_EQ(rd(0x4016) & 1, 1);
}

TEST(the_upper_bits_of_a_pad_read_are_open_bus)
{
    power();
    strobe();
    wr(0x0000, 0xe0);
    CHECK_EQ(rd(0x0000), 0xe0);
    CHECK_EQ(rd(0x4016), 0xe0);
    wr(0x0000, 0xff);
    rd(0x0000);
    CHECK_EQ(rd(0x4016) & 0xe0, 0xe0);
    CHECK_EQ(rd(0x4017) & 0x18, 0);
}

TEST(a_pad_read_leaves_bits_1_and_2_of_the_bus_alone_as_zero)
{
    power();
    strobe();
    wr(0x0000, 0x06);
    rd(0x0000);
    CHECK_EQ(rd(0x4016) & 0x06, 0);
}

TEST(opposite_directions_read_as_released_while_the_hold_lasts)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_UP | RL_NES_PAD_DOWN);
    strobe();
    CHECK_EQ(shift_out(0x4016, 8), 0u);
    strobe();
    CHECK_EQ(shift_out(0x4016, 8), 0u);
}

TEST(a_released_pair_clears_the_hold)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_LEFT | RL_NES_PAD_RIGHT);
    strobe();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_LEFT);
    strobe();
    CHECK_EQ(shift_out(0x4016, 8), 0x40u);
}

TEST(the_strobe_reaches_both_ports)
{
    power();
    rl_nes_machine_set_pad(&m, 0, RL_NES_PAD_A);
    rl_nes_machine_set_pad(&m, 1, RL_NES_PAD_A);
    strobe();
    CHECK_EQ(rd(0x4016) & 1, 1);
    CHECK_EQ(rd(0x4017) & 1, 1);
    CHECK_EQ(rd(0x4016) & 1, 0);
    CHECK_EQ(rd(0x4017) & 1, 0);
}
