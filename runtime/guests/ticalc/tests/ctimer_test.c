/**
 * @file ctimer_test.c
 * @brief Crystal timers. Expected values from WikiTI 83Plus:Ports:30 and
 * :2D, including its cycle-behavior section and example (8 Hz, 16 ticks).
 */
#include "runner.h"
#include "ticalc_ctimer.h"

static ticalc_ctimer c;

static void start(uint8_t sel, uint8_t loop, uint8_t count)
{
    ticalc_ctimer_init(&c);
    ticalc_ctimer_write(&c, 0x30, sel);
    ticalc_ctimer_write(&c, 0x31, loop);
    ticalc_ctimer_write(&c, 0x32, count);
}

TEST(example_8hz_16_ticks_sets_bit_5_after_16_ticks_of_4096_crystal_ticks)
{
    start(0x47, 0, 16);
    ticalc_ctimer_advance(&c, 0, 16 * 4096 - 1, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0);
    ticalc_ctimer_advance(&c, 0, 1, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
}

TEST(crystal_divisors_match_the_frequency_table)
{
    uint8_t sel[8] = {0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47};
    uint32_t div[8] = {3, 33, 328, 3277, 1, 16, 256, 4096};
    for (int i = 0; i < 8; i++) {
        start(sel[i], 0, 1);
        ticalc_ctimer_advance(&c, 0, div[i] - 1, 1);
        CHECK_EQ(ticalc_ctimer_flags(&c), 0);
        ticalc_ctimer_advance(&c, 0, 1, 1);
        CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
    }
}

TEST(cpu_clock_divisors)
{
    uint8_t sel[7] = {0x80, 0x81, 0x82, 0x84, 0x88, 0x90, 0xA0};
    uint32_t div[7] = {1, 2, 4, 8, 16, 32, 64};
    for (int i = 0; i < 7; i++) {
        start(sel[i], 0, 3);
        ticalc_ctimer_advance(&c, 3 * div[i] - 1, 99999, 1);
        CHECK_EQ(ticalc_ctimer_flags(&c), 0);
        ticalc_ctimer_advance(&c, 1, 0, 1);
        CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
    }
}

TEST(mode_3_applies_the_port_2f_prescaler)
{
    start(0xC0, 0, 2);
    ticalc_ctimer_advance(&c, 5, 0, 3);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0);
    ticalc_ctimer_advance(&c, 1, 0, 3);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
}

TEST(non_looping_timer_stops_with_the_started_value_in_the_counter)
{
    start(0x80, 0x00, 5);
    ticalc_ctimer_advance(&c, 4, 0, 1);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x32), 1);
    ticalc_ctimer_advance(&c, 1, 0, 1);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x32), 5);
    ticalc_ctimer_advance(&c, 100, 0, 1);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x32), 5);
}

TEST(counter_value_0_counts_256_like_djnz)
{
    start(0x80, 0, 0);
    ticalc_ctimer_advance(&c, 255, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0);
    ticalc_ctimer_advance(&c, 1, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
}

TEST(looping_timer_reloads_when_acknowledged_each_cycle)
{
    start(0x80, 0x01, 4);
    ticalc_ctimer_advance(&c, 4, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x32), 4);
    ticalc_ctimer_write(&c, 0x31, 0x01);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x31) & 4, 0);
    ticalc_ctimer_advance(&c, 4, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x31) & 4, 0);
}

TEST(missing_the_acknowledge_sets_overflow_bit_2_and_runs_to_ff)
{
    start(0x80, 0x01, 4);
    ticalc_ctimer_advance(&c, 4, 0, 1);
    ticalc_ctimer_advance(&c, 4, 0, 1);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x31) & 4, 4);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x32), 0);
    ticalc_ctimer_advance(&c, 1, 0, 1);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x32), 0xFF);
}

TEST(expiry_sets_the_flag_without_interrupts_and_the_line_needs_bit_1)
{
    start(0x80, 0x00, 2);
    ticalc_ctimer_advance(&c, 2, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
    CHECK(!ticalc_ctimer_line(&c));
    start(0x80, 0x02, 2);
    ticalc_ctimer_advance(&c, 2, 0, 1);
    CHECK(ticalc_ctimer_line(&c));
    ticalc_ctimer_write(&c, 0x31, 0x00);
    CHECK(!ticalc_ctimer_line(&c));
}

TEST(three_timers_use_their_own_flag_bits)
{
    ticalc_ctimer_init(&c);
    for (uint8_t p = 0x30; p <= 0x36; p += 3) {
        ticalc_ctimer_write(&c, p, 0x80);
        ticalc_ctimer_write(&c, (uint8_t)(p + 1), 0);
        ticalc_ctimer_write(&c, (uint8_t)(p + 2), (uint8_t)(1 + (p - 0x30) / 3));
    }
    ticalc_ctimer_advance(&c, 1, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x20);
    ticalc_ctimer_advance(&c, 1, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0x60);
    ticalc_ctimer_advance(&c, 1, 0, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0xE0);
}

TEST(off_select_never_runs_and_port_2d_keeps_two_bits)
{
    start(0x00, 0, 1);
    ticalc_ctimer_advance(&c, 1000, 1000, 1);
    CHECK_EQ(ticalc_ctimer_flags(&c), 0);
    ticalc_ctimer_write(&c, 0x2D, 0xFF);
    CHECK_EQ(ticalc_ctimer_read(&c, 0x2D), 3);
}
