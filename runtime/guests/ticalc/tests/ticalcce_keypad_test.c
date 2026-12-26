/**
 * @file ticalcce_keypad_test.c
 * @brief The CE keypad scanner. Expected values from WikiTI 84PCE:Ports:A000.
 */
#include "runner.h"
#include "ticalcce_keypad.h"

static ticalcce_keypad k;

static uint16_t row(unsigned r)
{
    return (uint16_t)(ticalcce_keypad_read(&k, 0x10 + 2 * r) | ticalcce_keypad_read(&k, 0x11 + 2 * r) << 8);
}

TEST(ce_keypad_defaults)
{
    ticalcce_keypad_init(&k);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x00), 0x00);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x01), 0x0F);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x02), 0x00);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x03), 0x0F);
    CHECK(!ticalcce_keypad_line(&k));
}

TEST(ce_keypad_key_layout_matches_the_table)
{
    CHECK_EQ(TICALCCE_KEY_GRAPH, 0x10);
    CHECK_EQ(TICALCCE_KEY_DEL, 0x17);
    CHECK_EQ(TICALCCE_KEY_ALPHA, 0x27);
    CHECK_EQ(TICALCCE_KEY_0, 0x30);
    CHECK_EQ(TICALCCE_KEY_NEG, 0x50);
    CHECK_EQ(TICALCCE_KEY_ENTER, 0x60);
    CHECK_EQ(TICALCCE_KEY_UP, 0x73);
}

TEST(ce_keypad_single_scan_reads_the_rows_then_returns_to_idle)
{
    ticalcce_keypad_init(&k);
    ticalcce_keypad_set(&k, TICALCCE_KEY_2ND, true);
    ticalcce_keypad_set(&k, TICALCCE_KEY_ENTER, true);
    ticalcce_keypad_write(&k, 0x00, 2);
    ticalcce_keypad_advance(&k, 1000, 6000000);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x00) & 3, 2);
    CHECK_EQ(row(1), 0);
    ticalcce_keypad_advance(&k, 8 * 0x3C1 + 1000, 6000000);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x00) & 3, 0);
    CHECK_EQ(row(1), 0x20);
    CHECK_EQ(row(6), 0x01);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x08) & 3, 3);
}

TEST(ce_keypad_scan_time_follows_the_cpu_clock)
{
    ticalcce_keypad_init(&k);
    ticalcce_keypad_set(&k, TICALCCE_KEY_DOWN, true);
    ticalcce_keypad_write(&k, 0x00, 2);
    ticalcce_keypad_advance(&k, 8 * 0x3C1 * 8 - 1, 48000000);
    CHECK_EQ(row(7), 0);
    ticalcce_keypad_advance(&k, 1, 48000000);
    CHECK_EQ(row(7), 1);
}

TEST(ce_keypad_continuous_scan_repeats_after_the_gap)
{
    ticalcce_keypad_init(&k);
    ticalcce_keypad_write(&k, 0x00, 3);
    ticalcce_keypad_advance(&k, 8 * 0x3C1, 6000000);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x08) & 1, 1);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x00) & 3, 3);
    ticalcce_keypad_write(&k, 0x08, 7);
    ticalcce_keypad_set(&k, TICALCCE_KEY_1, true);
    ticalcce_keypad_advance(&k, 0xF00 + 8 * 0x3C1, 6000000);
    CHECK_EQ(row(3), 2);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x08) & 3, 3);
}

TEST(ce_keypad_row_count_limits_the_scan)
{
    ticalcce_keypad_init(&k);
    ticalcce_keypad_write(&k, 0x04, 3);
    ticalcce_keypad_set(&k, TICALCCE_KEY_1, true);
    ticalcce_keypad_set(&k, TICALCCE_KEY_GRAPH, true);
    ticalcce_keypad_write(&k, 0x00, 2);
    ticalcce_keypad_advance(&k, 100000, 6000000);
    CHECK_EQ(row(1), 1);
    CHECK_EQ(row(3), 0);
}

TEST(ce_keypad_column_count_clears_later_bits)
{
    ticalcce_keypad_init(&k);
    ticalcce_keypad_write(&k, 0x05, 2);
    ticalcce_keypad_set(&k, TICALCCE_KEY_DEL, true);
    ticalcce_keypad_set(&k, TICALCCE_KEY_GRAPH, true);
    ticalcce_keypad_write(&k, 0x00, 2);
    ticalcce_keypad_advance(&k, 100000, 6000000);
    CHECK_EQ(row(1), 1);
}

TEST(ce_keypad_mode_1_ors_the_masked_rows_and_holds_the_interrupt)
{
    ticalcce_keypad_init(&k);
    ticalcce_keypad_write(&k, 0x0C, 4);
    ticalcce_keypad_write(&k, 0x00, 1);
    CHECK(!ticalcce_keypad_line(&k));
    ticalcce_keypad_set(&k, TICALCCE_KEY_STO, true);
    ticalcce_keypad_set(&k, TICALCCE_KEY_SIN, true);
    CHECK_EQ(row(0), 0x22);
    CHECK_EQ(row(7), 0x22);
    CHECK(ticalcce_keypad_line(&k));
    ticalcce_keypad_write(&k, 0x08, 4);
    CHECK(ticalcce_keypad_line(&k));
    ticalcce_keypad_set(&k, TICALCCE_KEY_STO, false);
    ticalcce_keypad_set(&k, TICALCCE_KEY_SIN, false);
    ticalcce_keypad_write(&k, 0x08, 4);
    CHECK(!ticalcce_keypad_line(&k));
}

TEST(ce_keypad_interrupt_mask_gates_the_line)
{
    ticalcce_keypad_init(&k);
    ticalcce_keypad_write(&k, 0x00, 2);
    ticalcce_keypad_advance(&k, 100000, 6000000);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x08), 1);
    CHECK(!ticalcce_keypad_line(&k));
    ticalcce_keypad_write(&k, 0x0C, 0xFF);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x0C), 7);
    CHECK(ticalcce_keypad_line(&k));
    ticalcce_keypad_write(&k, 0x08, 1);
    CHECK(!ticalcce_keypad_line(&k));
}

TEST(ce_keypad_gpio_registers_keep_20_bits)
{
    ticalcce_keypad_init(&k);
    for (unsigned i = 0; i < 4; i++)
        ticalcce_keypad_write(&k, 0x30 + i, 0xFF);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x30), 0xFF);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x31), 0xFF);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x32), 0x0F);
    CHECK_EQ(ticalcce_keypad_read(&k, 0x33), 0x00);
}
