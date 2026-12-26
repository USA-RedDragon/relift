/**
 * @file ticalcce_backlight_test.c
 * @brief The CE backlight ports. Expected values from WikiTI 84PCE:Ports:B020.
 */
#include "runner.h"
#include "ticalcce_backlight.h"

static ticalcce_backlight b;

TEST(ce_backlight_pwm_level_ff_is_the_minimum_duty_cycle)
{
    ticalcce_backlight_init(&b);
    ticalcce_backlight_write(&b, 0x24, 0xFF);
    CHECK_EQ(ticalcce_backlight_brightness(&b), 0);
    ticalcce_backlight_write(&b, 0x24, 0x00);
    CHECK_EQ(ticalcce_backlight_brightness(&b), 255);
    ticalcce_backlight_write(&b, 0x24, 0x40);
    CHECK_EQ(ticalcce_backlight_brightness(&b), 0xBF);
}

TEST(ce_backlight_range_is_b020_to_b026_and_latches)
{
    ticalcce_backlight_init(&b);
    for (unsigned i = 0x20; i <= 0x26; i++)
        ticalcce_backlight_write(&b, i, (uint8_t)i);
    for (unsigned i = 0x20; i <= 0x26; i++)
        CHECK_EQ(ticalcce_backlight_read(&b, i), i);
    ticalcce_backlight_write(&b, 0x27, 0x55);
    ticalcce_backlight_write(&b, 0x1F, 0x55);
    CHECK_EQ(ticalcce_backlight_read(&b, 0x27), 0);
    CHECK_EQ(ticalcce_backlight_read(&b, 0x1F), 0);
}
