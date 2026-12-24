/**
 * @file mdio_test.c
 * @brief The I/O chip: the version register, unconnected ports, the
 * 3-button pad's two TH halves, the 6-button pad's count, its ID read,
 * its extra buttons and its timeout, and the opposite-direction latch.
 * Expected values follow ares md/controller.
 */
#include "runner.h"
#include "mdio.h"

static md_io io;

static void boot(void) { md_io_reset(&io, 53693175u, true, false, true, false); }

static uint8_t th(uint64_t now, unsigned port, bool high)
{
    md_io_write(&io, now, 1 + port, high ? 0x40 : 0x00);
    return md_io_read(&io, now, 1 + port);
}

TEST(md_io_version_register_reports_region_pal_expansion_and_model)
{
    md_io_reset(&io, 53693175u, true, false, true, false);
    CHECK_EQ(md_io_read(&io, 0, 0), 0xA0);
    md_io_reset(&io, 53203424u, true, true, true, true);
    CHECK_EQ(md_io_read(&io, 0, 0), 0xE1);
    md_io_reset(&io, 53693175u, false, false, false, false);
    CHECK_EQ(md_io_read(&io, 0, 0), 0x00);
}

TEST(md_io_unconnected_port_reads_pulled_up_lines_and_the_latch_where_output)
{
    boot();
    CHECK_EQ(md_io_read(&io, 0, 1), 0x7F);
    md_io_write(&io, 0, 4, 0x40);
    md_io_write(&io, 0, 1, 0x00);
    CHECK_EQ(md_io_read(&io, 0, 1), 0x3F);
    CHECK_EQ(md_io_read(&io, 0, 4), 0x40);
    md_io_write(&io, 0, 1, 0x80);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x80, 0x80);
    CHECK_EQ(md_io_read(&io, 0, 7), 0xFF);
    CHECK_EQ(md_io_read(&io, 0, 8), 0x00);
    md_io_write(&io, 0, 9, 0xFF);
    CHECK_EQ(md_io_read(&io, 0, 9), 0xF8);
}

TEST(md_io_three_button_pad_reads_both_halves_of_th)
{
    boot();
    md_io_connect(&io, 0, MD_IO_PAD3);
    md_io_write(&io, 0, 4, 0x40);
    md_io_set_buttons(&io, 0, MD_PAD_UP | MD_PAD_A | MD_PAD_C);
    CHECK_EQ(th(0, 0, true), 0x40 | 0x1E);
    CHECK_EQ(th(0, 0, false), 0x22);
    md_io_set_buttons(&io, 0, MD_PAD_START | MD_PAD_LEFT | MD_PAD_B);
    CHECK_EQ(th(0, 0, false), 0x13);
    CHECK_EQ(th(0, 0, true), 0x40 | 0x2B);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(th(0, 0, false), 0x13);
        CHECK_EQ(th(0, 0, true), 0x6B);
    }
}

TEST(md_io_six_button_pad_counts_th_rises_and_reports_its_id_and_extra_buttons)
{
    boot();
    md_io_connect(&io, 1, MD_IO_PAD6);
    md_io_write(&io, 0, 5, 0x40);
    md_io_set_buttons(&io, 1, MD_PAD_X | MD_PAD_MODE | MD_PAD_RIGHT | MD_PAD_A);
    uint64_t t = 1000;
    CHECK_EQ(th(t, 1, true), 0x40 | 0x37);
    CHECK_EQ(th(t, 1, false), 0x03 | 0x20);
    CHECK_EQ(th(t, 1, true), 0x77);
    CHECK_EQ(th(t, 1, false), 0x23);
    CHECK_EQ(th(t, 1, true), 0x77);
    CHECK_EQ(th(t, 1, false), 0x20);
    CHECK_EQ(th(t, 1, true), 0x40 | 0x30 | 0x03);
    CHECK_EQ(th(t, 1, false), 0x2F);
    CHECK_EQ(th(t, 1, true), 0x77);
    CHECK_EQ(th(t, 1, false), 0x23);
}

TEST(md_io_six_button_pad_count_resets_after_its_timeout)
{
    boot();
    md_io_connect(&io, 0, MD_IO_PAD6);
    md_io_write(&io, 0, 4, 0x40);
    md_io_set_buttons(&io, 0, MD_PAD_Z);
    uint64_t t = 0;
    th(t, 0, false);
    th(t, 0, true);
    th(t, 0, false);
    th(t, 0, true);
    CHECK_EQ(io.port[0].counter, 2);
    uint64_t limit = (uint64_t)53693175u * MD_IO_PAD6_TIMEOUT_US / 1000000u;
    CHECK_EQ(th(t + limit - 1, 0, false), 0x30);
    CHECK_EQ(io.port[0].counter, 2);
    CHECK_EQ(md_io_read(&io, limit, 1), 0x33);
    CHECK_EQ(io.port[0].counter, 0);
    CHECK_EQ(th(limit, 0, true), 0x7F);
    CHECK_EQ(io.port[0].counter, 1);
}

TEST(md_io_opposite_directions_swap_once_while_both_held)
{
    boot();
    md_io_connect(&io, 0, MD_IO_PAD3);
    md_io_write(&io, 0, 4, 0x40);
    md_io_set_buttons(&io, 0, MD_PAD_UP);
    CHECK_EQ(th(0, 0, true) & 0x03, 0x02);
    md_io_set_buttons(&io, 0, MD_PAD_UP | MD_PAD_DOWN);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x03, 0x01);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x03, 0x01);
    md_io_set_buttons(&io, 0, 0);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x03, 0x03);
}
