/**
 * @file tms9918_test.c
 * @brief The TMS9918A: the two-byte control port, the frame interrupt at
 * line 192 and its prediction, graphics 1 and text mode pixels, and a
 * sprite over the background.
 */
#include "runner.h"
#include "tms9918.h"

static sms_tms t;
static int frames;

static void on_frame(void *user)
{
    (void)user;
    frames++;
}

static void reg(unsigned r, uint8_t v)
{
    sms_tms_control(&t, v);
    sms_tms_control(&t, (uint8_t)(0x80u | r));
}

static void at(uint16_t a)
{
    sms_tms_control(&t, (uint8_t)a);
    sms_tms_control(&t, (uint8_t)(0x40u | (a >> 8)));
}

static void reset(void)
{
    t.on_frame = on_frame;
    sms_tms_reset(&t, false);
    frames = 0;
}

TEST(tms_frame_interrupt_rises_when_line_192_starts)
{
    reset();
    reg(1, 0x20);
    uint64_t edge = 192u * SMS_TMS_LINE;
    CHECK_EQ(sms_tms_next_irq(&t), edge);
    sms_tms_run(&t, edge - 1);
    CHECK(!t.irq_level);
    CHECK_EQ(frames, 0);
    sms_tms_run(&t, edge);
    CHECK(t.irq_level);
    CHECK_EQ(frames, 1);
    CHECK_EQ(sms_tms_status(&t) & 0x80, 0x80);
    CHECK(!t.irq_level);
    CHECK_EQ(sms_tms_frame_edge(&t), edge + 262u * SMS_TMS_LINE);
}

TEST(tms_r1_d3_selects_four_pixel_multicolor_blocks)
{
    for (unsigned multicolor = 0; multicolor < 2; ++multicolor) {
        reset();
        reg(1, multicolor ? 0xc8 : 0xc0);
        reg(2, 2);
        reg(3, 0x40);
        reg(5, 0x18);
        reg(7, 7);
        at(0x0c00);
        sms_tms_data_write(&t, 0xd0);
        at(0x0800);
        sms_tms_data_write(&t, 1);
        at(0x1000);
        sms_tms_data_write(&t, 0x21);
        at(8);
        sms_tms_data_write(&t, 0xe5);
        sms_tms_run(&t, SMS_TMS_LINE);
        if (multicolor) {
            for (unsigned x = 0; x < 8; ++x)
                CHECK_EQ(t.pixels[x], x < 4 ? 14 : 5);
        } else {
            CHECK_EQ(t.pixels[0], 2);
            CHECK_EQ(t.pixels[3], 1);
            CHECK_EQ(t.pixels[4], 1);
            CHECK_EQ(t.pixels[5], 2);
        }
    }
}

TEST(tms_graphics_1_and_text_mode_pixels)
{
    reset();
    reg(1, 0x40);
    reg(2, 0x0E);
    reg(3, 0x80);
    reg(4, 0x00);
    reg(7, 0x41);
    at(0x3800);
    sms_tms_data_write(&t, 0x02);
    at(0x0010);
    sms_tms_data_write(&t, 0xF0);
    sms_tms_data_write(&t, 0xF0);
    at(0x2000);
    sms_tms_data_write(&t, 0xA3);
    sms_tms_run(&t, 20);
    CHECK_EQ(t.pixels[0], 0xA);
    CHECK_EQ(t.pixels[4], 0x3);
    reg(1, 0x50);
    sms_tms_run(&t, SMS_TMS_LINE + 20);
    CHECK_EQ(t.pixels[SMS_TMS_W + 0], 0x4);
    CHECK_EQ(t.pixels[SMS_TMS_W + 5], 0x1);
}

TEST(tms_r0_m3_selects_graphics2_and_m4_is_ignored)
{
    for (unsigned r0 = 0; r0 <= 6; r0 += 2) {
        reset();
        reg(1, 0xc0);
        reg(2, 0x0e);
        reg(3, 0x80);
        reg(4, 0);
        reg(5, 0x30);
        reg(0, (uint8_t)r0);
        at(0x1800);
        sms_tms_data_write(&t, 0xd0);
        at(0x3800);
        sms_tms_data_write(&t, 2);
        at(0x0010);
        sms_tms_data_write(&t, 0x80);
        at(0x2000);
        sms_tms_data_write(&t, 0xa3);
        at(0x2010);
        sms_tms_data_write(&t, 0x56);
        sms_tms_run(&t, 20);
        CHECK_EQ(t.pixels[0], r0 & 2u ? 5 : 10);
        CHECK_EQ(t.pixels[1], r0 & 2u ? 6 : 3);
    }
}

TEST(tms_sprite_coincidence_uses_set_pattern_bits_not_visible_color)
{
    for (unsigned variant = 0; variant < 2; ++variant) {
        reset();
        reg(1, 0x40);
        reg(5, 0x10);
        reg(6, 0);
        reg(7, 7);
        at(0x0800);
        for (unsigned i = 0; i < 2; ++i) {
            sms_tms_data_write(&t, 0);
            sms_tms_data_write(&t, 8);
            sms_tms_data_write(&t, (uint8_t)(1 + i * (1 - variant)));
            sms_tms_data_write(&t, 0);
        }
        sms_tms_data_write(&t, 0xd0);
        at(0x0008);
        sms_tms_data_write(&t, 0x80);
        sms_tms_run(&t, 3u * SMS_TMS_LINE - 1);
        CHECK_EQ(t.pixels[SMS_TMS_W + 8], 7);
        CHECK_EQ(sms_tms_status(&t) & 0x60u, variant == 0 ? 0 : 0x20);
        CHECK_EQ(sms_tms_status(&t) & 0x60u, 0);
    }
}

TEST(tms_sprite_size_decodes_the_register_in_four_quadrants)
{
    for (unsigned large = 0; large < 2; ++large) {
        reset();
        reg(1, (uint8_t)(0x40 | (large << 1)));
        reg(5, 0x10);
        reg(7, 7);
        at(0x0800);
        static const uint8_t sat[] = {0, 8, 7, 15, 0xd0};
        for (unsigned i = 0; i < sizeof sat; ++i)
            sms_tms_data_write(&t, sat[i]);
        for (unsigned i = 0; i < 4; ++i) {
            at((uint16_t)(0x20 + i * 8));
            sms_tms_data_write(&t, (uint8_t)(0x80u >> i));
        }
        sms_tms_run(&t, 18u * SMS_TMS_LINE - 1);
        CHECK_EQ(t.pixels[SMS_TMS_W + 8], large ? 15 : 7);
        CHECK_EQ(t.pixels[SMS_TMS_W + 11], large ? 7 : 15);
        CHECK_EQ(t.pixels[SMS_TMS_W + 18], large ? 15 : 7);
        CHECK_EQ(t.pixels[9 * SMS_TMS_W + 9], large ? 15 : 7);
        CHECK_EQ(t.pixels[9 * SMS_TMS_W + 19], large ? 15 : 7);
        CHECK_EQ(t.pixels[17 * SMS_TMS_W + 8], 7);
    }
}

TEST(tms_sprite_covers_the_background)
{
    reset();
    reg(1, 0x40);
    reg(5, 0x10);
    reg(6, 0x00);
    reg(7, 0x07);
    at(0x0800);
    sms_tms_data_write(&t, 0x00);
    sms_tms_data_write(&t, 0x08);
    sms_tms_data_write(&t, 0x01);
    sms_tms_data_write(&t, 0x0F);
    sms_tms_data_write(&t, 0xD0);
    at(0x0008);
    sms_tms_data_write(&t, 0x80);
    sms_tms_run(&t, 2u * SMS_TMS_LINE - 1);
    CHECK_EQ(t.pixels[SMS_TMS_W + 8], 0xF);
    CHECK_EQ(t.pixels[SMS_TMS_W + 9], 0x7);
}

TEST(tms_display_bit_masks_and_restores_background_and_sprites)
{
    reset();
    reg(1, 0xc0);
    reg(2, 0x0e);
    reg(3, 0x40);
    reg(5, 0x10);
    reg(7, 7);
    at(0x0800);
    sms_tms_data_write(&t, 0);
    sms_tms_data_write(&t, 8);
    sms_tms_data_write(&t, 1);
    sms_tms_data_write(&t, 15);
    sms_tms_data_write(&t, 0xd0);
    at(0);
    for (unsigned row = 0; row < 16; ++row)
        sms_tms_data_write(&t, 0xff);
    at(0x1000);
    sms_tms_data_write(&t, 0x25);
    sms_tms_run(&t, 2u * SMS_TMS_LINE - 1);
    CHECK_EQ(t.pixels[SMS_TMS_W], 2);
    CHECK_EQ(t.pixels[SMS_TMS_W + 8], 15);
    reg(1, 0x80);
    sms_tms_run(&t, 4u * SMS_TMS_LINE - 1);
    CHECK_EQ(t.pixels[3u * SMS_TMS_W], 7);
    CHECK_EQ(t.pixels[3u * SMS_TMS_W + 8], 7);
    reg(1, 0xc0);
    sms_tms_run(&t, 6u * SMS_TMS_LINE - 1);
    CHECK_EQ(t.pixels[5u * SMS_TMS_W], 2);
    CHECK_EQ(t.pixels[5u * SMS_TMS_W + 8], 15);
}

TEST(tms_sprite_magnification_doubles_all_four_in_both_axes)
{
    for (unsigned zoom = 0; zoom < 2; ++zoom) {
        reset();
        reg(1, (uint8_t)(0xc0 | zoom));
        reg(2, 0x0e);
        reg(5, 0x10);
        reg(7, 7);
        at(0x0800);
        for (unsigned n = 0; n < 4; ++n) {
            sms_tms_data_write(&t, 0);
            sms_tms_data_write(&t, (uint8_t)(16 + n * 32));
            sms_tms_data_write(&t, 1);
            sms_tms_data_write(&t, 15);
        }
        sms_tms_data_write(&t, 0xd0);
        at(8);
        sms_tms_data_write(&t, 0x80);
        sms_tms_data_write(&t, 0x40);
        sms_tms_run(&t, 4u * SMS_TMS_LINE - 1);
        for (unsigned n = 0; n < 4; ++n) {
            unsigned x = 16 + n * 32;
            CHECK_EQ(t.pixels[SMS_TMS_W + x], 15);
            CHECK_EQ(t.pixels[SMS_TMS_W + x + 1], zoom ? 15 : 7);
            CHECK_EQ(t.pixels[2u * SMS_TMS_W + x], zoom ? 15 : 7);
            CHECK_EQ(t.pixels[3u * SMS_TMS_W + x + 2], zoom ? 15 : 7);
        }
    }
}
