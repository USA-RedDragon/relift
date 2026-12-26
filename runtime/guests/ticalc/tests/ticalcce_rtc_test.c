/**
 * @file ticalcce_rtc_test.c
 * @brief The CE real-time clock. Expected values from WikiTI 84PCE:Ports:8000.
 */
#include "runner.h"
#include "ticalcce_rtc.h"

static ticalcce_rtc r;

static void load(uint8_t s, uint8_t m, uint8_t h, uint16_t d)
{
    ticalcce_rtc_write(&r, 0x24, s, 48000000);
    ticalcce_rtc_write(&r, 0x28, m, 48000000);
    ticalcce_rtc_write(&r, 0x2C, h, 48000000);
    ticalcce_rtc_write(&r, 0x30, (uint8_t)d, 48000000);
    ticalcce_rtc_write(&r, 0x31, (uint8_t)(d >> 8), 48000000);
    ticalcce_rtc_write(&r, 0x20, 0xC1, 48000000);
}

TEST(ce_rtc_revision)
{
    ticalcce_rtc_init(&r);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x3C), 0x00);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x3D), 0x05);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x3E), 0x01);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x3F), 0x00);
}

TEST(ce_rtc_load_sets_counters_and_latched_registers)
{
    ticalcce_rtc_init(&r);
    load(59, 58, 23, 0x1234);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x00), 59);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x04), 58);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x08), 23);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x0C), 0x34);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x0D), 0x12);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x20) & 0x40, 0);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x34) & 0x20, 0x20);
}

TEST(ce_rtc_ticks_once_a_second_and_carries)
{
    ticalcce_rtc_init(&r);
    load(59, 59, 23, 7);
    ticalcce_rtc_advance(&r, 47999999, 48000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x00), 59);
    ticalcce_rtc_advance(&r, 1, 48000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x00), 0);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x04), 0);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x08), 0);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x0C), 8);
}

TEST(ce_rtc_does_not_tick_when_the_enable_bit_is_clear)
{
    ticalcce_rtc_init(&r);
    ticalcce_rtc_write(&r, 0x20, 0x80, 48000000);
    ticalcce_rtc_advance(&r, 96000000, 48000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x00), 0);
}

TEST(ce_rtc_second_interrupt_needs_its_enable_and_clears_by_writing_one)
{
    ticalcce_rtc_init(&r);
    ticalcce_rtc_write(&r, 0x20, 0x81, 6000000);
    ticalcce_rtc_advance(&r, 6000000, 6000000);
    CHECK(!ticalcce_rtc_line(&r));
    ticalcce_rtc_write(&r, 0x20, 0x83, 6000000);
    ticalcce_rtc_advance(&r, 6000000, 6000000);
    CHECK(ticalcce_rtc_line(&r));
    CHECK_EQ(ticalcce_rtc_read(&r, 0x34), 1);
    ticalcce_rtc_write(&r, 0x34, 1, 6000000);
    CHECK(!ticalcce_rtc_line(&r));
}

TEST(ce_rtc_alarm_matches_time_of_day)
{
    ticalcce_rtc_init(&r);
    ticalcce_rtc_write(&r, 0x10, 3, 6000000);
    ticalcce_rtc_write(&r, 0x14, 0, 6000000);
    ticalcce_rtc_write(&r, 0x18, 0, 6000000);
    ticalcce_rtc_write(&r, 0x20, 0xA1, 6000000);
    ticalcce_rtc_advance(&r, 6000000 * 2, 6000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x34) & 0x10, 0);
    ticalcce_rtc_advance(&r, 6000000, 6000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x34) & 0x10, 0x10);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x10), 3);
}

TEST(ce_rtc_latch_enable_clear_freezes_the_latched_registers)
{
    ticalcce_rtc_init(&r);
    ticalcce_rtc_write(&r, 0x20, 0x01, 6000000);
    ticalcce_rtc_advance(&r, 6000000 * 5, 6000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x00), 0);
    ticalcce_rtc_write(&r, 0x20, 0x81, 6000000);
    ticalcce_rtc_advance(&r, 6000000, 6000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x00), 6);
}

TEST(ce_rtc_grouped_time_word)
{
    ticalcce_rtc_init(&r);
    load(5, 4, 3, 2);
    uint32_t v = (uint32_t)ticalcce_rtc_read(&r, 0x44) | (uint32_t)ticalcce_rtc_read(&r, 0x45) << 8 | (uint32_t)ticalcce_rtc_read(&r, 0x46) << 16 | (uint32_t)ticalcce_rtc_read(&r, 0x47) << 24;
    CHECK_EQ(v, 5u | 4u << 6 | 3u << 12 | 2u << 17);
}

TEST(ce_rtc_load_status_bit_3_stays_set_for_300_microseconds)
{
    ticalcce_rtc_init(&r);
    load(0, 0, 0, 0);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x40) & 8, 8);
    ticalcce_rtc_advance(&r, 14399, 48000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x40) & 8, 8);
    ticalcce_rtc_advance(&r, 1, 48000000);
    CHECK_EQ(ticalcce_rtc_read(&r, 0x40), 0);
}
