/**
 * @file cart_rtc.c
 * @brief Optional cartridge real-time clock on Joybus channel 4.
 * Command sizes, BCD fields, status and write protection are described by
 * https://n64brew.dev/wiki/Joybus_Protocol and libdragon's RTC subsystem
 * (https://rasky.github.io/libdragon/ref/group__rtc.html).
 */
#include "n64_int.h"

#include <relift/settings.h>

#include <string.h>
#include <time.h>

#define SECONDS_1900_TO_1970 INT64_C(2208988800)
#define SECONDS_10000_YEARS UINT64_C(315569520000)

enum { FIRST_YEAR = 1900, SECONDS_DAY = 86400 };
static const rl_setting_def rtc_setting = {
    .key = "n64.cart.rtc", .type = RL_SETTING_BOOL, .apply = RL_APPLY_LIVE,
};

void rl_n64_rtc_declare(void) { rl_settings_declare(&rtc_setting, 1); }

static unsigned month_days(unsigned year, unsigned month)
{
    static const unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

static unsigned year_days(unsigned year) { return 337 + month_days(year, 2); }

static uint8_t bcd(unsigned value) { return (uint8_t)((value / 10u << 4) | (value % 10u)); }

static int from_bcd(uint8_t value)
{
    unsigned hi = value >> 4, lo = value & 15u;
    return hi < 10 && lo < 10 ? (int)(hi * 10 + lo) : -1;
}

static bool decode_date(const uint8_t bytes[8], uint64_t *seconds)
{
    int sec = from_bcd(bytes[0]), minute = from_bcd(bytes[1]), hour = from_bcd(bytes[2] & 0x7Fu);
    int day = from_bcd(bytes[3]), month = from_bcd(bytes[5]);
    int year_lo = from_bcd(bytes[6]), year_hi = from_bcd(bytes[7]);
    if (sec < 0 || sec >= 60 || minute < 0 || minute >= 60 || hour < 0 || hour >= 24 ||
        month < 1 || month > 12 || day < 1 || year_lo < 0 || year_hi < 0)
        return false;
    unsigned year = (unsigned)(FIRST_YEAR + year_hi * 100 + year_lo);
    if ((unsigned)day > month_days(year, (unsigned)month))
        return false;
    uint64_t days = (unsigned)day - 1u;
    for (unsigned y = FIRST_YEAR; y < year; ++y)
        days += year_days(y);
    for (unsigned i = 1; i < (unsigned)month; ++i)
        days += month_days(year, i);
    *seconds = days * SECONDS_DAY + (unsigned)(hour * 3600 + minute * 60 + sec);
    return true;
}

static void encode_date(uint64_t seconds, uint8_t bytes[8])
{
    unsigned days = (unsigned)(seconds / SECONDS_DAY);
    unsigned day_seconds = (unsigned)(seconds % SECONDS_DAY);
    unsigned weekday = (days + 1) % 7;
    unsigned year = FIRST_YEAR, month = 1;
    while (days >= year_days(year)) {
        days -= year_days(year);
        ++year;
    }
    while (days >= month_days(year, month)) {
        days -= month_days(year, month);
        ++month;
    }
    bytes[0] = bcd(day_seconds % 60);
    bytes[1] = bcd(day_seconds / 60 % 60);
    bytes[2] = bcd(day_seconds / 3600) | 0x80u;
    bytes[3] = bcd(days + 1);
    bytes[4] = bcd(weekday);
    bytes[5] = bcd(month);
    bytes[6] = bcd((year - FIRST_YEAR) % 100);
    bytes[7] = bcd((year - FIRST_YEAR) / 100);
}

static uint64_t wall_seconds(void)
{
    int64_t epoch = (int64_t)time(NULL);
    if (epoch == -1)
        epoch = 0;
    if (epoch < -SECONDS_1900_TO_1970 || epoch >= (int64_t)SECONDS_10000_YEARS - SECONDS_1900_TO_1970)
        epoch = 0;
    return (uint64_t)(epoch + SECONDS_1900_TO_1970);
}

static bool stopped(const n64_cart_rtc *rtc) { return (rtc->block[0][1] & 6u) != 0; }

static uint8_t rtc_status(const n64_cart_rtc *rtc)
{
    return (uint8_t)((stopped(rtc) ? 0x80u : 0u) | (rtc->crystal_failed ? 2u : 0u) |
                     (rtc->battery_failed ? 1u : 0u));
}

static uint64_t guest_seconds(const rl_n64 *m)
{
    const n64_cart_rtc *rtc = &m->cart.rtc;
    uint64_t now = rl_n64_now(m);
    uint64_t seconds = rtc->seconds;
    if (!stopped(rtc) && now >= rtc->tick)
        seconds += (now - rtc->tick) / RL_N64_HZ;
    return seconds < SECONDS_10000_YEARS ? seconds : SECONDS_10000_YEARS - 1;
}

static void prepare(rl_n64 *m)
{
    n64_cart_rtc *rtc = &m->cart.rtc;
    if (rtc->initialized)
        return;
    rtc->seconds = wall_seconds();
    rtc->tick = rl_n64_now(m);
    rtc->block[0][0] = 3;
    rtc->initialized = true;
}

unsigned rl_n64_rtc_comm(rl_n64 *m, unsigned send, unsigned recv, const uint8_t *input, uint8_t *output)
{
    if (!m->rom_len || !rl_setting_bool(rtc_setting.key))
        return 0;
    prepare(m);
    n64_cart_rtc *rtc = &m->cart.rtc;
    uint8_t status = rtc_status(rtc);
    unsigned block = send >= 2 ? input[1] & 3u : 3u;
    switch (input[0]) {
    case 6:
        if (send != 1 || recv < 3)
            return 0;
        output[0] = 0;
        output[1] = 0x10;
        output[2] = status;
        return 1u | (recv > 3 ? 2u : 0u);
    case 7:
        if (send != 2 || recv < 9)
            return 0;
        if (block == 0) {
            static const uint8_t control_bits[8] = {3, 0x86, 0, 0, 0x7F, 0x3F, 0, 0};
            for (unsigned i = 0; i < sizeof control_bits; ++i)
                output[i] = rtc->block[0][i] & control_bits[i];
        } else if (block == 1)
            memcpy(output, rtc->block[1], 8);
        else if (block == 2)
            encode_date(guest_seconds(m), output);
        else
            memset(output, 0, 8);
        output[8] = status;
        return 1u | (recv > 9 ? 2u : 0u);
    case 8:
        if (send != 10 || recv < 1 || block > 2)
            return 0;
        if (block == 0) {
            rtc->seconds = guest_seconds(m);
            rtc->tick = rl_n64_now(m);
            memcpy(rtc->block[0], input + 2, 8);
        } else if (rtc->block[0][0] & (1u << (block - 1))) {
            output[0] = status;
            return 1u | (recv > 1 ? 2u : 0u);
        } else if (block == 1) {
            memcpy(rtc->block[1], input + 2, 8);
        } else {
            uint64_t seconds;
            if (!decode_date(input + 2, &seconds))
                return 0;
            rtc->seconds = seconds;
            rtc->tick = rl_n64_now(m);
        }
        output[0] = rtc_status(rtc);
        rl_n64_cart_touch(m, SAVE_RTC);
        return 1u | (recv > 1 ? 2u : 0u);
    default:
        return 0;
    }
}

static const uint8_t save_magic[] = {'R', 'L', 'N', '6', '4', 'R', 'T', 1};

static uint64_t read_u64(const uint8_t *data)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value = value << 8 | data[i];
    return value;
}

static void write_u64(uint8_t *data, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i)
        data[i] = (uint8_t)(value >> (56 - i * 8));
}

bool rl_n64_rtc_save_load(rl_n64 *m, const uint8_t *data, size_t len)
{
    if (len != RL_N64_RTC_SAVE_SIZE || memcmp(data, save_magic, sizeof save_magic))
        return false;
    uint64_t seconds = read_u64(data + 8);
    uint64_t past_wall = read_u64(data + 16), wall = wall_seconds();
    if (seconds >= SECONDS_10000_YEARS || past_wall >= SECONDS_10000_YEARS)
        return false;
    n64_cart_rtc *rtc = &m->cart.rtc;
    memcpy(rtc->block, data + 24, sizeof rtc->block);
    if (!stopped(rtc) && wall > past_wall)
        seconds += wall - past_wall;
    rtc->seconds = seconds < SECONDS_10000_YEARS ? seconds : SECONDS_10000_YEARS - 1;
    rtc->tick = rl_n64_now(m);
    rtc->initialized = true;
    return true;
}

void rl_n64_rtc_save_write(const rl_n64 *m, uint8_t data[RL_N64_RTC_SAVE_SIZE])
{
    memcpy(data, save_magic, sizeof save_magic);
    write_u64(data + 8, guest_seconds(m));
    write_u64(data + 16, wall_seconds());
    memcpy(data + 24, m->cart.rtc.block, sizeof m->cart.rtc.block);
}
