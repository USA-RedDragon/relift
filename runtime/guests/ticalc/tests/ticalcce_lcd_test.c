/**
 * @file ticalcce_lcd_test.c
 * @brief The CE PL111 controller and frame out. Expected values from WikiTI 84PCE:Ports:4000 (register
 * map, TI-OS values) and the ARM PL111 TRM (DDI0293C) for the pixel formats.
 */
#include "runner.h"
#include "ticalcce_lcd.h"

#include <stdlib.h>

static ticalcce_lcd l;
static uint8_t *ram;
static uint16_t *frame;

static void wr32(unsigned off, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        ticalcce_lcd_write(&l, off + i, (uint8_t)(v >> (8 * i)));
}

static uint32_t rd32(unsigned off)
{
    return (uint32_t)ticalcce_lcd_read(&l, off) | (uint32_t)ticalcce_lcd_read(&l, off + 1) << 8 | (uint32_t)ticalcce_lcd_read(&l, off + 2) << 16 | (uint32_t)ticalcce_lcd_read(&l, off + 3) << 24;
}

static void setup(uint32_t control)
{
    free(ram);
    free(frame);
    ram = calloc(0x80000, 1);
    frame = calloc((size_t)TICALCCE_LCD_WIDTH * TICALCCE_LCD_HEIGHT, sizeof *frame);
    ticalcce_lcd_init(&l);
    wr32(0x10, 0xD40000);
    wr32(0x18, control);
}

static void tios_timing(void)
{
    wr32(0x00, 0x1F0A0338);
    wr32(0x04, 0x0402093F);
    wr32(0x08, 0x00EF7802);
}

TEST(ce_lcd_peripheral_and_cell_ids)
{
    ticalcce_lcd_init(&l);
    static const uint8_t id[8] = {0x11, 0x11, 0x14, 0x00, 0x0D, 0xF0, 0x05, 0xB1};
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(ticalcce_lcd_read(&l, 0xFE0 + 4 * i), id[i]);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(ticalcce_lcd_read(&l, 0xFF0 + 4 * i), id[4 + i]);
}

TEST(ce_lcd_registers_store_and_base_reads_back)
{
    ticalcce_lcd_init(&l);
    wr32(0x00, 0x1F0A0338);
    wr32(0x04, 0x0402093F);
    wr32(0x08, 0x00EF7802);
    wr32(0x0C, 0x12345678);
    wr32(0x10, 0x00D40000);
    CHECK_EQ(rd32(0x00), 0x1F0A0338);
    CHECK_EQ(rd32(0x04), 0x0402093F);
    CHECK_EQ(rd32(0x08), 0x00EF7802);
    CHECK_EQ(rd32(0x0C), 0x12345678);
    CHECK_EQ(rd32(0x10), 0x00D40000);
    CHECK_EQ(ticalcce_lcd_base(&l), 0xD40000);
}

TEST(ce_lcd_base_is_masked_into_d00000_d7fff8)
{
    ticalcce_lcd_init(&l);
    wr32(0x10, 0xFFFFFFFF);
    CHECK_EQ(ticalcce_lcd_base(&l), 0xD7FFF8);
    wr32(0x10, 0x00D40003);
    CHECK_EQ(ticalcce_lcd_base(&l), 0xD40000);
}

TEST(ce_lcd_tios_timing_gives_the_documented_frame_size)
{
    ticalcce_lcd_init(&l);
    tios_timing();
    CHECK_EQ(ticalcce_lcd_frame_clocks(&l), (4u + 32u + 240u + 11u) * 4u * (3u + 4u + 320u + 2u));
}

TEST(ce_lcd_control_enable_and_bpp_decode)
{
    ticalcce_lcd_init(&l);
    static const unsigned bpp[8] = {1, 2, 4, 8, 16, 24, 16, 16};
    for (unsigned m = 0; m < 8; m++) {
        wr32(0x18, 1 | m << 1);
        CHECK_EQ(ticalcce_lcd_bpp(&l), bpp[m]);
    }
    wr32(0x18, 0x92D);
    CHECK_EQ(rd32(0x18), 0x92D);
}

TEST(ce_lcd_565_frame_with_the_tios_bgr_setting_passes_pixels_through)
{
    setup(0x92D);
    ram[0x40000] = 0x00;
    ram[0x40001] = 0xF8;
    ram[0x40002] = 0xE0;
    ram[0x40003] = 0x07;
    ram[0x40004] = 0x1F;
    ram[0x40005] = 0x00;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0xF800);
    CHECK_EQ(frame[1], 0x07E0);
    CHECK_EQ(frame[2], 0x001F);
}

TEST(ce_lcd_565_frame_without_bgr_puts_red_in_the_low_bits)
{
    setup(0x82D);
    ram[0x40000] = 0x1F;
    ram[0x40001] = 0x00;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0xF800);
}

TEST(ce_lcd_disabled_controller_gives_a_black_frame)
{
    setup(0x92C);
    ram[0x40000] = 0xFF;
    ram[0x40001] = 0xFF;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0);
}

TEST(ce_lcd_8bpp_uses_the_palette_with_the_green_lsb_in_bit_15)
{
    setup(0x827);
    ticalcce_lcd_write(&l, 0x200 + 2 * 5, 0x1F);
    ticalcce_lcd_write(&l, 0x201 + 2 * 5, 0x80);
    ticalcce_lcd_write(&l, 0x200 + 2 * 6, 0xE0);
    ticalcce_lcd_write(&l, 0x201 + 2 * 6, 0x03);
    ram[0x40000] = 5;
    ram[0x40001] = 6;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0xF800 | 0x20);
    CHECK_EQ(frame[1], 0x07C0);
    CHECK_EQ(rd32(0x200 + 2 * 5) & 0xFFFF, 0x801F);
}

TEST(ce_lcd_1bpp_reads_bits_least_significant_first_and_big_endian_pixel_order_reverses)
{
    setup(0x81);
    ticalcce_lcd_write(&l, 0x200 + 2, 0x1F);
    ticalcce_lcd_write(&l, 0x201 + 2, 0x00);
    ram[0x40000] = 0x05;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0xF800);
    CHECK_EQ(frame[1], 0);
    CHECK_EQ(frame[2], 0xF800);
    setup(0x81 | 1u << 10);
    ticalcce_lcd_write(&l, 0x200 + 2, 0x1F);
    ram[0x40000] = 0x05;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[5], 0xF800);
    CHECK_EQ(frame[7], 0xF800);
    CHECK_EQ(frame[0], 0);
}

TEST(ce_lcd_24bpp_takes_three_bytes_per_pixel)
{
    setup(0x00B | 0x800);
    ram[0x40000] = 0xFF;
    ram[0x40001] = 0x00;
    ram[0x40002] = 0x00;
    ram[0x40003] = 0x00;
    ram[0x40004] = 0xFF;
    ram[0x40005] = 0x00;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0xF800);
    CHECK_EQ(frame[1], 0x07E0);
}

TEST(ce_lcd_12bpp_expands_to_565_with_zero_filled_bits)
{
    setup(0x80F | 0x100);
    ram[0x40000] = 0xFF;
    ram[0x40001] = 0x0F;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0xF79E);
}

TEST(ce_lcd_big_endian_byte_order_swaps_within_a_word)
{
    setup(0x92D | 1u << 9);
    ram[0x40000] = 0x00;
    ram[0x40001] = 0x00;
    ram[0x40002] = 0x00;
    ram[0x40003] = 0xF8;
    ticalcce_lcd_frame(&l, ram, 0x80000, frame);
    CHECK_EQ(frame[0], 0x00F8);
    CHECK_EQ(frame[1], 0);
}

TEST(ce_lcd_frame_timing_and_vcomp_interrupt_follow_the_pixel_clock)
{
    setup(0x92D);
    tios_timing();
    wr32(0x1C, TICALCCE_LCD_INT_VCOMP);
    uint64_t clocks = ticalcce_lcd_frame_clocks(&l);
    CHECK_EQ(ticalcce_lcd_advance(&l, clocks * 2 - 1, 48000000), 0);
    CHECK(!ticalcce_lcd_line(&l));
    CHECK_EQ(ticalcce_lcd_advance(&l, 1, 48000000), 1);
    CHECK(ticalcce_lcd_line(&l));
    CHECK_EQ(rd32(0x20) & 8, 8);
    CHECK_EQ(rd32(0x24) & 8, 8);
    wr32(0x28, 8);
    CHECK(!ticalcce_lcd_line(&l));
    CHECK_EQ(ticalcce_lcd_advance(&l, clocks * 4, 48000000), 2);
}

TEST(ce_lcd_vcomp_position_follows_lcdvcmp)
{
    setup(0x92D | 2u << 12);
    tios_timing();
    wr32(0x1C, TICALCCE_LCD_INT_VCOMP);
    uint64_t line = (4u + 32u + 240u + 11u) * 4u;
    ticalcce_lcd_advance(&l, line * (3 + 4) * 2 - 1, 48000000);
    CHECK(!ticalcce_lcd_line(&l));
    ticalcce_lcd_advance(&l, 1, 48000000);
    CHECK(ticalcce_lcd_line(&l));
}

TEST(ce_lcd_cursor_registers_are_stored)
{
    ticalcce_lcd_init(&l);
    wr32(0xC10, 0x00100020);
    wr32(0x800, 0xAABBCCDD);
    CHECK_EQ(rd32(0xC10), 0x00100020);
    CHECK_EQ(rd32(0x800), 0xAABBCCDD);
}
