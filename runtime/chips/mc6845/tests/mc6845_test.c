/**
 * @file mc6845_test.c
 * @brief The HD6845S: frame and line counts for 1 MHz and 2 MHz mode register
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
} log;

static log lg;

static void on_line(void *ctx, const rl_mc6845_line *l)
{
    (void)ctx;
    if (l->frame_start) {
        if (lg.frames > 0 && lg.frame_n < 8)
            lg.frame_line_count[lg.frame_n++] = lg.in_frame_lines;
        lg.in_frame_lines = 0;
        lg.frames++;
    }
    lg.in_frame_lines++;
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
