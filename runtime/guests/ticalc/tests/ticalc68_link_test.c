/**
 * @file ticalc68_link_test.c
 * @brief The 68000 link port. Expected values from J89hw.txt and WikiTI
 * 68k:Ports:60000C, :60000D, :60000E, :60000F.
 */
#include "runner.h"
#include "ticalc68_link.h"

static ticalc68_link k;

TEST(idle_control_is_8d_and_the_transmit_buffer_reads_empty)
{
    ticalc68_link_init(&k);
    CHECK_EQ(ticalc68_link_ctl_read(&k), 0x8D);
    CHECK_EQ(ticalc68_link_status_read(&k), 0x42);
    CHECK(!ticalc68_link_irq(&k));
}

TEST(a_received_byte_sets_status_5_and_reading_the_data_port_acknowledges)
{
    ticalc68_link_init(&k);
    ticalc68_link_ctl_write(&k, 0x81);
    CHECK(ticalc68_link_deliver(&k, 0x5A));
    CHECK(ticalc68_link_irq(&k));
    CHECK_EQ(ticalc68_link_status_read(&k), 0x7E);
    CHECK(!ticalc68_link_deliver(&k, 0x5B));
    CHECK_EQ(ticalc68_link_data_read(&k), 0x5A);
    CHECK(!ticalc68_link_irq(&k));
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x30, 0);
}

TEST(a_written_byte_fills_the_transmit_buffer_until_it_is_taken)
{
    uint8_t b = 0;
    ticalc68_link_init(&k);
    ticalc68_link_ctl_write(&k, 0x83);
    CHECK(ticalc68_link_irq(&k));
    ticalc68_link_data_write(&k, 0x33);
    CHECK(!ticalc68_link_irq(&k));
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x40, 0);
    ticalc68_link_data_write(&k, 0x44);
    CHECK(ticalc68_link_take_tx(&k, &b));
    CHECK_EQ(b, 0x33);
    CHECK(ticalc68_link_irq(&k));
    CHECK(!ticalc68_link_take_tx(&k, &b));
    ticalc68_link_ctl_write(&k, 0x81);
    CHECK(!ticalc68_link_irq(&k));
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x40, 0x40);
}

TEST(clearing_control_bit_6_enables_and_setting_it_disables_the_byte_hardware)
{
    ticalc68_link_init(&k);
    ticalc68_link_ctl_write(&k, 0xC3);
    CHECK(!ticalc68_link_deliver(&k, 1));
    CHECK(!ticalc68_link_irq(&k));
    ticalc68_link_ctl_write(&k, 0x83);
    CHECK(ticalc68_link_irq(&k));
    CHECK(ticalc68_link_deliver(&k, 1));
}

TEST(activity_interrupts_are_acknowledged_by_reading_the_control_port)
{
    ticalc68_link_init(&k);
    ticalc68_link_ctl_write(&k, 0x84);
    ticalc68_link_set_remote(&k, 1);
    CHECK(ticalc68_link_irq(&k));
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x1C, 0x1C);
    CHECK_EQ(ticalc68_link_ctl_read(&k), 0x84);
    CHECK(!ticalc68_link_irq(&k));
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x0C, 0);
    ticalc68_link_set_remote(&k, 1);
    CHECK(!ticalc68_link_irq(&k));
}

TEST(an_error_shows_in_bit_7_and_the_e0_8d_sequence_resets_the_link)
{
    ticalc68_link_init(&k);
    ticalc68_link_ctl_write(&k, 0x88);
    ticalc68_link_set_error(&k);
    CHECK(ticalc68_link_irq(&k));
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x80, 0x80);
    ticalc68_link_ctl_write(&k, 0x8D);
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x80, 0x80);
    ticalc68_link_ctl_write(&k, 0xE0);
    ticalc68_link_ctl_write(&k, 0x8D);
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x80, 0);
    ticalc68_link_data_write(&k, 5);
    ticalc68_link_deliver(&k, 6);
    ticalc68_link_ctl_write(&k, 0xE0);
    ticalc68_link_ctl_write(&k, 0x8D);
    CHECK_EQ(ticalc68_link_status_read(&k) & 0x60, 0x40);
}

TEST(direct_access_pulls_the_wires_and_reads_them_live_in_bits_3_and_2)
{
    ticalc68_link_init(&k);
    CHECK_EQ(ticalc68_link_direct_read(&k), 0x00);
    ticalc68_link_direct_write(&k, 0x01);
    CHECK_EQ(ticalc68_link_direct_read(&k), 0x05);
    CHECK_EQ(ticalc_link_lines(&k.wires), 0x02);
    ticalc68_link_direct_write(&k, 0x00);
    ticalc68_link_set_remote(&k, 2);
    CHECK_EQ(ticalc68_link_direct_read(&k), 0x08);
    ticalc68_link_direct_write(&k, 0x02);
    CHECK_EQ(ticalc68_link_direct_read(&k), 0x0A);
}
