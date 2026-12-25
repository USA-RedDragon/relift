/**
 * @file lcd_test.c
 * @brief The T6A04. Expected values from WikiTI 83Plus:Ports:10 and :11.
 */
#include "runner.h"
#include "ticalc_lcd.h"

static ticalc_lcd l;

static void on(void)
{
    ticalc_lcd_init(&l);
    ticalc_lcd_write_command(&l, 0x03);
}

TEST(status_reports_word_length_display_and_direction)
{
    ticalc_lcd_init(&l);
    CHECK_EQ(ticalc_lcd_read_status(&l), 0x41);
    ticalc_lcd_write_command(&l, 0x00);
    ticalc_lcd_write_command(&l, 0x03);
    ticalc_lcd_write_command(&l, 0x06);
    CHECK_EQ(ticalc_lcd_read_status(&l), 0x20 | 0x02);
    ticalc_lcd_write_command(&l, 0x05);
    CHECK_EQ(ticalc_lcd_read_status(&l), 0x20 | 0x01);
}

TEST(data_write_8bit_puts_msb_leftmost_and_advances_down)
{
    on();
    ticalc_lcd_write_command(&l, 0x05);
    ticalc_lcd_write_command(&l, 0x20 + 2);
    ticalc_lcd_write_command(&l, 0x80 + 5);
    ticalc_lcd_write_data(&l, 0xA5);
    CHECK_EQ(l.s.ram[5][16], 1);
    CHECK_EQ(l.s.ram[5][17], 0);
    CHECK_EQ(l.s.ram[5][23], 1);
    CHECK_EQ(l.s.x, 6);
}

TEST(x_decrement_wraps_to_63_and_increment_wraps_to_0)
{
    on();
    ticalc_lcd_write_command(&l, 0x04);
    ticalc_lcd_write_command(&l, 0x80);
    ticalc_lcd_write_data(&l, 0);
    CHECK_EQ(l.s.x, 63);
    ticalc_lcd_write_command(&l, 0x05);
    ticalc_lcd_write_data(&l, 0);
    CHECK_EQ(l.s.x, 0);
}

TEST(y_increment_wraps_after_column_14_in_8bit_mode)
{
    on();
    ticalc_lcd_write_command(&l, 0x07);
    ticalc_lcd_write_command(&l, 0x20 + 14);
    ticalc_lcd_write_data(&l, 0);
    CHECK_EQ(l.s.y, 0);
}

TEST(six_bit_mode_uses_6_pixel_columns_up_to_19)
{
    on();
    ticalc_lcd_write_command(&l, 0x00);
    ticalc_lcd_write_command(&l, 0x07);
    ticalc_lcd_write_command(&l, 0x20 + 19);
    ticalc_lcd_write_data(&l, 0x01);
    CHECK_EQ(l.s.ram[0][114 + 5], 1);
    CHECK_EQ(l.s.y, 0);
}

TEST(first_read_after_moving_the_pointer_is_a_dummy)
{
    on();
    ticalc_lcd_write_command(&l, 0x05);
    ticalc_lcd_write_command(&l, 0x20);
    ticalc_lcd_write_command(&l, 0x80);
    ticalc_lcd_write_data(&l, 0x3C);
    ticalc_lcd_write_data(&l, 0xC3);
    ticalc_lcd_write_command(&l, 0x80);
    CHECK_EQ(ticalc_lcd_read_data(&l), 0);
    CHECK_EQ(ticalc_lcd_read_data(&l), 0x3C);
    CHECK_EQ(ticalc_lcd_read_data(&l), 0xC3);
}

TEST(contrast_command_c0_to_ff_sets_6_bits)
{
    on();
    ticalc_lcd_write_command(&l, 0xDA);
    CHECK_EQ(l.s.contrast, 0x1A);
}

TEST(z_addressing_scrolls_the_visible_rows)
{
    uint8_t f[TICALC_LCD_H * TICALC_LCD_STRIDE];
    on();
    ticalc_lcd_write_command(&l, 0x05);
    ticalc_lcd_write_command(&l, 0x20);
    ticalc_lcd_write_command(&l, 0x80 + 3);
    ticalc_lcd_write_data(&l, 0x80);
    ticalc_lcd_frame(&l, f);
    CHECK_EQ(f[3 * TICALC_LCD_STRIDE], 0x80);
    ticalc_lcd_write_command(&l, 0x40 + 3);
    ticalc_lcd_frame(&l, f);
    CHECK_EQ(f[0], 0x80);
    CHECK_EQ(f[3 * TICALC_LCD_STRIDE], 0);
}

TEST(disabled_display_renders_blank_and_mirror_flips)
{
    uint8_t f[TICALC_LCD_H * TICALC_LCD_STRIDE];
    on();
    ticalc_lcd_write_command(&l, 0x20);
    ticalc_lcd_write_command(&l, 0x80);
    ticalc_lcd_write_data(&l, 0x80);
    ticalc_lcd_write_command(&l, 0x0D);
    ticalc_lcd_frame(&l, f);
    CHECK_EQ(f[TICALC_LCD_W / 8 - 1], 0x01);
    ticalc_lcd_write_command(&l, 0x02);
    ticalc_lcd_frame(&l, f);
    CHECK_EQ(f[TICALC_LCD_W / 8 - 1], 0);
}

TEST(test_mode_commands_are_ignored)
{
    on();
    uint8_t before = ticalc_lcd_read_status(&l);
    ticalc_lcd_write_command(&l, 0x1C);
    ticalc_lcd_write_command(&l, 0x18);
    CHECK_EQ(ticalc_lcd_read_status(&l), before);
}
