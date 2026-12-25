/**
 * @file ticalc68_rtc_test.c
 * @brief The hardware 2+ clock. Expected values from J89hw.txt, ports
 * 700014 and 70001F.
 */
#include "runner.h"
#include "ticalc68_rtc.h"

static ticalc68_rtc r;

TEST(the_value_steps_once_every_8192_seconds)
{
    ticalc68_rtc_init(&r, 2);
    uint64_t step = 8192ull * 12000000ull;
    ticalc68_rtc_advance(&r, step - 1, true);
    CHECK_EQ(ticalc68_rtc_read(&r, 1), 0);
    ticalc68_rtc_advance(&r, 1, true);
    CHECK_EQ(ticalc68_rtc_read(&r, 1), 1);
    ticalc68_rtc_advance(&r, 255 * step, true);
    CHECK_EQ(ticalc68_rtc_read(&r, 0), 1);
    CHECK_EQ(ticalc68_rtc_read(&r, 1), 0);
}

TEST(a_stopped_clock_keeps_its_value_and_its_remainder)
{
    ticalc68_rtc_init(&r, 3);
    uint64_t step = 8192ull * 12000000ull;
    ticalc68_rtc_advance(&r, step / 2, true);
    ticalc68_rtc_advance(&r, 10 * step, false);
    CHECK_EQ(ticalc68_rtc_read(&r, 1), 0);
    ticalc68_rtc_advance(&r, step / 2, true);
    CHECK_EQ(ticalc68_rtc_read(&r, 1), 1);
}

TEST(hw2_counts_at_12_mhz_clocks)
{
    ticalc68_rtc_init(&r, 2);
    ticalc68_rtc_advance(&r, 8192ull * 10000000ull, true);
    CHECK_EQ(ticalc68_rtc_read(&r, 1), 0);
}

TEST(bytes_write_independently_and_wrap_at_16_bits)
{
    ticalc68_rtc_init(&r, 2);
    ticalc68_rtc_write(&r, 0, 0xFF);
    ticalc68_rtc_write(&r, 1, 0xFF);
    CHECK_EQ(ticalc68_rtc_read(&r, 0), 0xFF);
    ticalc68_rtc_advance(&r, 8192ull * 12000000ull, true);
    CHECK_EQ(ticalc68_rtc_read(&r, 0), 0);
    CHECK_EQ(ticalc68_rtc_read(&r, 1), 0);
}
