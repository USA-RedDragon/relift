/**
 * @file ticalcce_spi_test.c
 * @brief The CE SPI controller and the panel commands it carries. Expected values from WikiTI
 * 84PCE:Ports:D000 and 84PCE:LCD Controller (command list, 9-bit frames, 3-bit entries).
 */
#include "runner.h"
#include "ticalcce_spi.h"

static ticalcce_spi s;

static uint32_t rd32(unsigned off)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; i++)
        v |= (uint32_t)ticalcce_spi_read(&s, off + i) << (8 * i);
    return v;
}

static void wr32(unsigned off, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        ticalcce_spi_write(&s, off + i, (uint8_t)(v >> (8 * i)));
}

static void push_frame(unsigned frame9)
{
    for (int i = 2; i >= 0; i--)
        ticalcce_spi_write(&s, 0x18, (uint8_t)((frame9 >> (3 * i)) & 7));
}

static void send(const unsigned *frames, unsigned n)
{
    wr32(0x08, 0x101);
    for (unsigned i = 0; i < n; i++) {
        push_frame(frames[i]);
        ticalcce_spi_advance(&s, 24000000, 24000000);
    }
}

TEST(ce_spi_register_defaults)
{
    ticalcce_spi_init(&s);
    CHECK_EQ(rd32(0x00), 0x182B);
    CHECK_EQ(rd32(0x04), 0x0002000B);
    CHECK_EQ(rd32(0x08), 0x10C);
    CHECK_EQ(rd32(0x10), 0x21);
    CHECK_EQ(rd32(0x60), 0x00012100);
    CHECK_EQ(rd32(0x64), 0x0E0F0F1F);
    CHECK_EQ(rd32(0x1C), 0x0E0F0F1F);
    CHECK_EQ(rd32(0x0C), 2);
}

TEST(ce_spi_registers_keep_their_documented_widths)
{
    ticalcce_spi_init(&s);
    wr32(0x00, 0xFFFFFFFF);
    CHECK_EQ(rd32(0x00), 0xFFFF);
    wr32(0x04, 0xFFFFFFFF);
    CHECK_EQ(rd32(0x04), 0x007FFFFF);
    wr32(0x10, 0xFFFFFFFF);
    CHECK_EQ(rd32(0x10), 0x0001FFBF);
}

TEST(ce_spi_fifo_counts_show_in_status_bits_12_to_16)
{
    ticalcce_spi_init(&s);
    push_frame(0x036);
    CHECK_EQ((rd32(0x0C) >> 12) & 0x1F, 3);
    for (int i = 0; i < 13; i++)
        ticalcce_spi_write(&s, 0x18, 1);
    CHECK_EQ(rd32(0x0C) & 2, 0);
    ticalcce_spi_write(&s, 0x18, 1);
    CHECK_EQ((rd32(0x0C) >> 12) & 0x1F, 16);
    wr32(0x08, 8);
    CHECK_EQ((rd32(0x0C) >> 12) & 0x1F, 0);
    CHECK_EQ(rd32(0x0C) & 2, 2);
}

TEST(ce_spi_command_frame_is_a_zero_bit_then_the_byte)
{
    ticalcce_spi_init(&s);
    unsigned f[] = {0x029};
    send(f, 1);
    CHECK(s.panel.display_on);
    unsigned g[] = {0x028};
    send(g, 1);
    CHECK(!s.panel.display_on);
    CHECK_EQ(s.panel.commands, 2);
}

TEST(ce_spi_transfer_needs_chip_select_and_send_enable)
{
    ticalcce_spi_init(&s);
    wr32(0x08, 0x100);
    push_frame(0x029);
    ticalcce_spi_advance(&s, 24000000, 24000000);
    CHECK(!s.panel.display_on);
    wr32(0x08, 0x101);
    ticalcce_spi_advance(&s, 24000000, 24000000);
    CHECK(s.panel.display_on);
}

TEST(ce_spi_entry_time_is_bits_times_divider_base_clocks)
{
    ticalcce_spi_init(&s);
    wr32(0x08, 0x101);
    push_frame(0x029);
    ticalcce_spi_advance(&s, 3 * 36 - 1 - 36, 24000000);
    CHECK(!s.panel.display_on);
    ticalcce_spi_advance(&s, 1 + 36, 24000000);
    CHECK(s.panel.display_on);
    CHECK_EQ((rd32(0x0C) >> 12) & 0x1F, 0);
}

TEST(ce_spi_sleep_out_inversion_and_reset_commands)
{
    ticalcce_spi_init(&s);
    CHECK(s.panel.sleeping);
    unsigned a[] = {0x011, 0x021};
    send(a, 2);
    CHECK(!s.panel.sleeping);
    CHECK(s.panel.inverted);
    unsigned b[] = {0x029, 0x001};
    send(b, 2);
    CHECK(s.panel.sleeping);
    CHECK(!s.panel.display_on);
}

TEST(ce_spi_window_commands_take_big_endian_words)
{
    ticalcce_spi_init(&s);
    unsigned f[] = {0x02A, 0x100, 0x110, 0x101, 0x13F, 0x02B, 0x100, 0x105, 0x100, 0x1EF};
    send(f, 10);
    CHECK_EQ(s.panel.column[0], 0x10);
    CHECK_EQ(s.panel.column[1], 0x13F);
    CHECK_EQ(s.panel.row[0], 5);
    CHECK_EQ(s.panel.row[1], 0xEF);
}

TEST(ce_spi_memory_access_and_pixel_format_commands)
{
    ticalcce_spi_init(&s);
    unsigned f[] = {0x036, 0x1C0, 0x03A, 0x155};
    send(f, 4);
    CHECK_EQ(s.panel.madctl, 0xC0);
    CHECK_EQ(s.panel.pixel_format, 0x55);
}

TEST(ce_spi_log_keeps_commands_with_their_parameters)
{
    ticalcce_spi_init(&s);
    unsigned f[] = {0x0B2, 0x10C, 0x10C, 0x100};
    send(f, 4);
    const ticalcce_spi_cmd *c = &s.panel.log[0];
    CHECK_EQ(c->command, 0xB2);
    CHECK_EQ(c->count, 3);
    CHECK_EQ(c->param[0], 0x0C);
    CHECK_EQ(c->param[2], 0x00);
}

TEST(ce_spi_send_fifo_threshold_interrupt)
{
    ticalcce_spi_init(&s);
    wr32(0x10, 0x8 | 1u << 12);
    wr32(0x08, 0x101);
    push_frame(0x029);
    ticalcce_spi_advance(&s, 24000000, 24000000);
    CHECK(ticalcce_spi_line(&s));
    CHECK_EQ(rd32(0x14) & 8, 8);
    wr32(0x10, 0);
    CHECK(!ticalcce_spi_line(&s));
}

TEST(ce_spi_receive_never_queues_data)
{
    ticalcce_spi_init(&s);
    wr32(0x08, 0x181);
    ticalcce_spi_advance(&s, 24000000, 24000000);
    CHECK_EQ(rd32(0x18), 0);
    CHECK_EQ((rd32(0x0C) >> 4) & 0x1F, 0);
}
