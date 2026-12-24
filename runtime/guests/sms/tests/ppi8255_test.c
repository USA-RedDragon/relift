/**
 * @file ppi8255_test.c
 * @brief The MSX PPI: slot select, keyboard matrix, port C lines, the control
 * port with bit set and reset, and the key click callback.
 */
#include "ppi8255.h"
#include "runner.h"

static sms_ppi dev;
static unsigned clicks;
static bool last_click;

static void on_click(void *user, bool level)
{
    (void)user;
    clicks++;
    last_click = level;
}

static void msx_setup(void)
{
    sms_ppi_reset(&dev);
    sms_ppi_set_click(&dev, on_click, NULL);
    clicks = 0;
    sms_ppi_write(&dev, 3, 0x82);
}

TEST(ppi_reset_is_all_inputs_and_no_key_down)
{
    sms_ppi_reset(&dev);
    CHECK_EQ(sms_ppi_read(&dev, 0), 0xFF);
    CHECK_EQ(sms_ppi_read(&dev, 2), 0xFF);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0xFF);
    CHECK_EQ(sms_ppi_read(&dev, 3), 0xFF);
}

TEST(ppi_mode_set_0x82_makes_a_and_c_outputs)
{
    msx_setup();
    sms_ppi_write(&dev, 0, 0xE4);
    CHECK_EQ(sms_ppi_read(&dev, 0), 0xE4);
    CHECK_EQ(sms_ppi_slot_select(&dev), 0xE4);
    sms_ppi_write(&dev, 2, 0x5A);
    CHECK_EQ(sms_ppi_read(&dev, 2), 0x5A);
}

TEST(ppi_mode_set_clears_the_latches)
{
    msx_setup();
    sms_ppi_write(&dev, 0, 0xFF);
    sms_ppi_write(&dev, 2, 0xFF);
    sms_ppi_write(&dev, 3, 0x82);
    CHECK_EQ(sms_ppi_slot_select(&dev), 0);
    CHECK_EQ(sms_ppi_read(&dev, 2), 0);
}

TEST(ppi_keyboard_row_follows_port_c_low_nibble)
{
    msx_setup();
    sms_ppi_key(&dev, 0, 3, true);
    sms_ppi_key(&dev, 8, 7, true);
    sms_ppi_key(&dev, 10, 0, true);
    sms_ppi_write(&dev, 2, 0x00);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0xF7);
    sms_ppi_write(&dev, 2, 0x08);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0x7F);
    sms_ppi_write(&dev, 2, 0x0A);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0xFE);
    sms_ppi_write(&dev, 2, 0x01);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0xFF);
}

TEST(ppi_keyboard_release_and_two_keys_in_a_row)
{
    msx_setup();
    sms_ppi_key(&dev, 2, 1, true);
    sms_ppi_key(&dev, 2, 6, true);
    sms_ppi_write(&dev, 2, 0x02);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0xBD);
    sms_ppi_key(&dev, 2, 1, false);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0xBF);
}

TEST(ppi_unwired_rows_11_to_15_read_ff)
{
    msx_setup();
    for (unsigned r = 11; r < 16; r++) {
        sms_ppi_write(&dev, 2, (uint8_t)r);
        CHECK_EQ(sms_ppi_read(&dev, 1), 0xFF);
    }
    sms_ppi_key(&dev, 11, 0, true);
    sms_ppi_key(&dev, 0, 8, true);
    sms_ppi_write(&dev, 2, 0);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0xFF);
}

TEST(ppi_port_c_high_bits_drive_motor_cassette_caps_and_click)
{
    msx_setup();
    sms_ppi_write(&dev, 2, 0x00);
    CHECK(sms_ppi_motor(&dev));
    CHECK(sms_ppi_caps_led(&dev));
    CHECK(!sms_ppi_cassette_out(&dev));
    CHECK(!sms_ppi_click_level(&dev));
    sms_ppi_write(&dev, 2, 0xF0);
    CHECK(!sms_ppi_motor(&dev));
    CHECK(!sms_ppi_caps_led(&dev));
    CHECK(sms_ppi_cassette_out(&dev));
    CHECK(sms_ppi_click_level(&dev));
}

TEST(ppi_bit_set_reset_changes_one_bit_of_port_c)
{
    msx_setup();
    sms_ppi_write(&dev, 2, 0x13);
    sms_ppi_write(&dev, 3, 3 << 1 | 1);
    CHECK_EQ(sms_ppi_read(&dev, 2), 0x1B);
    sms_ppi_write(&dev, 3, 3 << 1);
    CHECK_EQ(sms_ppi_read(&dev, 2), 0x13);
    sms_ppi_write(&dev, 3, 3 << 1 | 1);
    CHECK_EQ(sms_ppi_read(&dev, 2), 0x1B);
    sms_ppi_write(&dev, 3, 4 << 1);
    CHECK(sms_ppi_motor(&dev));
    CHECK_EQ(sms_ppi_read(&dev, 2), 0x0B);
    sms_ppi_write(&dev, 3, 5 << 1 | 1);
    CHECK_EQ(sms_ppi_read(&dev, 2), 0x2B);
    CHECK(sms_ppi_cassette_out(&dev));
}

TEST(ppi_bit_set_reset_leaves_a_and_the_control_word)
{
    msx_setup();
    sms_ppi_write(&dev, 0, 0x55);
    sms_ppi_write(&dev, 3, 0x0F);
    CHECK_EQ(sms_ppi_slot_select(&dev), 0x55);
    CHECK_EQ(dev.control, 0x82);
}

TEST(ppi_caps_led_by_bit_set_reset)
{
    msx_setup();
    CHECK(sms_ppi_caps_led(&dev));
    sms_ppi_write(&dev, 3, 6 << 1 | 1);
    CHECK(!sms_ppi_caps_led(&dev));
    sms_ppi_write(&dev, 3, 6 << 1);
    CHECK(sms_ppi_caps_led(&dev));
}

TEST(ppi_click_callback_fires_on_each_change_only)
{
    msx_setup();
    sms_ppi_write(&dev, 3, 7 << 1 | 1);
    CHECK_EQ(clicks, 1);
    CHECK(last_click);
    sms_ppi_write(&dev, 3, 7 << 1 | 1);
    CHECK_EQ(clicks, 1);
    sms_ppi_write(&dev, 2, 0x00);
    CHECK_EQ(clicks, 2);
    CHECK(!last_click);
    sms_ppi_write(&dev, 2, 0x80);
    CHECK_EQ(clicks, 3);
    CHECK(last_click);
}

TEST(ppi_without_callback_does_not_fault)
{
    sms_ppi_reset(&dev);
    sms_ppi_set_click(&dev, NULL, NULL);
    sms_ppi_write(&dev, 3, 0x82);
    sms_ppi_write(&dev, 2, 0x80);
    CHECK(sms_ppi_click_level(&dev));
}

TEST(ppi_ports_mirror_every_four)
{
    msx_setup();
    sms_ppi_write(&dev, 4, 0x21);
    CHECK_EQ(sms_ppi_read(&dev, 0), 0x21);
}

TEST(ppi_reading_port_b_in_output_mode_returns_its_latch)
{
    sms_ppi_reset(&dev);
    sms_ppi_write(&dev, 3, 0x80);
    sms_ppi_write(&dev, 1, 0x3C);
    CHECK_EQ(sms_ppi_read(&dev, 1), 0x3C);
}
