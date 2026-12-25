/**
 * @file i8259_test.c
 * @brief One i8259A on its own: priority, AEOI, level mode, the cascade
 * acknowledge kinds, spurious acknowledges and save and load.
 */
#include "i8259.h"
#include "runner.h"

static rl_i8259 c;

static void init(uint8_t icw1, uint8_t base, uint8_t icw3, uint8_t icw4)
{
    rl_i8259_reset(&c);
    rl_i8259_write0(&c, icw1);
    rl_i8259_write1(&c, base);
    if (!(icw1 & 2))
        rl_i8259_write1(&c, icw3);
    if (icw1 & 1)
        rl_i8259_write1(&c, icw4);
    rl_i8259_write1(&c, 0);
}

TEST(i8259_lowest_pin_wins_and_blocks_lower)
{
    init(0x13, 0x20, 0, 0x01);
    rl_i8259_raise(&c, 5);
    rl_i8259_raise(&c, 2);
    rl_i8259_ack a = rl_i8259_acknowledge(&c, 0);
    CHECK_EQ(a.kind, RL_I8259_ACK_VECTOR);
    CHECK_EQ(a.line, 2);
    CHECK_EQ(a.vector, 0x22);
    CHECK(!rl_i8259_int_output(&c, 0));
    rl_i8259_write0(&c, 0x20);
    CHECK_EQ(rl_i8259_acknowledge(&c, 0).line, 5);
}

TEST(i8259_aeoi_leaves_nothing_in_service)
{
    init(0x13, 0x20, 0, 0x03);
    rl_i8259_raise(&c, 1);
    CHECK_EQ(rl_i8259_acknowledge(&c, 0).vector, 0x21);
    CHECK_EQ(c.isr, 0);
    rl_i8259_raise(&c, 1);
    CHECK(rl_i8259_int_output(&c, 0));
}

TEST(i8259_level_mode_follows_the_pin)
{
    init(0x1B, 0x20, 0, 0x01);
    rl_i8259_set_line(&c, 3, true);
    CHECK_EQ(rl_i8259_read0(&c), 0x08);
    rl_i8259_set_line(&c, 3, false);
    CHECK_EQ(rl_i8259_read0(&c), 0);
}

TEST(i8259_cascade_pin_is_reported_for_the_machine)
{
    init(0x11, 0x08, 0x80, 0x01);
    CHECK(rl_i8259_is_cascade_pin(&c, 7));
    CHECK(!rl_i8259_int_output(&c, 0));
    CHECK(rl_i8259_int_output(&c, 0x80));
    rl_i8259_ack a = rl_i8259_acknowledge(&c, 0x80);
    CHECK_EQ(a.kind, RL_I8259_ACK_CASCADE);
    CHECK_EQ(a.line, 7);
    CHECK_EQ(c.isr, 0x80);
}

TEST(i8259_slave_strapped_has_no_cascade_pins)
{
    init(0x11, 0x70, 0x07, 0x01);
    c.slave = true;
    CHECK(!rl_i8259_is_cascade_pin(&c, 7));
    rl_i8259_raise(&c, 7);
    CHECK_EQ(rl_i8259_acknowledge(&c, 0).kind, RL_I8259_ACK_VECTOR);
}

TEST(i8259_spurious_acknowledge_returns_ir7)
{
    init(0x13, 0x20, 0, 0x01);
    rl_i8259_ack a = rl_i8259_acknowledge(&c, 0);
    CHECK_EQ(a.kind, RL_I8259_ACK_SPURIOUS);
    CHECK_EQ(a.line, -1);
    CHECK_EQ(a.vector, 0x27);
}

TEST(i8259_masked_request_stays_latched)
{
    init(0x13, 0x20, 0, 0x01);
    rl_i8259_write1(&c, 0x04);
    rl_i8259_raise(&c, 2);
    CHECK(!rl_i8259_int_output(&c, 0));
    rl_i8259_write1(&c, 0);
    CHECK(rl_i8259_int_output(&c, 0));
}

TEST(i8259_save_and_load_round_trip)
{
    init(0x11, 0x08, 0x80, 0x1D);
    c.slave = true;
    rl_i8259_raise(&c, 4);
    rl_i8259_acknowledge(&c, 0);
    uint8_t buf[32];
    CHECK_EQ(rl_i8259_state_size() <= sizeof buf, 1);
    rl_i8259_save(&c, buf);
    rl_i8259 d;
    rl_i8259_reset(&d);
    CHECK(rl_i8259_load(&d, buf, rl_i8259_state_size()));
    CHECK_EQ(d.isr, 0x10);
    CHECK_EQ(d.icw[1], 0x08);
    CHECK(d.slave);
    CHECK(!rl_i8259_load(&d, buf, 3));
}
