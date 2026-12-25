/**
 * @file saa5050_test.c
 * @brief The SAA5050 on synthetic rows: control code attributes, mosaics,
 * held graphics, backgrounds, flash, conceal, double height and rounding.
 */
#include "saa5050.h"
#include "runner.h"

static saa5050 t;
static uint8_t px[SAA5050_PIXELS];

static void start_line(void)
{
    saa5050_lose(&t);
}

static void fresh(void)
{
    saa5050_reset(&t);
    saa5050_dew(&t);
    start_line();
}

static bool all(uint8_t v)
{
    for (unsigned i = 0; i < SAA5050_PIXELS; i++)
        if (px[i] != v)
            return false;
    return true;
}

TEST(a_new_row_is_white_on_black_alphanumeric)
{
    fresh();
    t.ra = 3;
    saa5050_char(&t, 'H', px);
    bool lit = false, dark = false;
    for (unsigned i = 0; i < SAA5050_PIXELS; i++) {
        CHECK(px[i] == 7 || px[i] == 0);
        lit |= px[i] == 7;
        dark |= px[i] == 0;
    }
    CHECK(lit && dark);
}

TEST(alphanumeric_colour_codes_apply_to_the_following_characters)
{
    fresh();
    t.ra = 3;
    saa5050_char(&t, 0x01, px);
    CHECK(all(0));
    saa5050_char(&t, 'H', px);
    bool red = false;
    for (unsigned i = 0; i < SAA5050_PIXELS; i++) {
        CHECK(px[i] == 1 || px[i] == 0);
        red |= px[i] == 1;
    }
    CHECK(red);
}

TEST(graphics_colour_makes_the_block_characters_mosaics)
{
    fresh();
    saa5050_char(&t, 0x12, px);
    saa5050_char(&t, 0x7F, px);
    CHECK(all(2));
    saa5050_char(&t, 0x20, px);
    CHECK(all(0));
}

TEST(separated_graphics_leave_gaps_and_contiguous_restore_them)
{
    fresh();
    saa5050_char(&t, 0x17, px);
    saa5050_char(&t, 0x1A, px);
    saa5050_char(&t, 0x7F, px);
    CHECK_EQ(px[0], 0);
    CHECK_EQ(px[2], 7);
    CHECK_EQ(px[6], 0);
    CHECK_EQ(px[11], 7);
    saa5050_char(&t, 0x19, px);
    saa5050_char(&t, 0x7F, px);
    CHECK(all(7));
}

TEST(new_background_takes_the_current_foreground_colour_at_once)
{
    fresh();
    saa5050_char(&t, 0x04, px);
    saa5050_char(&t, 0x1D, px);
    CHECK(all(4));
    saa5050_char(&t, 'H', px);
    for (unsigned i = 0; i < SAA5050_PIXELS; i++)
        CHECK_EQ(px[i], 4);
    saa5050_char(&t, 0x1C, px);
    CHECK(all(0));
}

TEST(hold_graphics_repeats_the_last_mosaic_in_place_of_control_codes)
{
    fresh();
    saa5050_char(&t, 0x11, px);
    saa5050_char(&t, 0x7F, px);
    saa5050_char(&t, 0x1E, px);
    CHECK(all(1));
    saa5050_char(&t, 0x02, px);
    CHECK(all(1));
}

TEST(release_graphics_stops_the_hold)
{
    fresh();
    saa5050_char(&t, 0x11, px);
    saa5050_char(&t, 0x7F, px);
    saa5050_char(&t, 0x1E, px);
    saa5050_char(&t, 0x1F, px);
    CHECK(all(1));
    saa5050_char(&t, 0x03, px);
    CHECK(all(0));
}

TEST(conceal_hides_the_text_until_the_next_colour_code)
{
    fresh();
    t.ra = 3;
    saa5050_char(&t, 0x18, px);
    saa5050_char(&t, 'H', px);
    CHECK(all(0));
}

TEST(flash_blanks_the_text_for_the_off_phase_only)
{
    fresh();
    t.ra = 3;
    saa5050_char(&t, 0x08, px);
    t.frame_count = 0;
    saa5050_char(&t, 'H', px);
    CHECK(all(0));
    start_line();
    t.ra = 3;
    t.frame_count = 0x10;
    saa5050_char(&t, 0x08, px);
    saa5050_char(&t, 'H', px);
    bool lit = false;
    for (unsigned i = 0; i < SAA5050_PIXELS; i++)
        lit |= px[i] == 7;
    CHECK(lit);
}

TEST(double_height_row_pair_reports_tlc_low_on_its_bottom_half)
{
    fresh();
    for (unsigned line = 0; line < 20; line++) {
        if (line)
            start_line();
        saa5050_char(&t, 0x0D, px);
        saa5050_char(&t, 'A', px);
    }
    CHECK(saa5050_tlc(&t));
    start_line();
    CHECK(!saa5050_tlc(&t));
    for (unsigned line = 0; line < 20; line++) {
        if (line)
            start_line();
        saa5050_char(&t, 0x0D, px);
        saa5050_char(&t, 'A', px);
    }
    start_line();
    CHECK(saa5050_tlc(&t));
}

TEST(bottom_half_of_a_double_height_pair_blanks_normal_height_characters)
{
    fresh();
    for (unsigned line = 0; line < 20; line++) {
        if (line)
            start_line();
        saa5050_char(&t, 0x0D, px);
    }
    start_line();
    t.ra = 3;
    saa5050_char(&t, 'H', px);
    CHECK(all(0));
}

TEST(character_rounding_fills_the_corner_between_a_diagonal_pair_of_rows)
{
    uint8_t rom[SAA5050_ROM_SIZE] = { 0 };
    rom[0x41 * 10 + 0] = 0x01;
    rom[0x41 * 10 + 1] = 0x02;
    saa5050_reset(&t);
    saa5050_set_rom(&t, rom);
    saa5050_dew(&t);
    start_line();
    t.ra = 1;
    saa5050_char(&t, 'A', px);
    CHECK_EQ(px[11], 7);
    CHECK_EQ(px[10], 7);
    CHECK_EQ(px[9], 7);
    CHECK_EQ(px[8], 0);
    t.ra = 0;
    saa5050_char(&t, 'A', px);
    CHECK_EQ(px[9], 0);
}

TEST(a_user_character_rom_replaces_the_built_in_glyphs)
{
    uint8_t rom[SAA5050_ROM_SIZE] = { 0 };
    for (unsigned r = 0; r < 10; r++)
        rom[0x58 * 10 + r] = 0x1F;
    saa5050_reset(&t);
    saa5050_set_rom(&t, rom);
    saa5050_dew(&t);
    start_line();
    t.ra = 4;
    saa5050_char(&t, 'X', px);
    CHECK(px[2] == 7 && px[5] == 7 && px[11] == 7);
    saa5050_set_rom(&t, NULL);
    t.ra = 4;
    saa5050_char(&t, 'X', px);
    CHECK(px[2] == 7 && px[5] == 0);
}
