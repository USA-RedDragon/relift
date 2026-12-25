/**
 * @file rtc_test.c
 * @brief The uPD4990A calendar clock: civil date conversion, time read,
 * shifting the 48-bit register out and in, time set, the serial command
 * form and year decoding, all from a fixed host time.
 */
#include "rtc.h"
#include "runner.h"

static rl_pc98_rtc rtc;
static int64_t host;

static int64_t unix_of(unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s)
{
    rl_pc98_datetime t = { (uint16_t)y, (uint8_t)mo, (uint8_t)d, 0, (uint8_t)h, (uint8_t)mi, (uint8_t)s };
    return rl_pc98_datetime_to_unix(&t);
}

static void fresh(void)
{
    rl_pc98_rtc_reset(&rtc);
    host = unix_of(2026, 3, 3, 14, 30, 45);
}

static void stb(unsigned cmd)
{
    rl_pc98_rtc_write(&rtc, (uint8_t)(cmd & 7), host);
    rl_pc98_rtc_write(&rtc, (uint8_t)((cmd & 7) | 0x08), host);
    rl_pc98_rtc_write(&rtc, 0x00, host);
}

static void clock_lines(unsigned lines)
{
    rl_pc98_rtc_write(&rtc, (uint8_t)lines, host);
    rl_pc98_rtc_write(&rtc, (uint8_t)(lines | 0x10), host);
    rl_pc98_rtc_write(&rtc, (uint8_t)lines, host);
}

static void serial_command(unsigned cmd)
{
    unsigned rotated = ((cmd << 3) | (cmd >> 5)) & 0xFF;
    for (unsigned i = 0; i < 4; i++) {
        clock_lines((rotated & 7) | ((rotated & 8) ? 0x20 : 0));
        rotated = ((rotated >> 1) | (rotated << 7)) & 0xFF;
    }
    rl_pc98_rtc_write(&rtc, 7, host);
    rl_pc98_rtc_write(&rtc, 7 | 8, host);
    rl_pc98_rtc_write(&rtc, 7, host);
}

static void shift_out(uint8_t out[6])
{
    memset(out, 0, 6);
    for (unsigned i = 0; i < 48; i++) {
        out[5 - i / 8] = (uint8_t)(out[5 - i / 8] | (rl_pc98_rtc_cdat(&rtc) << (i % 8)));
        clock_lines(0);
    }
}

static void shift_in(const uint8_t in[6])
{
    for (unsigned i = 0; i < 48; i++) {
        unsigned bit = (in[5 - i / 8] >> (i % 8)) & 1;
        clock_lines(bit ? 0x20 : 0);
    }
}

TEST(rtc_civil_conversion_known_dates)
{
    rl_pc98_datetime t = rl_pc98_datetime_from_unix(0);
    CHECK_EQ(t.year, 1970);
    CHECK_EQ(t.month, 1);
    CHECK_EQ(t.day, 1);
    CHECK_EQ(t.dow, 4);
    t = rl_pc98_datetime_from_unix(unix_of(2000, 2, 29, 23, 59, 59));
    CHECK_EQ(t.year, 2000);
    CHECK_EQ(t.month, 2);
    CHECK_EQ(t.day, 29);
    CHECK_EQ(t.dow, 2);
    CHECK_EQ(t.second, 59);
    t = rl_pc98_datetime_from_unix(unix_of(1999, 12, 31, 23, 59, 59));
    CHECK_EQ(t.dow, 5);
    t = rl_pc98_datetime_from_unix(unix_of(2026, 3, 3, 14, 30, 45));
    CHECK_EQ(t.dow, 2);
    CHECK_EQ(t.hour, 14);
    CHECK_EQ(unix_of(1970, 1, 1, 0, 0, 0), 0);
    CHECK_EQ(unix_of(1969, 12, 31, 23, 59, 59), -1);
}

TEST(rtc_time_read_latches_bcd_register)
{
    fresh();
    stb(3);
    CHECK_EQ(rtc.reg[0], 0x00);
    CHECK_EQ(rtc.reg[1], 0x01);
    CHECK_EQ(rtc.reg[2], 0x26);
    CHECK_EQ(rtc.reg[3], 0x32);
    CHECK_EQ(rtc.reg[4], 0x03);
    CHECK_EQ(rtc.reg[5], 0x14);
    CHECK_EQ(rtc.reg[6], 0x30);
    CHECK_EQ(rtc.reg[7], 0x45);
}

TEST(rtc_register_shift_presents_the_first_bit)
{
    fresh();
    stb(3);
    stb(1);
    CHECK_EQ(rl_pc98_rtc_cdat(&rtc), 1);
    clock_lines(0);
    CHECK_EQ(rl_pc98_rtc_cdat(&rtc), 0);
    clock_lines(0);
    CHECK_EQ(rl_pc98_rtc_cdat(&rtc), 1);
}

TEST(rtc_shifts_out_all_48_bits)
{
    fresh();
    stb(3);
    stb(1);
    uint8_t out[6];
    shift_out(out);
    const uint8_t want[6] = { 0x26, 0x32, 0x03, 0x14, 0x30, 0x45 };
    CHECK(memcmp(out, want, 6) == 0);
}

TEST(rtc_register_hold_stops_shifting)
{
    fresh();
    stb(1);
    CHECK(rtc.shifting);
    stb(0);
    CHECK(!rtc.shifting);
}

TEST(rtc_data_in_is_taken_on_the_clock_edge_only_while_shifting)
{
    fresh();
    stb(1);
    rl_pc98_rtc_write(&rtc, 0x20, host);
    CHECK_EQ(rtc.reg[7], 0);
    rl_pc98_rtc_write(&rtc, 0x30, host);
    CHECK_EQ(rtc.reg[7], 0x01);
    stb(0);
    uint8_t before[8];
    memcpy(before, rtc.reg, 8);
    rl_pc98_rtc_write(&rtc, 0x20, host);
    rl_pc98_rtc_write(&rtc, 0x30, host);
    CHECK(memcmp(before, rtc.reg, 8) == 0);
}

TEST(rtc_time_set_without_year_keeps_the_year)
{
    fresh();
    const uint8_t in[6] = { 0x99, 0x14, 0x05, 0x08, 0x15, 0x30 };
    stb(1);
    shift_in(in);
    stb(2);
    stb(3);
    CHECK_EQ(rtc.reg[2], 0x26);
    CHECK_EQ(rtc.reg[3], 0x14);
    CHECK_EQ(rtc.reg[4], 0x05);
    CHECK_EQ(rtc.reg[5], 0x08);
    CHECK_EQ(rtc.reg[6], 0x15);
    CHECK_EQ(rtc.reg[7], 0x30);
}

TEST(rtc_clock_runs_with_the_host_after_a_set)
{
    fresh();
    const uint8_t in[6] = { 0x26, 0x14, 0x05, 0x08, 0x15, 0x30 };
    stb(1);
    shift_in(in);
    stb(2);
    host += 3600 + 45;
    stb(3);
    CHECK_EQ(rtc.reg[5], 0x09);
    CHECK_EQ(rtc.reg[6], 0x16);
    CHECK_EQ(rtc.reg[7], 0x15);
    CHECK_EQ(rtc.reg[3], 0x14);
    host += 86400;
    stb(3);
    CHECK_EQ(rtc.reg[4], 0x06);
    CHECK_EQ(rtc.reg[3], 0x15);
}

TEST(rtc_serial_command_reads_time)
{
    fresh();
    serial_command(3);
    CHECK_EQ(rtc.reg[1], 0x01);
    CHECK_EQ(rtc.reg[7], 0x45);
}

TEST(rtc_serial_time_set_takes_the_year)
{
    fresh();
    const uint8_t in[6] = { 0x99, 0xC5, 0x31, 0x23, 0x59, 0x58 };
    serial_command(1);
    shift_in(in);
    serial_command(2);
    stb(3);
    CHECK_EQ(rtc.reg[2], 0x99);
    CHECK_EQ(rtc.reg[3], 0xC5);
    rl_pc98_datetime t = rl_pc98_rtc_now(&rtc, host);
    CHECK_EQ(t.year, 1999);
    host += 3;
    t = rl_pc98_rtc_now(&rtc, host);
    CHECK_EQ(t.year, 2000);
    CHECK_EQ(t.month, 1);
    CHECK_EQ(t.day, 1);
    CHECK_EQ(t.second, 1);
}

TEST(rtc_invalid_fields_keep_the_current_value)
{
    fresh();
    const uint8_t in[6] = { 0x26, 0x0F, 0x32, 0x25, 0x7A, 0x61 };
    stb(1);
    shift_in(in);
    stb(2);
    stb(3);
    CHECK_EQ(rtc.reg[3], 0x32);
    CHECK_EQ(rtc.reg[4], 0x03);
    CHECK_EQ(rtc.reg[5], 0x14);
    CHECK_EQ(rtc.reg[6], 0x30);
    CHECK_EQ(rtc.reg[7], 0x45);
}

TEST(rtc_day_is_clamped_to_the_month)
{
    fresh();
    const uint8_t in[6] = { 0x26, 0x20, 0x31, 0x10, 0x00, 0x00 };
    stb(1);
    shift_in(in);
    stb(2);
    stb(3);
    CHECK_EQ(rtc.reg[3] >> 4, 2);
    CHECK_EQ(rtc.reg[4], 0x28);
}

TEST(rtc_commands_without_effect_leave_the_register)
{
    fresh();
    stb(3);
    uint8_t before[8];
    memcpy(before, rtc.reg, 8);
    stb(4);
    stb(5);
    CHECK(memcmp(before, rtc.reg, 8) == 0);
}
