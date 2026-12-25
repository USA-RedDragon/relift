/**
 * @file irq_test.c
 * @brief Interrupt mask, sources and hardware timer frequencies. Expected
 * values from WikiTI 83Plus:Ports:02, 03, 04.
 */
#include "runner.h"
#include "ticalc_irq.h"

static ticalc_irq q;

TEST(mask_port_keeps_bits_0_1_2_3_4)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    ticalc_irq_write_mask(&q, 0xFF);
    CHECK_EQ(ticalc_irq_read_mask(&q), 0x1F);
    ticalc_irq_write_mask(&q, 0x0B);
    CHECK_EQ(ticalc_irq_read_mask(&q), 0x0B);
}

TEST(timer1_84_normal_speed_fires_every_32768_over_107_79_ticks)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    ticalc_irq_write_mask(&q, 0x0B);
    ticalc_irq_write_control(&q, 0x06);
    ticalc_irq_advance(&q, 0, 303);
    CHECK(!ticalc_irq_line(&q));
    ticalc_irq_advance(&q, 0, 1);
    CHECK(ticalc_irq_line(&q));
    CHECK_EQ(ticalc_irq_read_status(&q) & 0x13, 0x02);
}

TEST(timer_periods_follow_32768_over_64_plus_80_i)
{
    for (int i = 0; i < 4; i++) {
        ticalc_irq_init(&q, TICALC_84P);
        ticalc_irq_write_mask(&q, 0x02);
        ticalc_irq_write_control(&q, (uint8_t)(i << 1));
        unsigned p = 64u + 80u * (unsigned)i;
        ticalc_irq_advance(&q, 0, p - 1);
        CHECK(!ticalc_irq_line(&q));
        ticalc_irq_advance(&q, 0, 1);
        CHECK(ticalc_irq_line(&q));
    }
}

TEST(timer2_runs_at_twice_the_rate)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    ticalc_irq_write_mask(&q, 0x04);
    ticalc_irq_advance(&q, 0, 31);
    CHECK(!ticalc_irq_line(&q));
    ticalc_irq_advance(&q, 0, 1);
    CHECK_EQ(ticalc_irq_read_status(&q) & 0x07, 0x04);
}

TEST(basic_timer_counts_cpu_tstates_at_560_hz)
{
    ticalc_irq_init(&q, TICALC_83P);
    ticalc_irq_write_mask(&q, 0x02);
    ticalc_irq_advance(&q, 10713, 99999);
    CHECK(!ticalc_irq_line(&q));
    ticalc_irq_advance(&q, 1, 0);
    CHECK(ticalc_irq_line(&q));
}

TEST(disabled_source_does_not_set_the_pending_bit)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    ticalc_irq_advance(&q, 0, 1000);
    CHECK_EQ(ticalc_irq_read_status(&q) & 0x07, 0);
    CHECK(!ticalc_irq_line(&q));
}

TEST(writing_zero_to_a_mask_bit_clears_the_pending_bit)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    ticalc_irq_write_mask(&q, 0x02);
    ticalc_irq_advance(&q, 0, 64);
    CHECK(ticalc_irq_line(&q));
    ticalc_irq_write_mask(&q, 0x00);
    CHECK(!ticalc_irq_line(&q));
}

TEST(port_02_write_acknowledges_with_zero_bits_on_84_not_on_83)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    ticalc_irq_write_mask(&q, 0x03);
    ticalc_irq_advance(&q, 0, 64);
    ticalc_irq_write_ack(&q, 0xFF);
    CHECK(ticalc_irq_line(&q));
    ticalc_irq_write_ack(&q, 0xFD);
    CHECK(!ticalc_irq_line(&q));
    ticalc_irq_init(&q, TICALC_83P);
    ticalc_irq_write_mask(&q, 0x02);
    ticalc_irq_advance(&q, 100000, 0);
    ticalc_irq_write_ack(&q, 0x00);
    CHECK(ticalc_irq_line(&q));
}

TEST(on_key_sets_bit_3_low_while_held_and_interrupts_when_enabled)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    CHECK_EQ(ticalc_irq_read_status(&q) & 0x08, 0x08);
    ticalc_irq_write_mask(&q, 0x01);
    ticalc_irq_set_on(&q, true);
    CHECK_EQ(ticalc_irq_read_status(&q) & 0x09, 0x01);
    CHECK(ticalc_irq_line(&q));
    ticalc_irq_set_on(&q, false);
    CHECK_EQ(ticalc_irq_read_status(&q) & 0x08, 0x08);
}

TEST(link_activity_sets_bit_4_when_enabled)
{
    ticalc_irq_init(&q, TICALC_84PSE);
    ticalc_irq_write_mask(&q, 0x10);
    ticalc_irq_link_event(&q);
    CHECK_EQ(ticalc_irq_read_status(&q) & 0x10, 0x10);
    ticalc_irq_link_clear(&q);
    CHECK(!ticalc_irq_line(&q));
}
