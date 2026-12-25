#include "rtc.h"

#include <string.h>

enum {
    LINE_COMMAND = 0x07,
    LINE_STROBE = 0x08,
    LINE_CLOCK = 0x10,
    LINE_DATA_IN = 0x20,
    CMD_HOLD = 0,
    CMD_SHIFT = 1,
    CMD_SET = 2,
    CMD_READ = 3,
    CMD_OTHER = 8,
    FIRST_BIT = 63
};

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

rl_pc98_datetime rl_pc98_datetime_from_unix(int64_t s)
{
    int64_t days = s / 86400;
    int64_t rem = s % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    rl_pc98_datetime t;
    t.year = (uint16_t)(y + (m <= 2));
    t.month = (uint8_t)m;
    t.day = (uint8_t)d;
    int64_t w = (days + 4) % 7;
    t.dow = (uint8_t)(w < 0 ? w + 7 : w);
    t.hour = (uint8_t)(rem / 3600);
    t.minute = (uint8_t)(rem % 3600 / 60);
    t.second = (uint8_t)(rem % 60);
    return t;
}

int64_t rl_pc98_datetime_to_unix(const rl_pc98_datetime *t)
{
    return days_from_civil(t->year, t->month, t->day) * 86400 + t->hour * 3600 + t->minute * 60 + t->second;
}

static unsigned days_in_month(unsigned y, unsigned m)
{
    static const uint8_t d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        return 29;
    return d[m - 1];
}

static uint8_t bcd(unsigned v)
{
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

void rl_pc98_datetime_bcd(const rl_pc98_datetime *t, uint8_t out[6])
{
    out[0] = bcd(t->year % 100);
    out[1] = (uint8_t)((t->month << 4) | t->dow);
    out[2] = bcd(t->day);
    out[3] = bcd(t->hour);
    out[4] = bcd(t->minute);
    out[5] = bcd(t->second);
}

static int decode_bcd(uint8_t v, unsigned lo, unsigned hi)
{
    unsigned tens = v >> 4;
    unsigned ones = v & 15;
    if (tens > 9 || ones > 9)
        return -1;
    unsigned x = tens * 10 + ones;
    return (x >= lo && x <= hi) ? (int)x : -1;
}

void rl_pc98_rtc_reset(rl_pc98_rtc *r)
{
    memset(r, 0, sizeof *r);
}

rl_pc98_datetime rl_pc98_rtc_now(const rl_pc98_rtc *r, int64_t host_unix)
{
    rl_pc98_datetime t = rl_pc98_datetime_from_unix(host_unix + r->offset_seconds);
    t.dow = (uint8_t)((t.dow + r->dow_offset) % 7);
    return t;
}

uint8_t rl_pc98_rtc_cdat(const rl_pc98_rtc *r)
{
    return r->data_out;
}

static uint8_t bit_at(const rl_pc98_rtc *r, unsigned pos)
{
    return (r->reg[pos / 8] >> (7 - pos % 8)) & 1;
}

static void set_clock(rl_pc98_rtc *r, bool with_year, int64_t host_unix)
{
    rl_pc98_datetime cur = rl_pc98_rtc_now(r, host_unix);
    int year = with_year ? decode_bcd(r->reg[2], 0, 99) : -1;
    unsigned y = cur.year;
    if (year >= 0)
        y = (unsigned)year + (year >= 80 ? 1900u : 2000u);
    unsigned month = r->reg[3] >> 4;
    if (month < 1 || month > 12)
        month = cur.month;
    unsigned dow = r->reg[3] & 15;
    if (dow > 6)
        dow = cur.dow;
    int day = decode_bcd(r->reg[4], 1, 31);
    int hour = decode_bcd(r->reg[5], 0, 23);
    int minute = decode_bcd(r->reg[6], 0, 59);
    int second = decode_bcd(r->reg[7], 0, 59);
    rl_pc98_datetime t;
    t.year = (uint16_t)y;
    t.month = (uint8_t)month;
    unsigned dim = days_in_month(y, month);
    t.day = (uint8_t)(day < 0 ? cur.day : (unsigned)day);
    if (t.day > dim)
        t.day = (uint8_t)dim;
    t.hour = (uint8_t)(hour < 0 ? cur.hour : hour);
    t.minute = (uint8_t)(minute < 0 ? cur.minute : minute);
    t.second = (uint8_t)(second < 0 ? cur.second : second);
    t.dow = 0;
    r->offset_seconds = rl_pc98_datetime_to_unix(&t) - host_unix;
    r->dow_offset = 0;
    rl_pc98_datetime derived = rl_pc98_rtc_now(r, host_unix);
    r->dow_offset = (uint8_t)(((int)dow - (int)derived.dow + 7) % 7);
}

static void execute(rl_pc98_rtc *r, unsigned cmd, int64_t host_unix)
{
    if (cmd == CMD_SHIFT) {
        r->bit_position = FIRST_BIT;
    } else if (cmd == CMD_READ) {
        rl_pc98_datetime t = rl_pc98_rtc_now(r, host_unix);
        memset(r->reg, 0, sizeof r->reg);
        r->reg[1] = 0x01;
        rl_pc98_datetime_bcd(&t, &r->reg[2]);
    } else if (cmd == CMD_SET) {
        set_clock(r, r->command_lines == LINE_COMMAND, host_unix);
    }
    if (cmd != CMD_OTHER)
        r->shifting = cmd == CMD_SHIFT;
    if (cmd == CMD_SHIFT || cmd == CMD_READ)
        r->data_out = bit_at(r, FIRST_BIT);
}

void rl_pc98_rtc_write(rl_pc98_rtc *r, uint8_t v, int64_t host_unix)
{
    uint8_t prev = r->input_lines;
    r->input_lines = v;
    bool raised_stb = (v & LINE_STROBE) && !(prev & LINE_STROBE);
    bool raised_clk = (v & LINE_CLOCK) && !(prev & LINE_CLOCK);
    if (v & LINE_STROBE) {
        if (raised_stb) {
            unsigned code = r->command_lines == LINE_COMMAND ? r->serial_command : r->command_lines;
            execute(r, code <= CMD_READ ? code : CMD_OTHER, host_unix);
        }
    } else if (v & LINE_CLOCK) {
        if (raised_clk) {
            bool din = (prev & LINE_DATA_IN) != 0;
            r->serial_command = (uint8_t)((r->serial_command >> 1) | (din ? 8 : 0));
            if (r->shifting) {
                uint8_t mask = (uint8_t)(0x80 >> (r->bit_position % 8));
                uint8_t *b = &r->reg[r->bit_position / 8];
                *b = din ? (uint8_t)(*b | mask) : (uint8_t)(*b & ~mask);
                if (r->bit_position > 0)
                    r->bit_position--;
                r->data_out = bit_at(r, r->bit_position);
            }
        }
    } else {
        r->command_lines = v & LINE_COMMAND;
    }
}
