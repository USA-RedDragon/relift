/**
 * @file ticalcce_timer_test.c
 * @brief The CE general-purpose timers. Expected values from WikiTI 84PCE:Ports:7000.
 */
#include "runner.h"
#include "ticalcce_timer.h"

static ticalcce_timer t;

static void wr32(unsigned off, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        ticalcce_timer_write(&t, off + i, (uint8_t)(v >> (8 * i)));
}

static uint32_t rd32(unsigned off)
{
    return (uint32_t)ticalcce_timer_read(&t, off) | (uint32_t)ticalcce_timer_read(&t, off + 1) << 8 | (uint32_t)ticalcce_timer_read(&t, off + 2) << 16 | (uint32_t)ticalcce_timer_read(&t, off + 3) << 24;
}

static void far_matches(unsigned n)
{
    wr32(0x08 + 0x10 * n, 0xFFFFFFFF);
    wr32(0x0C + 0x10 * n, 0xFFFFFFFF);
}

TEST(ce_timer_revision_and_register_layout)
{
    ticalcce_timer_init(&t);
    CHECK_EQ(rd32(0x3C), 0x00010801);
    wr32(0x20, 0x11223344);
    wr32(0x24, 0x55667788);
    wr32(0x28, 0x99AABBCC);
    wr32(0x2C, 0xDDEEFF00);
    CHECK_EQ(rd32(0x20), 0x11223344);
    CHECK_EQ(rd32(0x24), 0x55667788);
    CHECK_EQ(rd32(0x28), 0x99AABBCC);
    CHECK_EQ(rd32(0x2C), 0xDDEEFF00);
    wr32(0x30, 0xFFFFFFFF);
    CHECK_EQ(rd32(0x30), 0xFFF);
    wr32(0x38, 0xFFFFFFFF);
    CHECK_EQ(rd32(0x38), 0xFFF);
}

TEST(ce_timer_counts_down_cpu_clock_and_reloads_with_overflow_flag)
{
    ticalcce_timer_init(&t);
    far_matches(0);
    wr32(0x00, 5);
    wr32(0x04, 10);
    wr32(0x30, 0x1 | 0x4);
    ticalcce_timer_advance(&t, 4, 48000000);
    CHECK_EQ(rd32(0x00), 1);
    CHECK(!ticalcce_timer_line(&t, 0));
    ticalcce_timer_advance(&t, 1, 48000000);
    CHECK_EQ(rd32(0x00), 10);
    CHECK_EQ(rd32(0x34), 4);
    CHECK(ticalcce_timer_line(&t, 0));
    wr32(0x34, 4);
    CHECK(!ticalcce_timer_line(&t, 0));
}

TEST(ce_timer_overflow_flag_needs_the_interrupt_enable)
{
    ticalcce_timer_init(&t);
    far_matches(0);
    wr32(0x00, 1);
    wr32(0x04, 3);
    wr32(0x30, 1);
    ticalcce_timer_advance(&t, 1, 48000000);
    CHECK_EQ(rd32(0x00), 3);
    CHECK_EQ(rd32(0x34), 0);
}

TEST(ce_timer_crystal_clock_ticks_32768_per_second)
{
    ticalcce_timer_init(&t);
    wr32(0x10, 100);
    wr32(0x14, 100);
    wr32(0x30, 0x8 | 0x10);
    ticalcce_timer_advance(&t, 48000000, 48000000);
    CHECK_EQ(rd32(0x10), 100u - (32768u % 100u));
    ticalcce_timer_advance(&t, 48000000, 48000000);
    CHECK_EQ(rd32(0x10) < 100, 1);
}

TEST(ce_timer_crystal_remainder_is_exact)
{
    ticalcce_timer_init(&t);
    wr32(0x00, 1000);
    wr32(0x04, 1000);
    wr32(0x30, 0x3);
    for (int i = 0; i < 1465; i++)
        ticalcce_timer_advance(&t, 1, 48000000);
    CHECK_EQ(rd32(0x00), 1000 - 1);
    for (int i = 0; i < 1465; i++)
        ticalcce_timer_advance(&t, 1, 48000000);
    CHECK_EQ(rd32(0x00), 1000 - 2);
}

TEST(ce_timer_match_registers_set_their_status)
{
    ticalcce_timer_init(&t);
    wr32(0x00, 10);
    wr32(0x04, 10);
    wr32(0x08, 7);
    wr32(0x0C, 4);
    wr32(0x30, 1);
    ticalcce_timer_advance(&t, 3, 48000000);
    CHECK_EQ(rd32(0x34), 1);
    ticalcce_timer_advance(&t, 3, 48000000);
    CHECK_EQ(rd32(0x34), 3);
    wr32(0x34, 3);
    CHECK_EQ(rd32(0x34), 0);
}

TEST(ce_timer_counts_up_when_the_direction_bit_is_set)
{
    ticalcce_timer_init(&t);
    wr32(0x00, 0xFFFFFFFD);
    wr32(0x04, 5);
    wr32(0x30, 0x1 | 0x4 | 0x200);
    ticalcce_timer_advance(&t, 2, 48000000);
    CHECK_EQ(rd32(0x00), 0xFFFFFFFF);
    CHECK_EQ(rd32(0x34), 0);
    ticalcce_timer_advance(&t, 1, 48000000);
    CHECK_EQ(rd32(0x00), 5);
    CHECK_EQ(rd32(0x34), 4);
}

TEST(ce_timer_disabled_timer_holds_its_counter)
{
    ticalcce_timer_init(&t);
    wr32(0x00, 77);
    ticalcce_timer_advance(&t, 1000, 6000000);
    CHECK_EQ(rd32(0x00), 77);
}

TEST(ce_timers_are_independent)
{
    ticalcce_timer_init(&t);
    wr32(0x00, 2);
    wr32(0x04, 2);
    wr32(0x10, 100);
    wr32(0x14, 100);
    wr32(0x30, 0x1 | 0x4 | 0x8);
    ticalcce_timer_advance(&t, 2, 48000000);
    CHECK(ticalcce_timer_line(&t, 0));
    CHECK(!ticalcce_timer_line(&t, 1));
    CHECK_EQ(rd32(0x10), 98);
}

TEST(ce_timer_many_periods_in_one_advance)
{
    ticalcce_timer_init(&t);
    far_matches(0);
    wr32(0x00, 4);
    wr32(0x04, 4);
    wr32(0x30, 0x1 | 0x4);
    ticalcce_timer_advance(&t, 1000003, 48000000);
    CHECK_EQ(rd32(0x00), 1);
    CHECK_EQ(rd32(0x34), 4);
}
