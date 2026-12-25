/**
 * @file ticalc68_irq_test.c
 * @brief The 68000 interrupts, timers and wake-up. Expected values from
 * J89hw.txt (INTERRUPT LEVELS, OSCILLATORS, ports 600005, 600015, 600017,
 * 70001F).
 */
#include "runner.h"
#include "ticalc68_irq.h"

static ticalc68_irq q;

TEST(reset_state_has_the_documented_timer_values)
{
    ticalc68_irq_init(&q, 1);
    CHECK_EQ(ticalc68_irq_ctl_read(&q), 0x1B);
    CHECK_EQ(ticalc68_irq_timer_read(&q), 0xB2);
    ticalc68_irq_init(&q, 2);
    CHECK_EQ(ticalc68_irq_timer_read(&q), 0xCC);
    CHECK_EQ(ticalc68_irq_level(&q), 0);
}

TEST(level_1_fires_every_2_to_the_11_osc2_ticks)
{
    ticalc68_irq_init(&q, 2);
    CHECK_EQ(ticalc68_irq_advance(&q, 46875, 7), 2048);
    CHECK_EQ(ticalc68_irq_level(&q), 1);
    ticalc68_irq_take(&q, 1);
    CHECK_EQ(ticalc68_irq_level(&q), 0);
    ticalc68_irq_advance(&q, 46874, 7);
    CHECK_EQ(ticalc68_irq_level(&q), 0);
    ticalc68_irq_advance(&q, 1, 7);
    CHECK_EQ(ticalc68_irq_level(&q), 1);
}

TEST(master_disable_and_the_osc2_bit_stop_the_timer_interrupts)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_ctl_write(&q, 0x9B);
    ticalc68_irq_advance(&q, 12000000, 7);
    CHECK_EQ(ticalc68_irq_level(&q), 0);
    ticalc68_irq_ctl_write(&q, 0x19);
    CHECK_EQ(ticalc68_irq_advance(&q, 12000000, 7), 0);
    CHECK_EQ(ticalc68_irq_level(&q), 0);
}

TEST(default_timer_interrupts_after_257_minus_start_increments_hw2)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_ctl_write(&q, 0x1B);
    ticalc68_irq_advance(&q, 609374, 7);
    CHECK(!(q.s.pending & 0x10));
    CHECK_EQ(ticalc68_irq_timer_read(&q), 0xFF);
    ticalc68_irq_advance(&q, 1, 7);
    CHECK(q.s.pending & 0x10);
    CHECK_EQ(ticalc68_irq_timer_read(&q), 0x00);
}

TEST(default_timer_interrupts_after_257_minus_start_increments_hw1)
{
    ticalc68_irq_init(&q, 1);
    ticalc68_irq_advance(&q, 550841, 7);
    CHECK(!(q.s.pending & 0x10));
    ticalc68_irq_advance(&q, 1, 7);
    CHECK(q.s.pending & 0x10);
}

TEST(the_count_sequence_reloads_the_start_value_after_00)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_timer_write(&q, 0xFE);
    ticalc68_irq_ctl_write(&q, 0x0A);
    ticalc68_irq_advance(&q, 12000000, 7);
    CHECK(q.s.pending & 0x10);
    CHECK_EQ(ticalc68_irq_timer_read(&q), 0xFF);
    ticalc68_irq_timer_write(&q, 0x00);
    CHECK_EQ(ticalc68_irq_timer_read(&q), 0x00);
}

TEST(timer_rate_bits_select_the_prescaler)
{
    static const unsigned shift[4] = {5, 9, 12, 18};
    for (unsigned r = 0; r < 4; r++) {
        ticalc68_irq_init(&q, 2);
        ticalc68_irq_timer_write(&q, 0x00);
        ticalc68_irq_ctl_write(&q, (uint8_t)(0x0A | r << 4));
        ticalc68_irq_advance(&q, 12000000, 7);
        CHECK_EQ(ticalc68_irq_timer_read(&q), (uint8_t)((524288u >> shift[r]) % 257u));
    }
}

TEST(a_stopped_counter_holds_its_value)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_ctl_write(&q, 0x13);
    ticalc68_irq_advance(&q, 12000000, 7);
    CHECK_EQ(ticalc68_irq_timer_read(&q), 0xCC);
}

TEST(level_3_fires_at_osc2_over_2_to_the_19_when_enabled_on_hw1_and_hw2)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_ctl_write(&q, 0x1F);
    ticalc68_irq_advance(&q, 11999999, 7);
    CHECK(!(q.s.pending & 0x04));
    ticalc68_irq_advance(&q, 1, 7);
    CHECK(q.s.pending & 0x04);
    ticalc68_irq_init(&q, 3);
    ticalc68_irq_ctl_write(&q, 0x1F);
    ticalc68_irq_advance(&q, 12000000, 7);
    CHECK(!(q.s.pending & 0x04));
}

TEST(port_70001f_bits_inhibit_or_slow_the_timer_interrupts)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_set_misc(&q, 0x04);
    ticalc68_irq_advance(&q, 12000000, 0x04);
    CHECK_EQ(ticalc68_irq_level(&q), 0);
    ticalc68_irq_set_misc(&q, 0x07);
    ticalc68_irq_advance(&q, 46875, 0x00);
    CHECK_EQ(ticalc68_irq_level(&q), 0);
    ticalc68_irq_advance(&q, 21307, 0x00);
    CHECK_EQ(ticalc68_irq_level(&q), 1);
}

TEST(the_highest_pending_level_wins_and_take_clears_only_edge_sources)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_raise(&q, 2);
    ticalc68_irq_raise(&q, 5);
    CHECK_EQ(ticalc68_irq_level(&q), 5);
    ticalc68_irq_take(&q, 5);
    CHECK_EQ(ticalc68_irq_level(&q), 2);
    ticalc68_irq_take(&q, 2);
    CHECK_EQ(ticalc68_irq_level(&q), 2);
    ticalc68_irq_clear(&q, 2);
    ticalc68_irq_raise(&q, 7);
    ticalc68_irq_raise(&q, 6);
    CHECK_EQ(ticalc68_irq_level(&q), 7);
    ticalc68_irq_take(&q, 7);
    CHECK_EQ(ticalc68_irq_level(&q), 6);
}

TEST(power_down_wakes_on_the_listed_levels_and_always_on_level_6)
{
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_halt(&q, 0x08);
    CHECK(ticalc68_irq_halted(&q));
    ticalc68_irq_raise(&q, 2);
    CHECK(ticalc68_irq_halted(&q));
    ticalc68_irq_raise(&q, 4);
    CHECK(!ticalc68_irq_halted(&q));
    ticalc68_irq_init(&q, 2);
    ticalc68_irq_halt(&q, 0x00);
    ticalc68_irq_raise(&q, 5);
    CHECK(ticalc68_irq_halted(&q));
    ticalc68_irq_raise(&q, 6);
    CHECK(!ticalc68_irq_halted(&q));
    ticalc68_irq_halt(&q, 0x00);
    CHECK(!ticalc68_irq_halted(&q));
}
