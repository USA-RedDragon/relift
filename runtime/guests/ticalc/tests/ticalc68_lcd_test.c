/**
 * @file ticalc68_lcd_test.c
 * @brief The 68000 LCD controller. Expected values from J89hw.txt (ports
 * 600010, 600012, 600015, 60001C, 60001D, 700017, 70001D and the display
 * controller sections).
 */
#include "runner.h"
#include "ticalc68_lcd.h"

static ticalc68_lcd l;
static uint8_t ram[0x40000];
static uint8_t out[30 * 128];

static void up(ticalc68_model model, unsigned hw)
{
    for (uint32_t i = 0; i < sizeof ram; i++)
        ram[i] = 0;
    for (uint32_t i = 0; i < sizeof out; i++)
        out[i] = 0xEE;
    ticalc68_lcd_init(&l, model, hw);
}

TEST(reset_values_match_the_page)
{
    up(TICALC68_89, 1);
    CHECK_EQ(ticalc68_lcd_read(&l, 0x600010), 0x09);
    CHECK_EQ(ticalc68_lcd_read(&l, 0x600011), 0x80);
    CHECK_EQ(ticalc68_lcd_read(&l, 0x600012), 0x31);
    CHECK_EQ(ticalc68_lcd_read(&l, 0x600013), 0x80);
    CHECK_EQ(ticalc68_lcd_read(&l, 0x60001C), 0x21);
    CHECK_EQ(ticalc68_lcd_read(&l, 0x60001D), 0x80);
    CHECK_EQ((uint32_t)l.s.base * 8, 0x4C00);
}

TEST(hw1_frame_reads_ram_at_the_register_address_with_a_30_byte_pitch)
{
    up(TICALC68_89, 1);
    ram[0x4C00] = 0x80;
    ram[0x4C00 + 30] = 0x01;
    ram[0x4C00 + 19] = 0xA5;
    ram[0x4C00 + 20] = 0xFF;
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(ticalc68_lcd_stride(&l), 20);
    CHECK_EQ(out[0], 0x80);
    CHECK_EQ(out[19], 0xA5);
    CHECK_EQ(out[20], 0x01);
    CHECK_EQ(out[20 * 100 - 1], 0);
}

TEST(the_frame_address_register_moves_the_picture)
{
    up(TICALC68_89, 1);
    ram[0x5000] = 0xFF;
    ticalc68_lcd_write(&l, 0x600010, 0x0A);
    ticalc68_lcd_write(&l, 0x600011, 0x00);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0xFF);
}

TEST(the_logical_width_sets_the_row_pitch)
{
    up(TICALC68_89, 1);
    ram[0x4C00 + 8] = 0x55;
    ticalc68_lcd_write(&l, 0x600012, 60);
    CHECK_EQ(ticalc68_lcd_read(&l, 0x600012), 60);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[20], 0x55);
    CHECK_EQ(out[8], 0);
}

TEST(the_92_plus_screen_is_240_by_128)
{
    up(TICALC68_92P, 1);
    ram[0x4C00 + 30 * 127 + 29] = 0x03;
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(ticalc68_lcd_stride(&l), 30);
    CHECK_EQ(out[30 * 128 - 1], 0x03);
    up(TICALC68_V200, 2);
    CHECK_EQ(ticalc68_lcd_stride(&l), 30);
}

TEST(the_panel_is_blank_when_dma_row_sync_or_power_say_so)
{
    up(TICALC68_89, 1);
    ram[0x4C00] = 0xFF;
    ticalc68_lcd_set_dma(&l, false);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0);
    ticalc68_lcd_set_dma(&l, true);
    ticalc68_lcd_write(&l, 0x60001D, 0x90);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0);
    ticalc68_lcd_write(&l, 0x60001D, 0x80);
    ticalc68_lcd_write(&l, 0x60001C, 0x3D);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0);
    ticalc68_lcd_write(&l, 0x60001C, 0x21);
    ticalc68_lcd_frame(&l, ram, false, out);
    CHECK_EQ(out[0], 0);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0xFF);
}

TEST(hw2_frame_comes_from_the_snooped_display_memory_not_ram)
{
    up(TICALC68_92P, 2);
    ram[0x4C00] = 0x12;
    ticalc68_lcd_snoop(&l, 0x4C00 + 3, 0xC3);
    ticalc68_lcd_snoop(&l, 0x4C00 + 30, 0x81);
    ticalc68_lcd_snoop(&l, 0x4BFF, 0xFF);
    ticalc68_lcd_snoop(&l, 0x5C00, 0xFF);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[3], 0xC3);
    CHECK_EQ(out[30], 0x81);
    ticalc68_lcd_snoop_write(&l, 1);
    ticalc68_lcd_snoop(&l, 0x5C00 + 1, 0x77);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[1], 0x77);
    CHECK_EQ(out[3], 0xC3);
    CHECK_EQ(ticalc68_lcd_snoop_read(&l), 1);
}

TEST(hw1_ignores_the_snoop_and_hw2_ignores_the_frame_address_port)
{
    up(TICALC68_89, 1);
    ticalc68_lcd_snoop(&l, 0x4C00, 0xFF);
    CHECK_EQ(l.s.disp[0], 0);
    up(TICALC68_92P, 2);
    ticalc68_lcd_write(&l, 0x600010, 0x0A);
    ticalc68_lcd_snoop(&l, 0x4C00, 0xFF);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0xFF);
}

TEST(hw2_screen_enable_is_bit_1_of_70001d)
{
    up(TICALC68_92P, 2);
    ticalc68_lcd_snoop(&l, 0x4C00, 0xFF);
    CHECK_EQ(ticalc68_lcd_ctl2_read(&l), 0x06);
    ticalc68_lcd_ctl2_write(&l, 0x04);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0);
    ticalc68_lcd_ctl2_write(&l, 0x06);
    ticalc68_lcd_frame(&l, ram, true, out);
    CHECK_EQ(out[0], 0xFF);
}

TEST(contrast_is_4_bits_on_hw1_and_5_bits_on_hw2_with_70001f_bit_0)
{
    up(TICALC68_89, 1);
    ticalc68_lcd_write(&l, 0x60001D, 0x9B);
    CHECK_EQ(ticalc68_lcd_contrast(&l, 0x07), 11);
    up(TICALC68_92P, 2);
    ticalc68_lcd_write(&l, 0x60001D, 0x95);
    CHECK_EQ(ticalc68_lcd_contrast(&l, 0x07), 21);
    CHECK_EQ(ticalc68_lcd_contrast(&l, 0x06), 5);
}

TEST(the_frame_sync_toggles_70001d_bit_7_every_8192_osc2_ticks_by_default)
{
    up(TICALC68_92P, 2);
    ticalc68_lcd_advance(&l, 8191);
    CHECK_EQ(ticalc68_lcd_ctl2_read(&l), 0x06);
    ticalc68_lcd_advance(&l, 1);
    CHECK_EQ(ticalc68_lcd_ctl2_read(&l), 0x86);
    ticalc68_lcd_advance(&l, 8192);
    CHECK_EQ(ticalc68_lcd_ctl2_read(&l), 0x06);
    ticalc68_lcd_write(&l, 0x600013, 0x9C);
    ticalc68_lcd_advance(&l, 100 * 64);
    CHECK_EQ(ticalc68_lcd_ctl2_read(&l), 0x86);
    ticalc68_lcd_write(&l, 0x60001C, 0x3D);
    ticalc68_lcd_advance(&l, 1000000);
    CHECK_EQ(ticalc68_lcd_ctl2_read(&l), 0x86);
}
