/**
 * @file ticalcce_wdt_test.c
 * @brief The CE watchdog. Expected values from WikiTI 84PCE:Ports:6000 (registers and Detailed Operation).
 */
#include "runner.h"
#include "ticalcce_wdt.h"

static ticalcce_wdt w;

static void wr32(unsigned off, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        ticalcce_wdt_write(&w, off + i, (uint8_t)(v >> (8 * i)));
}

static uint32_t rd32(unsigned off)
{
    return (uint32_t)ticalcce_wdt_read(&w, off) | (uint32_t)ticalcce_wdt_read(&w, off + 1) << 8 | (uint32_t)ticalcce_wdt_read(&w, off + 2) << 16 | (uint32_t)ticalcce_wdt_read(&w, off + 3) << 24;
}

static void start(uint32_t load, uint8_t width, uint8_t control)
{
    ticalcce_wdt_init(&w);
    ticalcce_wdt_write(&w, 0x0C, 0);
    ticalcce_wdt_write(&w, 0x14, 0);
    wr32(0x04, load);
    ticalcce_wdt_write(&w, 0x08, 0xB9);
    ticalcce_wdt_write(&w, 0x18, 0);
    if (width)
        ticalcce_wdt_write(&w, 0x18, width);
    ticalcce_wdt_write(&w, 0x0C, control);
}

TEST(ce_wdt_revision_and_load_register)
{
    ticalcce_wdt_init(&w);
    CHECK_EQ(rd32(0x1C), 0x00010602);
    wr32(0x04, 0xA1B2C3D4);
    CHECK_EQ(rd32(0x04), 0xA1B2C3D4);
}

TEST(ce_wdt_reload_register_needs_b9)
{
    ticalcce_wdt_init(&w);
    wr32(0x04, 100);
    ticalcce_wdt_write(&w, 0x08, 0x55);
    CHECK_EQ(rd32(0x00), 0);
    ticalcce_wdt_write(&w, 0x08, 0xB9);
    CHECK_EQ(rd32(0x00), 100);
}

TEST(ce_wdt_counts_down_cpu_cycles_then_sets_the_status_bit_one_cycle_after_zero)
{
    start(10, 0, 0x01);
    CHECK_EQ(rd32(0x00), 10);
    ticalcce_wdt_advance(&w, 10, 48000000);
    CHECK_EQ(rd32(0x00), 0);
    CHECK_EQ(rd32(0x10), 0);
    ticalcce_wdt_advance(&w, 1, 48000000);
    CHECK_EQ(rd32(0x10), 1);
    CHECK_EQ(rd32(0x00), 10);
}

TEST(ce_wdt_period_is_load_plus_1_plus_pulse_width_plus_1)
{
    start(10, 4, 0x01);
    ticalcce_wdt_advance(&w, 11, 48000000);
    CHECK_EQ(rd32(0x10), 1);
    ticalcce_wdt_write(&w, 0x14, 0);
    CHECK_EQ(rd32(0x10), 0);
    ticalcce_wdt_advance(&w, 5, 48000000);
    CHECK_EQ(rd32(0x00), 10);
    ticalcce_wdt_advance(&w, 10, 48000000);
    CHECK_EQ(rd32(0x10), 0);
    ticalcce_wdt_advance(&w, 1, 48000000);
    CHECK_EQ(rd32(0x10), 1);
}

TEST(ce_wdt_counter_holds_in_pulse_mode)
{
    start(10, 4, 0x01);
    ticalcce_wdt_advance(&w, 11, 48000000);
    ticalcce_wdt_advance(&w, 2, 48000000);
    CHECK_EQ(rd32(0x00), 10);
    CHECK_EQ(ticalcce_wdt_read(&w, 0x18), 2);
}

TEST(ce_wdt_reset_and_nmi_requests_come_with_the_pulse)
{
    start(3, 0, 0x01 | 0x02 | 0x04);
    ticalcce_wdt_advance(&w, 3, 48000000);
    CHECK_EQ(ticalcce_wdt_take(&w), 0);
    ticalcce_wdt_advance(&w, 1, 48000000);
    CHECK_EQ(ticalcce_wdt_take(&w), TICALCCE_WDT_RESET | TICALCCE_WDT_NMI);
    CHECK_EQ(ticalcce_wdt_take(&w), 0);
}

TEST(ce_wdt_no_signal_without_the_enable_bits)
{
    start(3, 0, 0x01);
    ticalcce_wdt_advance(&w, 100, 48000000);
    CHECK_EQ(ticalcce_wdt_take(&w), 0);
}

TEST(ce_wdt_stopped_timer_does_not_count)
{
    start(10, 0, 0x00);
    ticalcce_wdt_advance(&w, 1000, 48000000);
    CHECK_EQ(rd32(0x00), 10);
}

TEST(ce_wdt_crystal_clock_counts_32768_hz_ticks)
{
    start(100, 0, 0x01 | 0x10);
    ticalcce_wdt_advance(&w, 14648, 48000000);
    CHECK_EQ(rd32(0x00), 91);
    ticalcce_wdt_advance(&w, 1, 48000000);
    CHECK_EQ(rd32(0x00), 90);
}

TEST(ce_wdt_init_order_leaves_no_pulse_pending)
{
    ticalcce_wdt_init(&w);
    ticalcce_wdt_write(&w, 0x0C, 0);
    ticalcce_wdt_write(&w, 0x14, 0);
    wr32(0x04, 50);
    ticalcce_wdt_write(&w, 0x08, 0xB9);
    ticalcce_wdt_write(&w, 0x18, 0);
    ticalcce_wdt_write(&w, 0x0C, 1);
    ticalcce_wdt_advance(&w, 40, 48000000);
    CHECK_EQ(rd32(0x00), 10);
    CHECK_EQ(rd32(0x10), 0);
}
