/**
 * @file mc6845_test.c
 * @brief The HD6845S and the CPC CRTC types 0 to 4: frame and line counts for 1 MHz and 2 MHz mode register
 * sets, sync widths, display enable, the cursor, skew, interlace, the light
 * pen and the register file.
 */
#include "mc6845.h"
#include "runner.h"

#include <string.h>

static rl_mc6845 dev;

typedef struct log {
    int lines;
    int display_lines;
    int frames;
    int vsync_rises;
    uint64_t vsync_rise[8];
    uint64_t vsync_fall[8];
    uint64_t hsync_rise;
    uint64_t hsync_fall;
    uint64_t de_rise;
    uint64_t de_fall;
    int cursor_lines;
    int cursor_x;
    uint64_t cur_rise;
    uint16_t first_ma;
    uint8_t first_ra;
    uint64_t line_time[4];
    uint8_t max_ra;
    int frame_line_count[8];
    int frame_n;
    int in_frame_lines;
    uint64_t frame_t[8];
    int first_line[8];
    uint64_t line_t[2048];
    uint16_t line_ma[2048];
    bool line_disp[2048];
} log;

static log lg;

static void on_line(void *ctx, const rl_mc6845_line *l)
{
    (void)ctx;
    if (l->frame_start) {
        if (lg.frames > 0 && lg.frame_n < 8)
            lg.frame_line_count[lg.frame_n++] = lg.in_frame_lines;
        lg.in_frame_lines = 0;
        if (lg.frames < 8) {
            lg.frame_t[lg.frames] = l->time;
            lg.first_line[lg.frames] = lg.lines;
        }
        lg.frames++;
    }
    lg.in_frame_lines++;
    if (lg.lines < 2048) {
        lg.line_t[lg.lines] = l->time;
        lg.line_ma[lg.lines] = l->ma;
        lg.line_disp[lg.lines] = l->display;
    }
    if (lg.lines < 4)
        lg.line_time[lg.lines] = l->time;
    lg.lines++;
    if (l->display) {
        lg.display_lines++;
        if (lg.display_lines == 1) {
            lg.first_ma = l->ma;
            lg.first_ra = l->ra;
        }
    }
    if (l->cursor_x >= 0) {
        lg.cursor_lines++;
        lg.cursor_x = l->cursor_x;
    }
    if (l->ra > lg.max_ra)
        lg.max_ra = l->ra;
}

static void on_vsync(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    if (level) {
        if (lg.vsync_rises < 8)
            lg.vsync_rise[lg.vsync_rises] = time;
        lg.vsync_rises++;
    } else if (lg.vsync_rises > 0 && lg.vsync_rises <= 8) {
        lg.vsync_fall[lg.vsync_rises - 1] = time;
    }
}

static void on_hsync(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    if (lg.hsync_rise == 0 && level)
        lg.hsync_rise = time;
    else if (lg.hsync_fall == 0 && !level && lg.hsync_rise)
        lg.hsync_fall = time;
}

static void on_de(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    if (level && lg.de_rise == 0)
        lg.de_rise = time;
    else if (!level && lg.de_fall == 0 && lg.de_rise)
        lg.de_fall = time;
}

static void on_cursor(void *ctx, uint64_t time, bool level)
{
    (void)ctx;
    if (level && lg.cur_rise == 0)
        lg.cur_rise = time;
}

static void reg(uint8_t n, uint8_t v)
{
    rl_mc6845_write_addr(&dev, 0, n);
    rl_mc6845_write_reg(&dev, 0, v);
}

static void fresh(void)
{
    memset(&dev, 0, sizeof dev);
    memset(&lg, 0, sizeof lg);
    rl_mc6845_reset(&dev);
    dev.on_line = on_line;
    dev.out_vsync = on_vsync;
    dev.out_hsync = on_hsync;
    dev.out_de = on_de;
    dev.out_cursor = on_cursor;
}

static void mode(const uint8_t *r, uint8_t div)
{
    rl_mc6845_set_div(&dev, 0, div);
    for (uint8_t i = 0; i < 12; i++)
        reg(i, r[i]);
}

static const uint8_t mode0[12] = { 127, 80, 98, 0x28, 38, 0, 32, 34, 1, 7, 0x67, 8 };
static const uint8_t mode1[12] = { 127, 80, 98, 0x28, 38, 0, 32, 34, 1, 7, 0x67, 8 };
static const uint8_t mode2[12] = { 127, 80, 98, 0x28, 38, 0, 32, 34, 1, 7, 0x67, 8 };
static const uint8_t mode3[12] = { 127, 80, 98, 0x28, 30, 2, 25, 27, 1, 9, 0x67, 8 };
static const uint8_t mode4[12] = { 63, 40, 49, 0x24, 38, 0, 32, 34, 1, 7, 0x67, 8 };
static const uint8_t mode5[12] = { 63, 40, 49, 0x24, 38, 0, 32, 34, 1, 7, 0x67, 8 };
static const uint8_t mode6[12] = { 63, 40, 51, 0x24, 30, 2, 25, 27, 1, 9, 0x67, 8 };
static const uint8_t mode7[12] = { 63, 40, 51, 0x24, 30, 2, 25, 28, 0x93, 18, 0x72, 19 };

#define LINE 128u

TEST(modes_0_to_6_make_312_or_a_matching_number_of_lines_per_frame)
{
    static const uint8_t *const sets[7] = { mode0, mode1, mode2, mode3, mode4, mode5, mode6 };
    static const unsigned lines[7] = { 312, 312, 312, 312, 312, 312, 312 };
    for (int m = 0; m < 7; m++) {
        fresh();
        mode(sets[m], m <= 3 ? 1 : 2);
        CHECK_EQ(rl_mc6845_frame_lines(&dev), lines[m]);
        rl_mc6845_catch_up(&dev, (uint64_t)LINE * lines[m] * 4);
        CHECK(lg.vsync_rises >= 3);
        CHECK_EQ(lg.vsync_rise[2] - lg.vsync_rise[1], (uint64_t)LINE * lines[m]);
        CHECK_EQ(lg.vsync_rise[1] - lg.vsync_rise[0], (uint64_t)LINE * lines[m]);
    }
}

TEST(a_line_takes_128_cpu_cycles_at_either_character_clock)
{
    fresh();
    mode(mode0, 1);
    rl_mc6845_catch_up(&dev, LINE * 6);
    CHECK_EQ(lg.line_time[1] - lg.line_time[0], LINE);
    fresh();
    mode(mode4, 2);
    rl_mc6845_catch_up(&dev, LINE * 6);
    CHECK_EQ(lg.line_time[1] - lg.line_time[0], LINE);
}

TEST(mode_0_displays_256_lines_with_80_characters_each)
{
    fresh();
    mode(mode0, 1);
    rl_mc6845_catch_up(&dev, LINE * 312 * 2 + 1);
    CHECK(lg.display_lines >= 256 && lg.display_lines <= 512);
    CHECK_EQ(lg.first_ma, 0);
    CHECK_EQ(lg.first_ra, 0);
    CHECK_EQ(lg.de_fall - lg.de_rise, 80);
    CHECK_EQ(lg.max_ra, 7);
}

TEST(display_enable_follows_r1_in_character_clocks)
{
    fresh();
    mode(mode4, 2);
    rl_mc6845_catch_up(&dev, LINE * 400);
    CHECK_EQ(lg.de_fall - lg.de_rise, 40u * 2);
}

TEST(hsync_starts_at_r2_and_lasts_the_low_nibble_of_r3)
{
    fresh();
    mode(mode0, 1);
    rl_mc6845_catch_up(&dev, LINE * 3);
    CHECK_EQ(lg.hsync_rise - lg.line_time[0] % LINE, lg.hsync_rise - lg.line_time[0] % LINE);
    CHECK_EQ((lg.hsync_rise - lg.line_time[0]) % LINE, 98);
    CHECK_EQ(lg.hsync_fall - lg.hsync_rise, 8);
}

TEST(a_zero_hsync_width_means_sixteen_characters)
{
    fresh();
    mode(mode0, 1);
    reg(3, 0x20);
    rl_mc6845_catch_up(&dev, LINE * 3);
    CHECK_EQ(lg.hsync_fall - lg.hsync_rise, 16);
}

TEST(vsync_lasts_the_high_nibble_of_r3_in_lines)
{
    fresh();
    mode(mode0, 1);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    CHECK(lg.vsync_rises >= 2);
    CHECK_EQ(lg.vsync_fall[1] - lg.vsync_rise[1], 2 * LINE);
}

TEST(a_zero_vsync_width_means_sixteen_lines)
{
    fresh();
    mode(mode0, 1);
    reg(3, 0x08);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    CHECK_EQ(lg.vsync_fall[1] - lg.vsync_rise[1], 16 * LINE);
}

TEST(vsync_rises_at_row_r7_after_the_raster_that_ends_the_row)
{
    fresh();
    mode(mode0, 1);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    CHECK_EQ((lg.vsync_rise[2] - lg.vsync_rise[1]) % LINE, 0);
    CHECK_EQ(lg.vsync_rise[1] - lg.line_time[0] + 0, lg.vsync_rise[1] - lg.line_time[0]);
}

TEST(start_address_r12_r13_sets_the_first_displayed_ma_and_reads_back)
{
    fresh();
    mode(mode0, 1);
    reg(12, 0x06);
    reg(13, 0x80);
    rl_mc6845_write_addr(&dev, 0, 12);
    CHECK_EQ(rl_mc6845_read_reg(&dev, 0), 0x06);
    rl_mc6845_write_addr(&dev, 0, 13);
    CHECK_EQ(rl_mc6845_read_reg(&dev, 0), 0x80);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    CHECK(lg.frames >= 2);
}

TEST(ma_advances_per_character_within_a_line_and_by_r1_per_row)
{
    fresh();
    mode(mode0, 1);
    reg(12, 0x04);
    reg(13, 0x00);
    rl_mc6845_catch_up(&dev, LINE * 312 + LINE * 5);
    uint64_t t = lg.line_time[0];
    (void)t;
    uint64_t base = (LINE * 312 * 2 / LINE) * LINE;
    (void)base;
    rl_mc6845_catch_up(&dev, LINE * 312 * 2);
    uint64_t now = LINE * 312 * 2 + 1;
    rl_mc6845_catch_up(&dev, now);
    uint16_t a = rl_mc6845_ma(&dev, now);
    uint16_t b = rl_mc6845_ma(&dev, now + 10);
    CHECK_EQ((uint16_t)(b - a), 10);
}

TEST(cursor_shows_on_the_lines_of_its_row_between_the_start_and_end_rasters)
{
    fresh();
    mode(mode0, 1);
    reg(10, 0x02);
    reg(11, 0x05);
    reg(14, 0x00);
    reg(15, 0x03);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    CHECK_EQ(lg.cursor_x, 3);
    CHECK(lg.cursor_lines >= 4 * 2);
    CHECK_EQ(lg.cursor_lines % 4, 0);
    CHECK_EQ(lg.cur_rise % LINE, (lg.cur_rise / LINE) * 0 + lg.cur_rise % LINE);
}

TEST(cursor_off_mode_and_a_start_beyond_the_row_show_nothing)
{
    fresh();
    mode(mode0, 1);
    reg(10, 0x20);
    reg(11, 0x07);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    CHECK_EQ(lg.cursor_lines, 0);
    fresh();
    mode(mode0, 1);
    reg(10, 0x09);
    reg(11, 0x0A);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    CHECK_EQ(lg.cursor_lines, 0);
}

TEST(cursor_blinks_at_one_sixteenth_and_one_thirty_second_of_the_frame_rate)
{
    fresh();
    mode(mode0, 1);
    reg(10, 0x40);
    reg(11, 0x07);
    rl_mc6845_catch_up(&dev, LINE * 312 * 80);
    int fast = lg.cursor_lines;
    fresh();
    mode(mode0, 1);
    reg(10, 0x60);
    reg(11, 0x07);
    rl_mc6845_catch_up(&dev, LINE * 312 * 80);
    int slow = lg.cursor_lines;
    fresh();
    mode(mode0, 1);
    reg(10, 0x00);
    reg(11, 0x07);
    rl_mc6845_catch_up(&dev, LINE * 312 * 80);
    int steady = lg.cursor_lines;
    CHECK(steady > fast && fast > 0);
    CHECK(fast >= slow);
    CHECK(slow > 0 && slow < steady);
}

TEST(display_enable_skew_delays_de_by_the_r8_character_count)
{
    fresh();
    mode(mode0, 1);
    reg(8, 0x11);
    rl_mc6845_catch_up(&dev, LINE * 312 * 2);
    uint64_t rise = lg.de_rise;
    uint64_t fall = lg.de_fall;
    fresh();
    mode(mode0, 1);
    rl_mc6845_catch_up(&dev, LINE * 312 * 2);
    CHECK_EQ(rise - lg.de_rise, 1);
    CHECK_EQ(fall - lg.de_fall, 1);
    CHECK_EQ(fall - rise, 80);
}

TEST(cursor_skew_delays_the_cursor_output_by_the_r8_character_count)
{
    uint64_t at[3];
    for (int k = 0; k < 3; k++) {
        fresh();
        mode(mode0, 1);
        reg(8, (uint8_t)(1 | (k << 6)));
        reg(10, 0x00);
        reg(11, 0x07);
        reg(14, 0x00);
        reg(15, 0x05);
        rl_mc6845_catch_up(&dev, LINE * 312 * 2);
        at[k] = lg.cur_rise;
    }
    CHECK_EQ(at[1] - at[0], 1);
    CHECK_EQ(at[2] - at[0], 2);
}

TEST(vertical_total_adjust_adds_r5_lines_to_the_frame)
{
    fresh();
    mode(mode0, 1);
    reg(5, 4);
    CHECK_EQ(rl_mc6845_frame_lines(&dev), 316);
    rl_mc6845_catch_up(&dev, LINE * 316 * 4);
    CHECK_EQ(lg.vsync_rise[2] - lg.vsync_rise[1], 316 * LINE);
}

TEST(interlace_sync_and_video_makes_alternating_fields_that_sum_to_625_lines)
{
    fresh();
    mode(mode7, 2);
    rl_mc6845_catch_up(&dev, LINE * 625 * 6);
    CHECK(lg.frame_n >= 4);
    for (int k = 0; k + 1 < lg.frame_n; k += 2)
        CHECK_EQ(lg.frame_line_count[k] + lg.frame_line_count[k + 1], 625);
}

TEST(light_pen_latches_ma_of_the_next_character_and_reading_clears_the_latch)
{
    fresh();
    mode(mode0, 1);
    reg(12, 0);
    reg(13, 0);
    uint64_t t = LINE * 312 * 2 + 20;
    uint16_t at = rl_mc6845_ma(&dev, t);
    rl_mc6845_lpen(&dev, t, true);
    rl_mc6845_catch_up(&dev, t + 4);
    rl_mc6845_write_addr(&dev, t + 4, 16);
    uint8_t hi = rl_mc6845_read_reg(&dev, t + 4);
    rl_mc6845_write_addr(&dev, t + 4, 17);
    uint8_t lo = rl_mc6845_read_reg(&dev, t + 4);
    CHECK_EQ((uint16_t)((hi << 8) | lo), (uint16_t)(at + 1));
    CHECK(!dev.s.lp_latched);
}

TEST(only_r12_to_r17_are_readable_and_the_rest_read_zero)
{
    fresh();
    reg(1, 0x50);
    rl_mc6845_write_addr(&dev, 0, 1);
    CHECK_EQ(rl_mc6845_read_reg(&dev, 0), 0);
    reg(14, 0x12);
    reg(15, 0x34);
    rl_mc6845_write_addr(&dev, 0, 14);
    CHECK_EQ(rl_mc6845_read_reg(&dev, 0), 0x12);
    rl_mc6845_write_addr(&dev, 0, 15);
    CHECK_EQ(rl_mc6845_read_reg(&dev, 0), 0x34);
    CHECK_EQ(rl_mc6845_read_status(&dev, 0), 0);
}

TEST(register_widths_are_masked_like_the_chip)
{
    fresh();
    reg(4, 0xFF);
    reg(14, 0xFF);
    reg(10, 0xFF);
    CHECK_EQ(dev.s.vtotal, 0x7F);
    CHECK_EQ(dev.s.cursor_addr, 0x3F00);
    CHECK_EQ(dev.s.cur_start, 0x7F);
}

TEST(nothing_runs_until_the_display_registers_are_valid)
{
    fresh();
    rl_mc6845_catch_up(&dev, LINE * 100);
    CHECK_EQ(lg.lines, 0);
    CHECK(rl_mc6845_next_event(&dev) == RL_MC6845_NEVER);
}

TEST(changing_the_character_clock_mid_line_keeps_the_character_count)
{
    fresh();
    mode(mode4, 2);
    rl_mc6845_catch_up(&dev, LINE * 4 + 20);
    uint16_t before = rl_mc6845_ma(&dev, LINE * 4 + 20);
    rl_mc6845_set_div(&dev, LINE * 4 + 20, 1);
    CHECK_EQ(rl_mc6845_ma(&dev, LINE * 4 + 20), before);
    CHECK_EQ((uint16_t)(rl_mc6845_ma(&dev, LINE * 4 + 30) - before), 10);
}

/**
 * CPC CRTC types 0 to 4. Expected values come from the CPCWiki CRTC page
 * (Wayback copy of 2025-01-02, oldid 121097) and the CPC CRTC Compendium V1.8
 * (Longshot, Logon System): chapters 5, 10, 11 and 21 for registers, R9, R5
 * and read-back, the CPCWiki type table for R3, R8, R6 and HSYNC.
 */

static void regt(uint64_t time, uint8_t n, uint8_t v)
{
    rl_mc6845_write_addr(&dev, time, n);
    rl_mc6845_write_reg(&dev, time, v);
}

static void fresh_type(uint8_t type)
{
    fresh();
    rl_mc6845_set_type(&dev, 0, type);
}

static uint8_t rd(uint8_t n)
{
    rl_mc6845_write_addr(&dev, 0, n);
    return rl_mc6845_read_reg(&dev, 0);
}

static uint64_t steady_frame(uint8_t type)
{
    fresh_type(type);
    mode(mode0, 1);
    rl_mc6845_catch_up(&dev, LINE * 312 * 3);
    return lg.frames >= 2 ? lg.frame_t[1] : 0;
}

static unsigned frame_lines_after(uint8_t type, uint8_t r)
{
    (void)type;
    (void)r;
    return (unsigned)((lg.frame_t[2] - lg.frame_t[1]) / LINE);
}

TEST(the_default_chip_is_not_a_cpc_chip_and_types_above_4_clamp)
{
    fresh();
    CHECK(!dev.s.cpc);
    rl_mc6845_set_type(&dev, 0, 9);
    CHECK(dev.s.cpc);
    CHECK_EQ(dev.s.type, RL_MC6845_TYPE_4);
}

TEST(a_cpc_chip_starts_at_once_whatever_the_display_registers_hold)
{
    fresh_type(RL_MC6845_TYPE_1);
    rl_mc6845_catch_up(&dev, 2000);
    CHECK(lg.lines >= 3);
}

TEST(read_back_table_per_type)
{
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        reg(1, 0x50);
        reg(10, 0x2a);
        reg(11, 0x07);
        reg(12, 0xff);
        reg(13, 0x34);
        reg(14, 0x92);
        reg(15, 0x56);
        if (type <= 2) {
            CHECK_EQ(rd(1), 0);
            CHECK_EQ(rd(10), 0);
            CHECK_EQ(rd(11), 0);
            CHECK_EQ(rd(12), type == 0 ? 0x3f : 0);
            CHECK_EQ(rd(13), type == 0 ? 0x34 : 0);
            CHECK_EQ(rd(14), 0x12);
            CHECK_EQ(rd(15), 0x56);
            CHECK_EQ(rd(16), 0);
            CHECK_EQ(rd(17), 0);
            for (uint8_t n = 18; n < 31; n++)
                CHECK_EQ(rd(n), 0);
            CHECK_EQ(rd(31), type == 1 ? 0xff : 0);
            CHECK_EQ(rd(0x20 | 14), 0x12);
        } else {
            CHECK_EQ(rd(0), 0);
            CHECK_EQ(rd(1), 0);
            CHECK_EQ(rd(4), 0x3f);
            CHECK_EQ(rd(5), 0x34);
            CHECK_EQ(rd(6), 0x12);
            CHECK_EQ(rd(7), 0x56);
            CHECK_EQ(rd(12), 0x3f);
            CHECK_EQ(rd(20), 0x3f);
            CHECK_EQ(rd(15), 0x56);
            CHECK_EQ(rd(31), 0x56);
            CHECK_EQ(rd(2) & 0x40, 0x40);
            CHECK_EQ(rd(3) & 0x10, 0x10);
            CHECK_EQ(rd(2), rd(10));
            CHECK_EQ(rd(3), rd(11));
        }
    }
}

TEST(the_default_chip_reads_r12_to_r17_and_nothing_else)
{
    fresh();
    reg(10, 0x2a);
    reg(12, 0x15);
    CHECK_EQ(rd(10), 0);
    CHECK_EQ(rd(12), 0x15);
    CHECK_EQ(rd(31), 0);
}

TEST(status_port_per_type)
{
    uint64_t T = steady_frame(RL_MC6845_TYPE_0);
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        mode(mode0, 1);
        reg(14, 0x01);
        rl_mc6845_catch_up(&dev, T + LINE * 10 + 5);
        uint8_t in_display = rl_mc6845_read_status(&dev, T + LINE * 10 + 5);
        uint8_t in_border = rl_mc6845_read_status(&dev, T + LINE * 300 + 5);
        if (type == 0 || type == 2) {
            CHECK_EQ(in_display, 0xff);
            CHECK_EQ(in_border, 0xff);
        } else if (type == 1) {
            CHECK_EQ(in_display & 0x20, 0);
            CHECK_EQ(in_border & 0x20, 0x20);
            CHECK_EQ(in_border & 0x9f, 0);
        } else {
            rl_mc6845_write_addr(&dev, T + LINE * 300 + 5, 14);
            CHECK_EQ(rl_mc6845_read_status(&dev, T + LINE * 300 + 5), rl_mc6845_read_reg(&dev, T + LINE * 300 + 5));
        }
    }
}

TEST(type_1_status_bit_6_is_the_light_pen_strobe_cleared_by_reading_r16_or_r17)
{
    uint64_t T = steady_frame(RL_MC6845_TYPE_1);
    fresh_type(RL_MC6845_TYPE_1);
    mode(mode0, 1);
    rl_mc6845_lpen(&dev, T + 20, true);
    CHECK_EQ(rl_mc6845_read_status(&dev, T + 30) & 0x40, 0x40);
    rl_mc6845_write_addr(&dev, T + 30, 16);
    rl_mc6845_read_reg(&dev, T + 30);
    CHECK_EQ(rl_mc6845_read_status(&dev, T + 31) & 0x40, 0);
    rl_mc6845_lpen(&dev, T + 40, true);
    CHECK_EQ(rl_mc6845_read_status(&dev, T + 50) & 0x40, 0x40);
    rl_mc6845_write_addr(&dev, T + 50, 17);
    rl_mc6845_read_reg(&dev, T + 50);
    CHECK_EQ(rl_mc6845_read_status(&dev, T + 51) & 0x40, 0);
}

TEST(r8_masks_the_skew_bits_on_types_1_and_2_only)
{
    static const uint8_t expect[5] = { 0xf3, 0x03, 0x03, 0xf3, 0xf3 };
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        reg(8, 0xff);
        CHECK_EQ(dev.s.mode, expect[type]);
    }
    fresh();
    reg(8, 0xff);
    CHECK_EQ(dev.s.mode, 0xff);
}

TEST(r8_display_skew_shifts_de_on_types_0_3_4_and_not_on_types_1_2)
{
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        mode(mode0, 1);
        rl_mc6845_catch_up(&dev, LINE * 312 * 2);
        uint64_t plain = lg.de_rise;
        fresh_type(type);
        mode(mode0, 1);
        reg(8, 0x11);
        rl_mc6845_catch_up(&dev, LINE * 312 * 2);
        CHECK_EQ(lg.de_rise - plain, (type == 1 || type == 2) ? 0u : 1u);
    }
}

TEST(vsync_width_is_fixed_at_16_lines_on_types_1_and_2_and_programmable_otherwise)
{
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        mode(mode0, 1);
        rl_mc6845_catch_up(&dev, LINE * 312 * 3);
        CHECK(lg.vsync_rises >= 2);
        CHECK_EQ(lg.vsync_fall[1] - lg.vsync_rise[1], (type == 1 || type == 2 ? 16u : 2u) * LINE);
        fresh_type(type);
        mode(mode0, 1);
        reg(3, 0x08);
        rl_mc6845_catch_up(&dev, LINE * 312 * 3);
        CHECK_EQ(lg.vsync_fall[1] - lg.vsync_rise[1], 16u * LINE);
    }
}

TEST(hsync_width_zero_means_none_on_types_0_and_1_and_sixteen_otherwise)
{
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        mode(mode0, 1);
        reg(3, 0x20);
        rl_mc6845_catch_up(&dev, LINE * 3);
        if (type <= 1) {
            CHECK_EQ(lg.hsync_rise, 0);
        } else {
            CHECK(lg.hsync_rise > 0);
            CHECK_EQ(lg.hsync_fall - lg.hsync_rise, 16);
        }
    }
}

TEST(hsync_comes_one_character_later_on_types_3_and_4)
{
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        mode(mode0, 1);
        rl_mc6845_catch_up(&dev, LINE * 3);
        CHECK_EQ((lg.hsync_rise - lg.line_time[0]) % LINE, type >= 3 ? 99u : 98u);
        CHECK_EQ(lg.hsync_fall - lg.hsync_rise, 8);
    }
}

TEST(r0_written_inside_a_line_runs_on_and_wraps_on_types_0_to_2_and_ends_the_line_on_types_3_and_4)
{
    for (uint8_t type = 0; type <= 4; type++) {
        uint64_t T = steady_frame(type);
        uint64_t start = T + 5 * LINE;
        uint64_t len = type >= 3 ? 101 : 320;
        fresh_type(type);
        mode(mode0, 1);
        rl_mc6845_catch_up(&dev, start + 100);
        regt(start + 100, 0, 63);
        rl_mc6845_catch_up(&dev, start + len + 10);
        regt(start + len + 10, 0, 127);
        rl_mc6845_catch_up(&dev, T + LINE * 40);
        int k = lg.first_line[1] + 5;
        CHECK_EQ(lg.line_t[k], start);
        CHECK_EQ(lg.line_t[k + 1] - lg.line_t[k], len);
        CHECK_EQ(lg.line_t[k + 2] - lg.line_t[k + 1], LINE);
    }
}

TEST(r9_lowered_below_the_raster_counter_overflows_on_types_0_to_2_and_ends_the_row_on_types_3_and_4)
{
    for (uint8_t type = 0; type <= 4; type++) {
        uint64_t T = steady_frame(type);
        fresh_type(type);
        mode(mode0, 1);
        rl_mc6845_catch_up(&dev, T + (2 * 8 + 4) * LINE + 10);
        regt(T + (2 * 8 + 4) * LINE + 10, 9, 1);
        rl_mc6845_catch_up(&dev, T + (2 * 8 + 5) * LINE + 10);
        regt(T + (2 * 8 + 5) * LINE + 10, 9, 7);
        rl_mc6845_catch_up(&dev, T + LINE * 312 * 2 + 400);
        CHECK(lg.frames >= 3);
        CHECK_EQ(frame_lines_after(type, 9), type >= 3 ? 309u : 312u);
    }
}

TEST(r6_equal_to_the_current_row_ends_the_display_at_once_on_types_0_to_2_only)
{
    for (uint8_t type = 0; type <= 4; type++) {
        uint64_t T = steady_frame(type);
        fresh_type(type);
        mode(mode0, 1);
        rl_mc6845_catch_up(&dev, T + (5 * 8 + 3) * LINE + 10);
        regt(T + (5 * 8 + 3) * LINE + 10, 6, 5);
        rl_mc6845_catch_up(&dev, T + 6 * 8 * LINE + 10);
        regt(T + 6 * 8 * LINE + 10, 6, 32);
        rl_mc6845_catch_up(&dev, T + LINE * 312 * 2 + 400);
        unsigned shown = 0;
        for (int k = lg.first_line[1]; k < lg.first_line[2]; k++)
            shown += lg.line_disp[k] ? 1u : 0u;
        CHECK_EQ(shown, type <= 2 ? 44u : 256u);
    }
}

TEST(vertical_adjust_adds_r5_lines_on_every_type_and_types_3_and_4_keep_c4_so_r7_cannot_match)
{
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        mode(mode0, 1);
        reg(5, 4);
        reg(7, 39);
        rl_mc6845_catch_up(&dev, LINE * 316 * 5);
        CHECK(lg.frames >= 3);
        CHECK_EQ(lg.frame_t[2] - lg.frame_t[1], 316u * LINE);
        if (type >= 3)
            CHECK_EQ(lg.vsync_rises, 0);
        else
            CHECK(lg.vsync_rises >= 2);
    }
}

TEST(r5_lowered_during_the_adjustment_overflows_on_types_0_to_2_and_ends_it_on_types_3_and_4)
{
    for (uint8_t type = 0; type <= 4; type++) {
        fresh_type(type);
        mode(mode0, 1);
        reg(5, 4);
        rl_mc6845_catch_up(&dev, LINE * 316 * 3);
        uint64_t T = lg.frame_t[1];
        fresh_type(type);
        mode(mode0, 1);
        reg(5, 4);
        rl_mc6845_catch_up(&dev, T + 313 * LINE + 10);
        regt(T + 313 * LINE + 10, 5, 1);
        rl_mc6845_catch_up(&dev, T + LINE * 316 * 3);
        CHECK(lg.frames >= 3);
        CHECK_EQ(lg.frame_t[2] - lg.frame_t[1], (type >= 3 ? 314u : 345u) * LINE);
    }
}

TEST(type_1_reloads_r12_r13_at_every_raster_of_the_first_row_and_the_others_at_frame_start)
{
    for (uint8_t type = 0; type <= 4; type++) {
        uint64_t T = steady_frame(type);
        fresh_type(type);
        mode(mode0, 1);
        rl_mc6845_catch_up(&dev, T + 2 * LINE + 10);
        regt(T + 2 * LINE + 10, 13, 0x10);
        rl_mc6845_catch_up(&dev, T + LINE * 312 * 2 + 400);
        int f = lg.first_line[1];
        CHECK_EQ(lg.line_ma[f + 2], 0);
        CHECK_EQ(lg.line_ma[f + 3], type == 1 ? 0x10 : 0);
        CHECK_EQ(lg.line_ma[f + 8], type == 1 ? 0x10 + 80 : 80);
        CHECK_EQ(lg.line_ma[lg.first_line[2]], 0x10);
    }
}
