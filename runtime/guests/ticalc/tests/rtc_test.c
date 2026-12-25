/**
 * @file rtc_test.c
 * @brief The TI-84 Plus clock. Expected values from WikiTI 83Plus:Ports:40,
 * 41 and 45.
 */
#include "runner.h"
#include "ticalc_rtc.h"

static ticalc_rtc r;

static void set_time(uint32_t t)
{
    for (int i = 0; i < 4; i++)
        ticalc_rtc_write(&r, (uint8_t)(0x41 + i), (uint8_t)(t >> (8 * i)));
    ticalc_rtc_write(&r, 0x40, 0x01);
    ticalc_rtc_write(&r, 0x40, 0x03);
}

TEST(clock_off_reads_zero)
{
    ticalc_rtc_init(&r);
    ticalc_rtc_write(&r, 0x41, 0x55);
    ticalc_rtc_advance(&r, 100000);
    CHECK_EQ(ticalc_rtc_read(&r, 0x45), 0);
    CHECK_EQ(ticalc_rtc_read(&r, 0x41), 0x55);
}

TEST(set_copies_registers_on_a_0_to_1_change_of_bit_1)
{
    ticalc_rtc_init(&r);
    set_time(0x01020304);
    CHECK_EQ(ticalc_rtc_read(&r, 0x45), 0x04);
    CHECK_EQ(ticalc_rtc_read(&r, 0x46), 0x03);
    CHECK_EQ(ticalc_rtc_read(&r, 0x47), 0x02);
    CHECK_EQ(ticalc_rtc_read(&r, 0x48), 0x01);
    ticalc_rtc_write(&r, 0x41, 0xFF);
    ticalc_rtc_write(&r, 0x40, 0x03);
    CHECK_EQ(ticalc_rtc_read(&r, 0x45), 0x04);
    ticalc_rtc_write(&r, 0x40, 0x01);
    ticalc_rtc_write(&r, 0x40, 0x03);
    CHECK_EQ(ticalc_rtc_read(&r, 0x45), 0xFF);
}

TEST(counts_seconds_of_32768_crystal_ticks)
{
    ticalc_rtc_init(&r);
    set_time(100);
    ticalc_rtc_advance(&r, 32767);
    CHECK_EQ(ticalc_rtc_read(&r, 0x45), 100);
    ticalc_rtc_advance(&r, 1);
    CHECK_EQ(ticalc_rtc_read(&r, 0x45), 101);
}

TEST(writes_to_45_to_48_are_ignored_and_40_reads_back)
{
    ticalc_rtc_init(&r);
    set_time(7);
    ticalc_rtc_write(&r, 0x45, 0x99);
    CHECK_EQ(ticalc_rtc_read(&r, 0x45), 7);
    CHECK_EQ(ticalc_rtc_read(&r, 0x40), 3);
}
