/**
 * @file link_test.c
 * @brief Link port, receive assist and link assist. Expected values from
 * WikiTI 83Plus:Ports:00, 08, 09, 0A, 0D.
 */
#include "runner.h"
#include "ticalc_link.h"

static ticalc_link k;

TEST(idle_lines_read_high)
{
    ticalc_link_init(&k, TICALC_84PSE);
    CHECK_EQ(ticalc_link_read(&k), 0x03);
}

TEST(a_write_pulls_lines_low_and_bits_4_5_read_back)
{
    ticalc_link_init(&k, TICALC_84PSE);
    ticalc_link_write(&k, 0x01);
    CHECK_EQ(ticalc_link_read(&k), 0x12);
    ticalc_link_write(&k, 0x03);
    CHECK_EQ(ticalc_link_read(&k), 0x30);
}

TEST(a_line_reads_high_only_when_both_ends_release_it)
{
    ticalc_link_init(&k, TICALC_84PSE);
    CHECK(ticalc_link_set_remote(&k, 0x02));
    CHECK_EQ(ticalc_link_read(&k), 0x01);
    ticalc_link_write(&k, 0x02);
    CHECK_EQ(ticalc_link_read(&k) & 3, 1);
    ticalc_link_set_remote(&k, 0x00);
    CHECK_EQ(ticalc_link_read(&k) & 3, 1);
    CHECK_EQ(ticalc_link_lines(&k), 0x01);
}

TEST(basic_receive_assist_sets_bit_3_until_port_05_is_read)
{
    ticalc_link_init(&k, TICALC_83P);
    CHECK(!ticalc_link_deliver83(&k, 0x42));
    ticalc_link_write(&k, 0x04);
    CHECK_EQ(ticalc_link_read(&k) & 0x04, 0x04);
    CHECK(ticalc_link_deliver83(&k, 0x42));
    CHECK_EQ(ticalc_link_read(&k) & 0x08, 0x08);
    CHECK_EQ(ticalc_link_read_assist83(&k), 0x42);
    CHECK_EQ(ticalc_link_read(&k) & 0x08, 0);
}

TEST(assist_starts_ready_to_send_with_the_interrupt_flag_masked)
{
    ticalc_link_init(&k, TICALC_84PSE);
    CHECK_EQ(ticalc_link_assist_read(&k, 0x09), 0x20);
    ticalc_link_assist_write(&k, 0x08, 0x02);
    CHECK_EQ(ticalc_link_assist_read(&k, 0x09), 0x22);
}

TEST(sending_a_byte_clears_ready_until_the_host_takes_it)
{
    uint8_t v;
    ticalc_link_init(&k, TICALC_84PSE);
    ticalc_link_assist_write(&k, 0x0D, 0x5A);
    CHECK_EQ(ticalc_link_assist_read(&k, 0x09) & 0xA0, 0x80);
    CHECK(ticalc_link_take_tx(&k, &v));
    CHECK_EQ(v, 0x5A);
    CHECK_EQ(ticalc_link_assist_read(&k, 0x09) & 0xA0, 0x20);
    CHECK(!ticalc_link_take_tx(&k, &v));
}

TEST(receive_interrupt_needs_bit_0_and_reading_0a_acknowledges)
{
    ticalc_link_init(&k, TICALC_84PSE);
    ticalc_link_assist_write(&k, 0x08, 0x01);
    CHECK(ticalc_link_deliver(&k, 0x99));
    CHECK(ticalc_link_assist_irq(&k));
    CHECK_EQ(ticalc_link_assist_read(&k, 0x09) & 0x11, 0x11);
    CHECK_EQ(ticalc_link_assist_read(&k, 0x0A), 0x99);
    CHECK(!ticalc_link_assist_irq(&k));
    CHECK_EQ(ticalc_link_assist_read(&k, 0x09) & 0x11, 0);
}

TEST(second_byte_is_refused_until_the_first_is_read)
{
    ticalc_link_init(&k, TICALC_84PSE);
    CHECK(ticalc_link_deliver(&k, 1));
    CHECK(!ticalc_link_deliver(&k, 2));
    CHECK_EQ(ticalc_link_assist_read(&k, 0x0A), 1);
    CHECK(ticalc_link_deliver(&k, 2));
}

TEST(disabled_assist_refuses_bytes_and_rates_store_per_speed)
{
    ticalc_link_init(&k, TICALC_84PSE);
    ticalc_link_assist_write(&k, 0x08, 0x80);
    CHECK(!ticalc_link_deliver(&k, 1));
    ticalc_link_assist_write(&k, 0x0B, 0x33);
    CHECK_EQ(ticalc_link_assist_read(&k, 0x0B), 0);
    CHECK_EQ(k.s.rate[2], 0x33);
}
