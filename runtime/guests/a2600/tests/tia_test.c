/**
 * @file tia_test.c
 * @brief The TIA: register writes at given color clocks and the pixels,
 * collisions, inputs, stalls and sound samples they make. Expected values
 * come from the Stella Programmer's Guide and Andrew Towers' TIA notes.
 */
#include "runner.h"
#include "tia.h"

static a2600_tia dev;

static uint64_t at(uint32_t line, uint32_t hcounter) { return (uint64_t)line * A2600_TIA_LINE + hcounter; }

static void wr(uint32_t line, uint32_t hcounter, uint8_t addr, uint8_t data)
{
    a2600_tia_write(&dev, at(line, hcounter), addr, data);
}

static void finish(uint32_t line) { a2600_tia_catch_up(&dev, at(line + 1, 0)); }

static int first(uint32_t row, uint8_t code)
{
    for (unsigned x = 0; x < A2600_TIA_WIDTH; x++)
        if (dev.frame[row][x] == code)
            return (int)x;
    return -1;
}

static int count(uint32_t row, uint8_t code)
{
    int n = 0;
    for (unsigned x = 0; x < A2600_TIA_WIDTH; x++)
        n += dev.frame[row][x] == code;
    return n;
}

static void colors(void)
{
    a2600_tia_reset(&dev);
    wr(0, 0, A2600_COLUBK, 0x02);
    wr(0, 0, A2600_COLUPF, 0x44);
    wr(0, 0, A2600_COLUP0, 0x86);
    wr(0, 0, A2600_COLUP1, 0xC8);
}

static void player_at(uint32_t hcounter)
{
    colors();
    wr(0, 0, A2600_GRP0, 0x80);
    wr(0, hcounter, A2600_RESP0, 0);
    finish(2);
}

TEST(background_color_fills_the_visible_line)
{
    colors();
    finish(0);
    CHECK_EQ(count(0, 0x01), 160);
    CHECK_EQ(dev.s.hcounter, 0);
    CHECK_EQ(dev.s.line, 1);
}

TEST(pf0_bit4_is_the_leftmost_four_pixels_and_repeats_on_the_right)
{
    colors();
    wr(0, 0, A2600_PF0, 0x10);
    finish(0);
    CHECK_EQ(count(0, 0x22), 8);
    CHECK_EQ(first(0, 0x22), 0);
    CHECK_EQ(dev.frame[0][3], 0x22);
    CHECK_EQ(dev.frame[0][4], 0x01);
    CHECK_EQ(dev.frame[0][80], 0x22);
    CHECK_EQ(dev.frame[0][83], 0x22);
}

TEST(pf1_bit7_and_pf2_bit0_are_the_left_ends_of_their_fields)
{
    colors();
    wr(0, 0, A2600_PF1, 0x80);
    finish(0);
    CHECK_EQ(first(0, 0x22), 16);
    CHECK_EQ(count(0, 0x22), 8);
    colors();
    wr(0, 0, A2600_PF2, 0x01);
    finish(0);
    CHECK_EQ(first(0, 0x22), 48);
}

TEST(ctrlpf_reflect_mirrors_the_right_half)
{
    colors();
    wr(0, 0, A2600_CTRLPF, 0x01);
    wr(0, 0, A2600_PF0, 0x10);
    finish(0);
    CHECK_EQ(dev.frame[0][80], 0x01);
    CHECK_EQ(dev.frame[0][156], 0x22);
    CHECK_EQ(dev.frame[0][159], 0x22);
    CHECK_EQ(count(0, 0x22), 8);
}

TEST(score_mode_colors_each_half_with_its_player)
{
    colors();
    wr(0, 0, A2600_CTRLPF, 0x02);
    wr(0, 0, A2600_PF0, 0xF0);
    wr(0, 0, A2600_PF1, 0xFF);
    wr(0, 0, A2600_PF2, 0xFF);
    finish(0);
    CHECK_EQ(count(0, 0x43), 80);
    CHECK_EQ(count(0, 0x64), 80);
    CHECK_EQ(dev.frame[0][79], 0x43);
    CHECK_EQ(dev.frame[0][80], 0x64);
}

TEST(playfield_changes_mid_line_take_effect_at_the_next_block)
{
    colors();
    wr(0, 0, A2600_PF1, 0xFF);
    wr(0, 68 + 24, A2600_PF1, 0x00);
    finish(0);
    CHECK_EQ(first(0, 0x22), 16);
    CHECK_EQ(count(0, 0x22), 12);
}

TEST(resp0_in_hblank_puts_the_player_at_pixel_3)
{
    player_at(30);
    CHECK_EQ(first(1, 0x43), 3);
    CHECK_EQ(count(1, 0x43), 1);
    CHECK_EQ(first(2, 0x43), 3);
}

TEST(resp0_on_screen_draws_the_player_5_pixels_later)
{
    player_at(68 + 40);
    CHECK_EQ(first(1, 0x43), 45);
    CHECK_EQ(first(2, 0x43), 45);
    CHECK_EQ(count(2, 0x43), 1);
}

TEST(resm0_and_resbl_draw_4_pixels_later)
{
    colors();
    wr(0, 0, A2600_ENAM0, 0x02);
    wr(0, 0, A2600_ENABL, 0x02);
    wr(0, 68 + 40, A2600_RESM0, 0);
    wr(0, 68 + 100, A2600_RESBL, 0);
    finish(1);
    CHECK_EQ(first(1, 0x43), 44);
    CHECK_EQ(first(1, 0x22), 104);
    colors();
    wr(0, 0, A2600_ENAM0, 0x02);
    wr(0, 30, A2600_RESM0, 0);
    finish(1);
    CHECK_EQ(first(1, 0x43), 2);
}

TEST(player_graphics_draw_msb_first_and_refp_reverses_them)
{
    colors();
    wr(0, 0, A2600_GRP0, 0x01);
    wr(0, 68 + 40, A2600_RESP0, 0);
    finish(1);
    CHECK_EQ(first(1, 0x43), 52);
    wr(2, 0, A2600_REFP0, 0x08);
    finish(2);
    CHECK_EQ(first(2, 0x43), 45);
    CHECK_EQ(count(2, 0x43), 1);
}

TEST(nusiz_two_copies_close_draws_a_second_copy_16_pixels_on)
{
    colors();
    wr(0, 0, A2600_GRP0, 0x80);
    wr(0, 0, A2600_NUSIZ0, 0x01);
    wr(0, 68 + 40, A2600_RESP0, 0);
    finish(1);
    CHECK_EQ(count(1, 0x43), 2);
    CHECK_EQ(dev.frame[1][45], 0x43);
    CHECK_EQ(dev.frame[1][61], 0x43);
}

TEST(nusiz_three_medium_copies_are_32_pixels_apart)
{
    colors();
    wr(0, 0, A2600_GRP0, 0x80);
    wr(0, 0, A2600_NUSIZ0, 0x06);
    wr(0, 68 + 10, A2600_RESP0, 0);
    finish(1);
    CHECK_EQ(count(1, 0x43), 3);
    CHECK_EQ(dev.frame[1][15], 0x43);
    CHECK_EQ(dev.frame[1][47], 0x43);
    CHECK_EQ(dev.frame[1][79], 0x43);
}

TEST(double_and_quad_players_start_one_pixel_late_and_stretch)
{
    colors();
    wr(0, 0, A2600_GRP0, 0x80);
    wr(0, 0, A2600_NUSIZ0, 0x05);
    wr(0, 68 + 40, A2600_RESP0, 0);
    finish(1);
    CHECK_EQ(first(1, 0x43), 46);
    CHECK_EQ(count(1, 0x43), 2);
    wr(2, 0, A2600_NUSIZ0, 0x07);
    finish(2);
    CHECK_EQ(first(2, 0x43), 46);
    CHECK_EQ(count(2, 0x43), 4);
}

TEST(missile_size_from_nusiz_bits_4_and_5)
{
    colors();
    wr(0, 0, A2600_ENAM0, 0x02);
    wr(0, 0, A2600_NUSIZ0, 0x30);
    wr(0, 68 + 40, A2600_RESM0, 0);
    finish(1);
    CHECK_EQ(first(1, 0x43), 44);
    CHECK_EQ(count(1, 0x43), 8);
}

TEST(hmove_shifts_players_by_their_hm_nibble)
{
    static const struct { uint8_t hm; int x; } cases[] = {
        { 0x10, 44 }, { 0x70, 38 }, { 0xF0, 46 }, { 0x80, 53 }, { 0x00, 45 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        player_at(68 + 40);
        wr(3, 0, A2600_HMP0, cases[i].hm);
        wr(3, 9, A2600_HMOVE, 0);
        finish(4);
        CHECK_EQ(first(4, 0x43), cases[i].x);
        CHECK_EQ(first(3, 0x43), cases[i].x);
    }
}

TEST(hmove_blanks_the_first_8_pixels_of_its_line)
{
    colors();
    wr(0, 9, A2600_HMOVE, 0);
    finish(1);
    CHECK_EQ(count(0, 0x00), 8);
    CHECK_EQ(dev.frame[0][7], 0x00);
    CHECK_EQ(dev.frame[0][8], 0x01);
    CHECK_EQ(count(1, 0x01), 160);
}

TEST(hmclr_zeroes_every_motion_register)
{
    player_at(68 + 40);
    wr(3, 0, A2600_HMP0, 0x70);
    wr(3, 3, A2600_HMCLR, 0);
    wr(3, 9, A2600_HMOVE, 0);
    finish(4);
    CHECK_EQ(first(4, 0x43), 45);
}

TEST(vdelp0_shows_the_old_grp0_until_grp1_is_written)
{
    colors();
    wr(0, 0, A2600_VDELP0, 0x01);
    wr(0, 0, A2600_GRP0, 0x80);
    wr(0, 68 + 40, A2600_RESP0, 0);
    finish(1);
    CHECK_EQ(count(1, 0x43), 0);
    wr(2, 0, A2600_GRP1, 0x00);
    finish(2);
    CHECK_EQ(first(2, 0x43), 45);
}

TEST(vdelbl_shows_the_old_enabl_until_grp1_is_written)
{
    colors();
    wr(0, 0, A2600_VDELBL, 0x01);
    wr(0, 0, A2600_ENABL, 0x02);
    wr(0, 68 + 40, A2600_RESBL, 0);
    finish(1);
    CHECK_EQ(count(1, 0x22), 0);
    wr(2, 0, A2600_GRP1, 0x00);
    finish(2);
    CHECK_EQ(first(2, 0x22), 44);
}

TEST(players_beat_playfield_unless_ctrlpf_priority_is_set)
{
    player_at(68 + 40);
    wr(3, 0, A2600_PF1, 0xFF);
    wr(3, 0, A2600_PF2, 0xFF);
    finish(3);
    CHECK_EQ(dev.frame[3][45], 0x43);
    wr(4, 0, A2600_CTRLPF, 0x04);
    finish(4);
    CHECK_EQ(dev.frame[4][45], 0x22);
}

TEST(collisions_latch_until_cxclr)
{
    player_at(68 + 40);
    CHECK_EQ(a2600_tia_read(&dev, at(3, 0), A2600_CXP0FB, 0) & 0xC0, 0);
    wr(3, 0, A2600_PF1, 0xFF);
    wr(3, 0, A2600_PF2, 0xFF);
    finish(3);
    CHECK_EQ(a2600_tia_read(&dev, at(4, 0), A2600_CXP0FB, 0x15), 0x95);
    CHECK_EQ(dev.s.cx, A2600_CX_P0PF);
    wr(4, 1, A2600_PF1, 0x00);
    wr(4, 1, A2600_PF2, 0x00);
    wr(4, 3, A2600_CXCLR, 0);
    finish(4);
    CHECK_EQ(a2600_tia_read(&dev, at(5, 0), A2600_CXP0FB, 0) & 0xC0, 0);
}

TEST(player_overlap_sets_cxppmm_bit_7)
{
    colors();
    wr(0, 0, A2600_GRP0, 0x80);
    wr(0, 0, A2600_GRP1, 0x80);
    wr(0, 68 + 40, A2600_RESP0, 0);
    wr(0, 68 + 40, A2600_RESP1, 0);
    finish(1);
    CHECK_EQ(a2600_tia_read(&dev, at(2, 0), A2600_CXPPMM, 0) & 0xC0, 0x80);
    CHECK_EQ(dev.frame[1][45], 0x43);
}

TEST(vblank_blacks_out_the_beam_and_gates_collisions)
{
    player_at(68 + 40);
    wr(3, 0, A2600_PF1, 0xFF);
    wr(3, 0, A2600_VBLANK, 0x02);
    finish(3);
    CHECK_EQ(count(3, 0x00), 160);
    CHECK_EQ(dev.s.cx, 0);
}

TEST(wsync_stalls_to_the_end_of_the_line)
{
    a2600_tia_reset(&dev);
    CHECK_EQ(a2600_tia_write(&dev, at(0, 0), A2600_WSYNC, 0), 0);
    CHECK_EQ(a2600_tia_write(&dev, at(0, 100), A2600_WSYNC, 0), 43);
    CHECK_EQ(a2600_tia_write(&dev, at(0, 102), A2600_WSYNC, 0), 42);
    CHECK_EQ(a2600_tia_write(&dev, at(0, 227), A2600_WSYNC, 0), 1);
    CHECK_EQ(a2600_tia_write(&dev, at(1, 3), A2600_WSYNC, 0), 75);
    CHECK_EQ(a2600_tia_write(&dev, at(1, 6), A2600_COLUBK, 0), 0);
}

TEST(vsync_ends_the_frame_and_restarts_row_0)
{
    colors();
    finish(4);
    wr(5, 0, A2600_VSYNC, 0x02);
    CHECK_EQ(dev.s.frames, 1);
    CHECK_EQ(dev.frame_lines, 5);
    CHECK_EQ(dev.s.line, 0);
    wr(5, 9, A2600_VSYNC, 0x02);
    CHECK_EQ(dev.s.frames, 1);
    wr(8, 0, A2600_VSYNC, 0x00);
    CHECK_EQ(dev.s.line, 3);
}

TEST(inpt4_follows_the_button_without_the_latch)
{
    a2600_tia_reset(&dev);
    CHECK_EQ(a2600_tia_read(&dev, 10, A2600_INPT4, 0), 0x80);
    a2600_tia_set_trigger(&dev, 20, 0, true);
    CHECK_EQ(a2600_tia_read(&dev, 30, A2600_INPT4, 0), 0x00);
    CHECK_EQ(a2600_tia_read(&dev, 30, A2600_INPT5, 0), 0x80);
    a2600_tia_set_trigger(&dev, 40, 0, false);
    CHECK_EQ(a2600_tia_read(&dev, 50, A2600_INPT4, 0), 0x80);
}

TEST(vblank_bit_6_latches_a_press_until_it_is_cleared)
{
    a2600_tia_reset(&dev);
    a2600_tia_write(&dev, 10, A2600_VBLANK, 0x40);
    a2600_tia_set_trigger(&dev, 20, 1, true);
    a2600_tia_set_trigger(&dev, 30, 1, false);
    CHECK_EQ(a2600_tia_read(&dev, 40, A2600_INPT5, 0), 0x00);
    CHECK_EQ(a2600_tia_read(&dev, 40, A2600_INPT4, 0), 0x80);
    a2600_tia_write(&dev, 50, A2600_VBLANK, 0x00);
    CHECK_EQ(a2600_tia_read(&dev, 60, A2600_INPT5, 0), 0x80);
}

TEST(vblank_bit_7_dumps_the_paddles_and_release_starts_the_charge)
{
    a2600_tia_reset(&dev);
    a2600_tia_set_paddle(&dev, 0, 0, 1000);
    a2600_tia_write(&dev, 10, A2600_VBLANK, 0x80);
    CHECK_EQ(a2600_tia_read(&dev, 5000, A2600_INPT0, 0), 0x00);
    a2600_tia_write(&dev, 6000, A2600_VBLANK, 0x00);
    CHECK_EQ(a2600_tia_read(&dev, 6999, A2600_INPT0, 0), 0x00);
    CHECK_EQ(a2600_tia_read(&dev, 7000, A2600_INPT0, 0), 0x80);
    CHECK_EQ(a2600_tia_read(&dev, 7000, A2600_INPT1, 0), 0x00);
}

TEST(sound_samples_end_twice_per_line)
{
    CHECK_EQ(a2600_tia_sample_end(0), 38);
    CHECK_EQ(a2600_tia_sample_end(1), 150);
    CHECK_EQ(a2600_tia_sample_end(2), 266);
    a2600_tia_reset(&dev);
    a2600_tia_catch_up(&dev, 37);
    CHECK_EQ(dev.count, 0);
    a2600_tia_catch_up(&dev, 38);
    CHECK_EQ(dev.count, 1);
    a2600_tia_catch_up(&dev, at(10, 0));
    CHECK_EQ(dev.s.samples, 20);
}

TEST(audc0_0_holds_the_output_high)
{
    uint16_t buf[64];
    a2600_tia_reset(&dev);
    a2600_tia_write(&dev, 0, A2600_AUDV0, 15);
    a2600_tia_catch_up(&dev, at(32, 0));
    size_t n = a2600_tia_drain(&dev, buf, 64);
    CHECK_EQ(n, 64);
    CHECK_EQ(buf[63], 43690);
    CHECK_EQ(buf[62], 43690);
}

TEST(audc0_4_is_a_square_wave_at_half_the_channel_clock)
{
    uint16_t buf[64];
    a2600_tia_reset(&dev);
    a2600_tia_write(&dev, 0, A2600_AUDV0, 15);
    a2600_tia_write(&dev, 0, A2600_AUDC0, 4);
    a2600_tia_catch_up(&dev, at(32, 0));
    a2600_tia_drain(&dev, buf, 64);
    for (int i = 40; i < 63; i++)
        CHECK(buf[i] != buf[i + 1]);
    CHECK(buf[60] == 43690 || buf[60] == 0);
}

TEST(both_channels_mix_through_the_loaded_dac)
{
    uint16_t buf[64];
    a2600_tia_reset(&dev);
    a2600_tia_write(&dev, 0, A2600_AUDV0, 15);
    a2600_tia_write(&dev, 0, A2600_AUDV1, 15);
    a2600_tia_catch_up(&dev, at(32, 0));
    a2600_tia_drain(&dev, buf, 64);
    CHECK_EQ(buf[63], 65535);
}

TEST(audf_divides_the_channel_clock)
{
    uint16_t buf[256];
    a2600_tia_reset(&dev);
    a2600_tia_write(&dev, 0, A2600_AUDV0, 15);
    a2600_tia_write(&dev, 0, A2600_AUDC0, 4);
    a2600_tia_write(&dev, 0, A2600_AUDF0, 3);
    a2600_tia_catch_up(&dev, at(128, 0));
    size_t n = a2600_tia_drain(&dev, buf, 256);
    CHECK_EQ(n, 256);
    int changes = 0;
    for (int i = 64; i < 192; i++)
        changes += buf[i] != buf[i + 1];
    CHECK_EQ(changes, 32);
}

TEST(palettes_map_codes_to_rgb)
{
    CHECK_EQ(a2600_tia_rgb(A2600_NTSC, 0x00), 0x000000);
    CHECK_EQ(a2600_tia_rgb(A2600_NTSC, 0x07), 0xECECEC);
    CHECK_EQ(a2600_tia_rgb(A2600_NTSC, 0x08), 0x444400);
    CHECK_EQ(a2600_tia_rgb(A2600_PAL, 0x10), 0x805800);
    CHECK_EQ(a2600_tia_rgb(A2600_SECAM, 0x0F), 0xFFFFFF);
    CHECK_EQ(a2600_tia_rgb(A2600_SECAM, 0x01), 0x2121FF);
    CHECK_EQ(a2600_clock_hz_numerator(A2600_NTSC) / a2600_clock_hz_denominator(A2600_NTSC), 3579545);
}
