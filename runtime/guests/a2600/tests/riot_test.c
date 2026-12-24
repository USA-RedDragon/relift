/**
 * @file riot_test.c
 * @brief The 6532 RIOT: RAM, the interval timer with its underflow and
 * flags, and the two ports with their direction registers.
 */
#include "riot.h"
#include "runner.h"

static a2600_riot dev;

TEST(ram_holds_128_bytes_mirrored_by_bit_7)
{
    a2600_riot_reset(&dev);
    a2600_riot_write_ram(&dev, 0x05, 0xA5);
    a2600_riot_write_ram(&dev, 0xFF, 0x5A);
    CHECK_EQ(a2600_riot_read_ram(&dev, 0x85), 0xA5);
    CHECK_EQ(a2600_riot_read_ram(&dev, 0x7F), 0x5A);
}

TEST(tim1t_counts_every_cycle_and_underflows_to_ff)
{
    a2600_riot_reset(&dev);
    a2600_riot_write(&dev, 0, A2600_TIM1T, 10);
    CHECK_EQ(a2600_riot_read(&dev, 1, A2600_INTIM), 9);
    CHECK_EQ(a2600_riot_read(&dev, 10, A2600_INTIM), 0);
    CHECK_EQ(a2600_riot_read(&dev, 10, A2600_TIMINT) & 0x80, 0);
    CHECK_EQ(a2600_riot_read(&dev, 11, A2600_TIMINT) & 0x80, 0x80);
    CHECK_EQ(dev.s.counter, 0xFF);
}

TEST(tim64t_holds_each_value_64_cycles_then_counts_every_cycle)
{
    a2600_riot_reset(&dev);
    a2600_riot_write(&dev, 100, A2600_TIM64T, 2);
    CHECK_EQ(a2600_riot_read(&dev, 101, A2600_INTIM), 1);
    CHECK_EQ(a2600_riot_read(&dev, 164, A2600_INTIM), 1);
    CHECK_EQ(a2600_riot_read(&dev, 165, A2600_INTIM), 0);
    CHECK_EQ(a2600_riot_read(&dev, 228, A2600_INTIM), 0);
    CHECK_EQ(a2600_riot_read(&dev, 229, A2600_TIMINT), 0x80);
    CHECK_EQ(a2600_riot_read(&dev, 230, A2600_TIMINT), 0x80);
    CHECK_EQ(dev.s.counter, 0xFE);
    CHECK_EQ(a2600_riot_read(&dev, 233, A2600_TIMINT), 0x80);
    CHECK_EQ(dev.s.counter, 0xFB);
}

TEST(reading_intim_after_underflow_clears_the_flag_and_restores_the_interval)
{
    a2600_riot_reset(&dev);
    a2600_riot_write(&dev, 0, A2600_TIM8T, 1);
    CHECK_EQ(a2600_riot_read(&dev, 8, A2600_INTIM), 0);
    CHECK_EQ(a2600_riot_read(&dev, 9, A2600_INTIM), 0xFF);
    CHECK_EQ(a2600_riot_read(&dev, 9, A2600_TIMINT), 0x80);
    CHECK_EQ(a2600_riot_read(&dev, 11, A2600_INTIM), 0xFD);
    CHECK_EQ(a2600_riot_read(&dev, 11, A2600_TIMINT), 0);
    CHECK_EQ(a2600_riot_read(&dev, 12, A2600_INTIM), 0xFC);
    CHECK_EQ(a2600_riot_read(&dev, 19, A2600_INTIM), 0xFC);
    CHECK_EQ(a2600_riot_read(&dev, 20, A2600_INTIM), 0xFB);
}

TEST(t1024t_steps_every_1024_cycles)
{
    a2600_riot_reset(&dev);
    a2600_riot_write(&dev, 0, A2600_T1024T, 3);
    CHECK_EQ(a2600_riot_read(&dev, 1, A2600_INTIM), 2);
    CHECK_EQ(a2600_riot_read(&dev, 1024, A2600_INTIM), 2);
    CHECK_EQ(a2600_riot_read(&dev, 1025, A2600_INTIM), 1);
    CHECK_EQ(a2600_riot_read(&dev, 2049, A2600_INTIM), 0);
    CHECK_EQ(a2600_riot_read(&dev, 3073, A2600_TIMINT), 0x80);
}

TEST(writing_a_timer_clears_the_flag)
{
    a2600_riot_reset(&dev);
    a2600_riot_write(&dev, 0, A2600_TIM1T, 0);
    CHECK_EQ(a2600_riot_read(&dev, 1, A2600_TIMINT), 0x80);
    a2600_riot_write(&dev, 2, A2600_TIM1T, 50);
    CHECK_EQ(a2600_riot_read(&dev, 3, A2600_TIMINT), 0);
    CHECK(!a2600_riot_irq(&dev));
}

TEST(timer_interrupt_enable_is_address_bit_3)
{
    a2600_riot_reset(&dev);
    a2600_riot_write(&dev, 0, A2600_TIM1T | 0x08, 0);
    a2600_riot_catch_up(&dev, 1);
    CHECK(a2600_riot_irq(&dev));
}

TEST(power_on_timer_counts_down_from_ff_every_1024)
{
    a2600_riot_reset(&dev);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_INTIM), 0xFF);
    CHECK_EQ(a2600_riot_read(&dev, 1023, A2600_INTIM), 0xFF);
    CHECK_EQ(a2600_riot_read(&dev, 1024, A2600_INTIM), 0xFE);
    CHECK_EQ(a2600_riot_read(&dev, 2048, A2600_INTIM), 0xFD);
}

TEST(swcha_reads_the_joysticks_through_the_direction_register)
{
    a2600_riot_reset(&dev);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_SWCHA), 0xFF);
    a2600_riot_set_port_a(&dev, 0, 0x7F);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_SWCHA), 0x7F);
    a2600_riot_write(&dev, 0, A2600_SWACNT, 0x0F);
    a2600_riot_write(&dev, 0, A2600_SWCHA, 0x05);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_SWCHA), 0x75);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_SWACNT), 0x0F);
}

TEST(swchb_reads_the_switches_and_output_bits_read_back)
{
    a2600_riot_reset(&dev);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_SWCHB), 0xFF);
    a2600_riot_set_port_b(&dev, 0, 0xFE);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_SWCHB), 0xFE);
    a2600_riot_write(&dev, 0, A2600_SWBCNT, 0x30);
    a2600_riot_write(&dev, 0, A2600_SWCHB, 0x10);
    CHECK_EQ(a2600_riot_read(&dev, 0, A2600_SWCHB), 0xDE);
}

TEST(pa7_edge_sets_timint_bit_6_and_reading_clears_it)
{
    a2600_riot_reset(&dev);
    a2600_riot_write(&dev, 0, 0x04, 0);
    a2600_riot_set_port_a(&dev, 1, 0x7F);
    CHECK_EQ(a2600_riot_read(&dev, 2, A2600_TIMINT), 0x40);
    CHECK_EQ(a2600_riot_read(&dev, 3, A2600_TIMINT), 0x00);
}
