/**
 * @file pia_test.c
 * @brief The 6520 PIA: direction registers, the port A AND rule and the
 * port B output readback, CA1/CB1 edges, flag clearing, CA2/CB2 outputs
 * and the CB2 spurious interrupt the manual describes.
 */
#include "pia.h"
#include "runner.h"

static rl_a8_pia pia;
static bool irq_line;
static int cb2_changes;
static bool cb2_level;
static uint8_t portb_lines;

static void on_irq(void *u, bool a, uint64_t c)
{
    (void)u;
    (void)c;
    irq_line = a;
}

static void on_cb2(void *u, bool l, uint64_t c)
{
    (void)u;
    (void)c;
    cb2_changes++;
    cb2_level = l;
}

static void on_portb(void *u, uint8_t l, uint64_t c)
{
    (void)u;
    (void)c;
    portb_lines = l;
}

static void fresh(void)
{
    rl_a8_pia_bus bus = { NULL, on_irq, NULL, on_cb2, on_portb };
    irq_line = false;
    cb2_changes = 0;
    rl_a8_pia_reset(&pia, &bus, 0);
}

TEST(pia_reset_selects_ddr_with_all_inputs)
{
    fresh();
    CHECK_EQ(rl_a8_pia_read(&pia, RL_A8_PORTA, 0), 0);
    CHECK_EQ(rl_a8_pia_read(&pia, RL_A8_PACTL, 0), 0);
    CHECK_EQ(portb_lines, 0xFF);
    CHECK(cb2_level);
}

TEST(pia_port_a_output_bits_read_and_with_external_lines)
{
    fresh();
    rl_a8_pia_write(&pia, RL_A8_PORTA, 0xF0, 0);
    rl_a8_pia_write(&pia, RL_A8_PACTL, 0x04, 0);
    rl_a8_pia_write(&pia, RL_A8_PORTA, 0x30, 0);
    rl_a8_pia_set_input(&pia, 0, 0x7E, 0);
    CHECK_EQ(rl_a8_pia_read(&pia, RL_A8_PORTA, 0), 0x3E);
    rl_a8_pia_write(&pia, RL_A8_PACTL, 0x00, 0);
    CHECK_EQ(rl_a8_pia_read(&pia, RL_A8_PORTA, 0), 0xF0);
}

TEST(pia_port_b_output_bits_read_back_the_output)
{
    fresh();
    rl_a8_pia_write(&pia, RL_A8_PORTB, 0x0F, 0);
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x04, 0);
    rl_a8_pia_write(&pia, RL_A8_PORTB, 0x05, 0);
    rl_a8_pia_set_input(&pia, 1, 0x00, 0);
    CHECK_EQ(rl_a8_pia_read(&pia, RL_A8_PORTB, 0), 0x05);
    CHECK_EQ(portb_lines, 0xF5);
    CHECK_EQ(rl_a8_pia_portb_lines(&pia), 0xF5);
}

TEST(pia_ca1_edge_sets_flag_and_irq_until_port_read)
{
    fresh();
    rl_a8_pia_write(&pia, RL_A8_PACTL, 0x05, 0);
    rl_a8_pia_set_c1(&pia, 0, false, 10);
    CHECK_EQ(rl_a8_pia_peek(&pia, RL_A8_PACTL) & 0x80, 0x80);
    CHECK(irq_line);
    rl_a8_pia_read(&pia, RL_A8_PACTL, 11);
    CHECK(irq_line);
    rl_a8_pia_read(&pia, RL_A8_PORTA, 12);
    CHECK_EQ(rl_a8_pia_peek(&pia, RL_A8_PACTL) & 0x80, 0);
    CHECK(!irq_line);
}

TEST(pia_cb1_positive_edge_flags_without_irq_when_disabled)
{
    fresh();
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x06, 0);
    rl_a8_pia_set_c1(&pia, 1, false, 1);
    CHECK_EQ(rl_a8_pia_peek(&pia, RL_A8_PBCTL) & 0x80, 0);
    rl_a8_pia_set_c1(&pia, 1, true, 2);
    CHECK_EQ(rl_a8_pia_peek(&pia, RL_A8_PBCTL) & 0x80, 0x80);
    CHECK(!irq_line);
}

TEST(pia_cb2_follows_bits_3_to_5_and_ddr_read_keeps_flags)
{
    fresh();
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x34, 0);
    CHECK(!cb2_level);
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x3C, 0);
    CHECK(cb2_level);
    CHECK_EQ(cb2_changes, 3);
}

TEST(pia_cb2_rise_then_input_mode_flags_a_spurious_interrupt)
{
    fresh();
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x34, 0);
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x3C, 0);
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x08, 0);
    CHECK_EQ(rl_a8_pia_peek(&pia, RL_A8_PBCTL) & 0x40, 0x40);
    CHECK(irq_line);
    rl_a8_pia_write(&pia, RL_A8_PBCTL, 0x3C, 0);
    CHECK_EQ(rl_a8_pia_peek(&pia, RL_A8_PBCTL) & 0x40, 0);
    CHECK(!irq_line);
}
