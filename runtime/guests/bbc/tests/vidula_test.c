/**
 * @file vidula_test.c
 * @brief The video ULA: control register decoding, the palette and flash
 * select, the screen address wrap per screen size, the line serialiser for a
 * known screen byte in a one-bit and a two-bit mode, the cursor, and a
 * teletext line.
 */
#include "vidula.h"
#include "runner.h"

#include <string.h>

static vidula u;
static uint8_t ram[0x8000];
static uint8_t out[VIDULA_MAX_PIXELS + 16];

static void fresh(uint8_t control)
{
    vidula_reset(&u);
    vidula_write_control(&u, control);
    memset(ram, 0, sizeof ram);
    memset(out, 0xEE, sizeof out);
}

static void palette_1bpp(void)
{
    for (unsigned n = 0; n < 16; n++)
        vidula_write_palette(&u, (uint8_t)((n << 4) | (((n & 8) ? 7u : 0u) ^ 7u)));
}

static void palette_2bpp(void)
{
    static const uint8_t col[4] = { 0, 1, 3, 7 };
    for (unsigned n = 0; n < 16; n++) {
        unsigned logical = (((n >> 3) & 1u) << 1) | ((n >> 1) & 1u);
        vidula_write_palette(&u, (uint8_t)((n << 4) | (col[logical] ^ 7u)));
    }
}

TEST(control_register_picks_pixels_per_byte_and_the_6845_clock)
{
    fresh(0x9C);
    CHECK_EQ(vidula_char_pixels(&u), 8);
    CHECK_EQ(vidula_char_div(&u), 1);
    fresh(0xD8);
    CHECK_EQ(vidula_char_pixels(&u), 8);
    CHECK_EQ(vidula_char_div(&u), 1);
    fresh(0xC4);
    CHECK_EQ(vidula_char_pixels(&u), 16);
    CHECK_EQ(vidula_char_div(&u), 2);
    fresh(0x00);
    CHECK_EQ(vidula_char_pixels(&u), 16);
    fresh(0x4B);
    CHECK(vidula_teletext(&u));
    CHECK_EQ(vidula_char_pixels(&u), 12);
    CHECK_EQ(vidula_char_div(&u), 1);
}

TEST(palette_entries_are_stored_inverted_unless_flashing)
{
    fresh(0x9C);
    vidula_write_palette(&u, 0x37);
    CHECK_EQ(u.lookup[3], 0);
    vidula_write_palette(&u, 0x30);
    CHECK_EQ(u.lookup[3], 7);
    vidula_write_palette(&u, 0x38);
    CHECK_EQ(u.lookup[3], 0x0F);
    vidula_write_control(&u, 0x9D);
    CHECK_EQ(u.lookup[3], 8);
    vidula_write_control(&u, 0x9C);
    CHECK_EQ(u.lookup[3], 0x0F);
}

TEST(screen_address_is_eight_times_ma_plus_the_raster)
{
    CHECK_EQ(vidula_screen_addr(0x0600, 0, false, true, false), 0x3000);
    CHECK_EQ(vidula_screen_addr(0x0600, 5, false, true, false), 0x3005);
    CHECK_EQ(vidula_screen_addr(0x0601, 0, false, true, false), 0x3008);
    CHECK_EQ(vidula_screen_addr(0x0100, 0, false, false, false), 0x0800);
}

TEST(screen_wraps_at_the_top_of_ram_by_the_latch_screen_size)
{
    CHECK_EQ(vidula_screen_addr(0x0fff, 7, false, true, false), 0x7fff);
    CHECK_EQ(vidula_screen_addr(0x1000, 0, false, true, false), 0x3000);
    CHECK_EQ(vidula_screen_addr(0x1000, 0, false, false, false), 0x4000);
    CHECK_EQ(vidula_screen_addr(0x1000, 0, true, false, false), 0x6000);
    CHECK_EQ(vidula_screen_addr(0x1000, 0, true, true, false), 0x5800);
}

TEST(teletext_addresses_the_last_kilobyte_of_ram_and_16k_machines_mask)
{
    CHECK_EQ(vidula_screen_addr(0x2000, 0, false, false, false), 0x3c00);
    CHECK_EQ(vidula_screen_addr(0x2028, 0, false, false, false), 0x3c28);
    CHECK_EQ(vidula_screen_addr(0x0600, 0, false, true, true), 0x3000);
    CHECK_EQ(vidula_screen_addr(0x0800, 0, false, true, true), 0x0000);
}

TEST(one_bit_mode_draws_a_set_top_bit_as_one_white_pixel)
{
    fresh(0x9C);
    palette_1bpp();
    ram[vidula_screen_addr(0x0600, 0, false, true, false)] = 0x80;
    unsigned n = vidula_draw_line(&u, ram, 0x0600, 0, 2, -1, true, false, true, false, out);
    CHECK_EQ(n, 16);
    CHECK_EQ(out[0], 7);
    for (unsigned i = 1; i < 16; i++)
        CHECK_EQ(out[i], 0);
}

TEST(one_bit_mode_draws_a_full_byte_as_eight_white_pixels)
{
    fresh(0x9C);
    palette_1bpp();
    ram[0x3000] = 0xFF;
    ram[0x3008] = 0xA5;
    vidula_draw_line(&u, ram, 0x0600, 0, 2, -1, true, false, true, false, out);
    static const uint8_t want[16] = { 7, 7, 7, 7, 7, 7, 7, 7, 7, 0, 7, 0, 0, 7, 0, 7 };
    for (unsigned i = 0; i < 16; i++)
        CHECK_EQ(out[i], want[i]);
}

TEST(two_bit_mode_doubles_each_pixel_and_takes_bits_7_and_3_for_the_first)
{
    fresh(0xD8);
    palette_2bpp();
    ram[0x3000] = 0x80;
    unsigned n = vidula_draw_line(&u, ram, 0x0600, 0, 1, -1, true, false, true, false, out);
    CHECK_EQ(n, 8);
    static const uint8_t want[8] = { 3, 3, 0, 0, 0, 0, 0, 0 };
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(out[i], want[i]);
    ram[0x3008] = 0x88;
    vidula_draw_line(&u, ram, 0x0601, 0, 1, -1, true, false, true, false, out);
    CHECK_EQ(out[0], 7);
    CHECK_EQ(out[1], 7);
    CHECK_EQ(out[2], 0);
}

TEST(two_bit_mode_second_pixel_uses_bits_6_and_2)
{
    fresh(0xD8);
    palette_2bpp();
    ram[0x3000] = 0x44;
    vidula_draw_line(&u, ram, 0x0600, 0, 1, -1, true, false, true, false, out);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[2], 7);
    CHECK_EQ(out[3], 7);
    CHECK_EQ(out[4], 0);
}

TEST(cursor_inverts_its_character_width_and_only_there)
{
    fresh(0x9C);
    palette_1bpp();
    unsigned n = vidula_draw_line(&u, ram, 0x0600, 0, 3, 1, true, false, true, false, out);
    CHECK_EQ(n, 24);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(out[i], 0);
    for (unsigned i = 8; i < 16; i++)
        CHECK_EQ(out[i], 7);
    for (unsigned i = 16; i < 24; i++)
        CHECK_EQ(out[i], 0);
}

TEST(wide_cursor_covers_the_characters_the_control_register_selects)
{
    fresh(0xFC);
    palette_1bpp();
    vidula_draw_line(&u, ram, 0x0600, 0, 6, 1, true, false, true, false, out);
    CHECK_EQ(out[7], 0);
    CHECK_EQ(out[8], 7);
    CHECK_EQ(out[8 + 4 * 8 - 1], 7);
    CHECK_EQ(out[8 + 4 * 8], 0);
}

TEST(display_disabled_and_raster_eight_and_up_draw_black)
{
    fresh(0x9C);
    palette_1bpp();
    ram[0x3000] = 0xFF;
    vidula_draw_line(&u, ram, 0x0600, 0, 1, -1, false, false, true, false, out);
    CHECK_EQ(out[0], 0);
    vidula_draw_line(&u, ram, 0x0600, 8, 1, -1, true, false, true, false, out);
    CHECK_EQ(out[0], 0);
}

TEST(flash_select_swaps_flashing_entries_between_the_two_colours)
{
    fresh(0x9C);
    palette_1bpp();
    vidula_write_palette(&u, 0xF9);
    ram[0x3000] = 0xFF;
    vidula_draw_line(&u, ram, 0x0600, 0, 1, -1, true, false, true, false, out);
    uint8_t first = out[0];
    vidula_write_control(&u, 0x9D);
    vidula_draw_line(&u, ram, 0x0600, 0, 1, -1, true, false, true, false, out);
    CHECK(out[0] != first);
}

TEST(teletext_line_runs_the_codes_through_the_saa5050)
{
    fresh(0x4B);
    ram[0x3c00] = 0x12;
    ram[0x3c01] = 0x7F;
    ram[0x3c02] = 0x20;
    vidula_vsync(&u);
    unsigned n = vidula_draw_teletext(&u, ram, 0x2000, 0, 3, -1, true, false, false, false, true, out);
    CHECK_EQ(n, 36);
    for (unsigned i = 0; i < 12; i++)
        CHECK_EQ(out[i], 0);
    for (unsigned i = 12; i < 24; i++)
        CHECK_EQ(out[i], 2);
    for (unsigned i = 24; i < 36; i++)
        CHECK_EQ(out[i], 0);
}

TEST(teletext_cursor_inverts_one_character_and_blanking_draws_black)
{
    fresh(0x4B);
    ram[0x3c00] = 0x12;
    ram[0x3c01] = 0x7F;
    vidula_vsync(&u);
    vidula_draw_teletext(&u, ram, 0x2000, 0, 2, 1, true, false, false, false, true, out);
    CHECK_EQ(out[12], 5);
    vidula_draw_teletext(&u, ram, 0x2000, 0, 2, -1, false, false, false, false, true, out);
    CHECK_EQ(out[12], 0);
}
