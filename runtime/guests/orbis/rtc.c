#include "orbis_int.h"
#include "hle_handlers.h"

#include <stddef.h>
#include <stdio.h>
#include <time.h>

#define RTC_UNIX_EPOCH UINT64_C(62135596800000000)
#define RTC_VALUE UINT32_C(0x80b50003)

#define RTC_USEC UINT64_C(1000000)
#define RTC_DAY (UINT64_C(86400) * RTC_USEC)
#define RTC_POINTER UINT32_C(0x80b50002)
#define RTC_YEAR UINT32_C(0x80b50008)
#define RTC_MONTH UINT32_C(0x80b50009)
#define RTC_DAY_FIELD UINT32_C(0x80b5000a)
#define RTC_HOUR UINT32_C(0x80b5000b)
#define RTC_MINUTE UINT32_C(0x80b5000c)
#define RTC_SECOND UINT32_C(0x80b5000d)
#define RTC_FRACTION UINT32_C(0x80b5000e)

typedef struct rtc_date {
    uint16_t year, month, day, hour, minute, second;
    uint32_t microsecond;
} rtc_date;

_Static_assert(sizeof(rtc_date) == 16 && offsetof(rtc_date, microsecond) == 12, "Orbis RTC date layout");

static unsigned days_in_month(unsigned y, unsigned m)
{
    static const uint8_t lengths[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return lengths[m - 1] + (m == 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
}

uint64_t h_sceRtcGetTickResolution(rl_orbis_call *k)
{
    (void)k;
    return RTC_USEC;
}

static uint64_t rtc_add_unit(const rl_orbis_call *k, const char *api, uint64_t scale, int64_t count)
{
    const uint64_t dst = k->a[0], src = k->a[1];
    const bool ps5 = rl_orbis_ps5_space();
    if (!dst || !src) {
        if (!ps5 && !rl_orbis_local_control(api))
            rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "null tick operand needs an exact RELIFT_ORBIS_ASSUME entry");
        return RTC_POINTER;
    }
    uint64_t tick;
    if (((dst | src) & 7) || !rl_orbis_guest_accessible(dst, sizeof tick, RL_VM_W) ||
        !rl_orbis_guest_accessible(src, sizeof tick, RL_VM_R) || !rl_orbis_read(src, &tick, sizeof tick))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "unverified tick address or alignment");
    const uint64_t magnitude = count < 0 ? 0 - (uint64_t)count : (uint64_t)count;
    if (!ps5 && magnitude > INT64_MAX / scale)
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "unverified tick scale overflow");
    const uint64_t delta = magnitude * scale;
    if (!ps5 && delta > (count < 0 ? tick : UINT64_MAX - tick))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "unverified tick result overflow");
    const uint64_t result = count < 0 ? tick - delta : tick + delta;
    if (!rl_orbis_write(dst, &result, sizeof result))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "tick output could not be written");
    return 0;
}

uint64_t h_sceRtcTickAddDays(rl_orbis_call *k)
{
    return rtc_add_unit(k, "sceRtcTickAddDays", RTC_DAY, (int32_t)k->a[2]);
}

uint64_t h_sceRtcTickAddHours(rl_orbis_call *k)
{
    return rtc_add_unit(k, "sceRtcTickAddHours", 3600 * RTC_USEC, (int32_t)k->a[2]);
}

uint64_t h_sceRtcTickAddMicroseconds(rl_orbis_call *k)
{
    return rtc_add_unit(k, "sceRtcTickAddMicroseconds", 1, (int64_t)k->a[2]);
}

uint64_t h_sceRtcTickAddMinutes(rl_orbis_call *k)
{
    return rtc_add_unit(k, "sceRtcTickAddMinutes", 60 * RTC_USEC, (int64_t)k->a[2]);
}

uint64_t h_sceRtcTickAddSeconds(rl_orbis_call *k)
{
    return rtc_add_unit(k, "sceRtcTickAddSeconds", RTC_USEC, (int64_t)k->a[2]);
}

uint64_t h_sceRtcTickAddTicks(rl_orbis_call *k)
{
    return rtc_add_unit(k, "sceRtcTickAddTicks", 1, (int64_t)k->a[2]);
}

uint64_t h_sceRtcTickAddWeeks(rl_orbis_call *k)
{
    return rtc_add_unit(k, "sceRtcTickAddWeeks", 7 * RTC_DAY, (int32_t)k->a[2]);
}

static unsigned days_before_year(unsigned year)
{
    const unsigned y = year - 1;
    return 365 * y + y / 4 - y / 100 + y / 400;
}

static uint32_t date_to_tick(rtc_date d, uint64_t *tick)
{
    if (d.year < 1 || d.year > 9999)
        return RTC_YEAR;
    if (d.month < 1 || d.month > 12)
        return RTC_MONTH;
    if (d.day < 1 || d.day > days_in_month(d.year, d.month))
        return RTC_DAY_FIELD;
    if (d.hour >= 24)
        return RTC_HOUR;
    if (d.minute >= 60)
        return RTC_MINUTE;
    if (d.second >= 60)
        return RTC_SECOND;
    if (d.microsecond >= RTC_USEC)
        return RTC_FRACTION;
    unsigned days = days_before_year(d.year) + d.day - 1;
    for (unsigned month = 1; month < d.month; month++)
        days += days_in_month(d.year, month);
    *tick = days * RTC_DAY + (d.hour * 3600u + d.minute * 60u + d.second) * RTC_USEC + d.microsecond;
    return 0;
}

uint64_t h_sceRtcCheckValid(rl_orbis_call *k)
{
    const char *api = "sceRtcCheckValid";
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "calendar validation needs an exact RELIFT_ORBIS_ASSUME entry");
    const uint64_t address = k->a[0];
    if (!address)
        return RTC_POINTER;
    rtc_date input;
    if (address % _Alignof(rtc_date) || !rl_orbis_guest_accessible(address, sizeof input, RL_VM_R) ||
        !rl_orbis_read(address, &input, sizeof input))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "unverified calendar address or alignment");
    uint64_t tick;
    return date_to_tick(input, &tick);
}

uint64_t h_sceRtcGetDaysInMonth(rl_orbis_call *k)
{
    const char *api = "sceRtcGetDaysInMonth";
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "month length needs an exact RELIFT_ORBIS_ASSUME entry");
    const int32_t year = (int32_t)k->a[0], month = (int32_t)k->a[1];
    if (year < 1)
        return RTC_YEAR;
    if (year > 9999)
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "unverified year beyond calendar range");
    if (month < 1 || month > 12)
        return RTC_MONTH;
    return days_in_month((unsigned)year, (unsigned)month);
}

static rtc_date tick_to_date(uint64_t tick)
{
    const unsigned days = (unsigned)(tick / RTC_DAY);
    unsigned year = 1, hi = 10000;
    while (hi - year > 1) {
        const unsigned mid = (hi + year) / 2;
        if (days_before_year(mid) <= days)
            year = mid;
        else
            hi = mid;
    }
    unsigned day = days - days_before_year(year), month = 1;
    for (unsigned length; day >= (length = days_in_month(year, month)); month++)
        day -= length;
    const unsigned sec = (unsigned)(tick % RTC_DAY / RTC_USEC);
    return (rtc_date){ year, month, day + 1, sec / 3600, sec / 60 % 60, sec % 60, tick % RTC_USEC };
}

uint64_t h_sceRtcGetTick(rl_orbis_call *k)
{
    rtc_date date;
    uint64_t tick;
    if (!rl_orbis_guest_accessible(k->a[0], sizeof date, RL_VM_R) ||
        !rl_orbis_guest_accessible(k->a[1], sizeof tick, RL_VM_W) ||
        !rl_orbis_read(k->a[0], &date, sizeof date))
        return RTC_POINTER;
    const uint32_t error = date_to_tick(date, &tick);
    if (error)
        return error;
    return rl_orbis_write(k->a[1], &tick, sizeof tick) ? 0 : RTC_POINTER;
}

uint64_t h_sceRtcSetTick(rl_orbis_call *k)
{
    uint64_t tick;
    if (!rl_orbis_guest_accessible(k->a[0], sizeof(rtc_date), RL_VM_W) ||
        !rl_orbis_guest_accessible(k->a[1], sizeof tick, RL_VM_R) ||
        !rl_orbis_read(k->a[1], &tick, sizeof tick))
        return RTC_POINTER;
    if (tick >= days_before_year(10000) * RTC_DAY)
        rl_orbis_stop("orbis-rtc", "sceRtcSetTick: tick beyond the supported calendar");
    const rtc_date date = tick_to_date(tick);
    return rl_orbis_write(k->a[0], &date, sizeof date) ? 0 : RTC_POINTER;
}

static uint64_t utc_tick(struct timespec ts, const char *api)
{
    const int64_t seconds = ts.tv_sec;
    if (seconds < -(int64_t)(RTC_UNIX_EPOCH / RTC_USEC) ||
        seconds >= (int64_t)((days_before_year(10000) * RTC_DAY - RTC_UNIX_EPOCH) / RTC_USEC))
        rl_orbis_stop("orbis-rtc", "%s: host time beyond the supported calendar", api);
    return (uint64_t)((int64_t)(RTC_UNIX_EPOCH / RTC_USEC) + seconds) * RTC_USEC + (uint64_t)ts.tv_nsec / 1000;
}

static struct timespec wall_time(const char *api)
{
    struct timespec ts;
    if (!timespec_get(&ts, TIME_UTC))
        rl_orbis_stop("orbis-rtc", "%s: no host realtime clock", api);
    return ts;
}

static bool local_calendar(time_t seconds, struct tm *out)
{
#ifdef _WIN32
    return localtime_s(out, &seconds) == 0;
#else
    return localtime_r(&seconds, out) != NULL;
#endif
}

static bool offset_tick(uint64_t tick, int32_t minutes, uint64_t *out)
{
    const int64_t delta = (int64_t)minutes * 60 * (int64_t)RTC_USEC;
    if ((delta < 0 && tick < (uint64_t)-delta) ||
        (delta > 0 && tick > UINT64_MAX - (uint64_t)delta))
        return false;
    *out = tick + (uint64_t)delta;
    return *out < days_before_year(10000) * RTC_DAY;
}

uint64_t h_sceRtcGetCurrentTick(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-rtc", "sceRtcGetCurrentTick", "native current-tick ABI is not verified");
}

/** @brief PS5 12.40 measured success with one 64-bit Gregorian microsecond tick.
 * Relift models a previously synchronized clock using host UTC even when offline;
 * this is a policy choice, not a measured offline result. Relift uses no network.
 */
uint64_t h_sceRtcGetCurrentNetworkTick(rl_orbis_call *k)
{
    const char *api = "sceRtcGetCurrentNetworkTick";
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof(uint64_t), RL_VM_W))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "network tick output pointer error is not verified");
    const uint64_t tick = utc_tick(wall_time(api), api);
    if (!rl_orbis_write(k->a[0], &tick, sizeof tick))
        rl_orbis_stop_import_args(k->a, "orbis-rtc", api, "network tick output could not be written");
    return 0;
}

uint64_t h_sceRtcGetCurrentClock(rl_orbis_call *k)
{
    if (!rl_orbis_guest_accessible(k->a[0], sizeof(rtc_date), RL_VM_W))
        return RTC_POINTER;
    const char *api = "sceRtcGetCurrentClock";
    uint64_t tick;
    if (!offset_tick(utc_tick(wall_time(api), api), (int32_t)k->a[1], &tick))
        rl_orbis_stop("orbis-rtc", "%s: offset moves clock outside supported calendar", api);
    const rtc_date date = tick_to_date(tick);
    return rl_orbis_write(k->a[0], &date, sizeof date) ? 0 : RTC_POINTER;
}

uint64_t h_sceRtcGetCurrentClockLocalTime(rl_orbis_call *k)
{
    if (!rl_orbis_guest_accessible(k->a[0], sizeof(rtc_date), RL_VM_W))
        return RTC_POINTER;
    const char *api = "sceRtcGetCurrentClockLocalTime";
    const struct timespec ts = wall_time(api);
    struct tm local;
    if (!local_calendar(ts.tv_sec, &local) || local.tm_year < -1899 || local.tm_year > 8099)
        rl_orbis_stop("orbis-rtc", "%s: host local time unavailable", api);
    const rtc_date date = { local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
        local.tm_hour, local.tm_min, local.tm_sec, (uint32_t)(ts.tv_nsec / 1000) };
    return rl_orbis_write(k->a[0], &date, sizeof date) ? 0 : RTC_POINTER;
}

uint64_t h_sceRtcGetTime_t(rl_orbis_call *k)
{
    rtc_date date;
    if (!rl_orbis_guest_accessible(k->a[0], sizeof date, RL_VM_R) ||
        !rl_orbis_guest_accessible(k->a[1], sizeof(int64_t), RL_VM_W) ||
        !rl_orbis_read(k->a[0], &date, sizeof date))
        return RTC_POINTER;
    uint64_t tick;
    const uint32_t error = date_to_tick(date, &tick);
    if (error)
        return error;
    const bool pre_epoch = tick < RTC_UNIX_EPOCH;
    const int64_t seconds = pre_epoch ? 0 : (int64_t)((tick - RTC_UNIX_EPOCH) / RTC_USEC);
    if (!rl_orbis_write(k->a[1], &seconds, sizeof seconds))
        return RTC_POINTER;
    return pre_epoch ? RTC_YEAR : 0;
}

uint64_t h_sceRtcSetTime_t(rl_orbis_call *k)
{
    if (k->a[1] > INT64_MAX)
        return RTC_VALUE;
    rl_orbis_stop_import_args(k->a, "orbis-rtc", "sceRtcSetTime_t", "nonnegative Unix seconds conversion is not verified");
}

uint64_t h_sceRtcFormatRFC3339(rl_orbis_call *k)
{
    const int32_t offset = (int32_t)k->a[2];
    if (offset < -1439 || offset > 1439)
        return RTC_VALUE;
    const size_t size = offset ? sizeof "0001-01-01T00:00:00.00+00:00" : sizeof "0001-01-01T00:00:00.00Z";
    if (!rl_orbis_guest_accessible(k->a[0], size, RL_VM_W))
        return RTC_POINTER;
    uint64_t tick;
    if (k->a[1]) {
        if (!rl_orbis_guest_accessible(k->a[1], sizeof tick, RL_VM_R) ||
            !rl_orbis_read(k->a[1], &tick, sizeof tick))
            return RTC_POINTER;
    } else {
        const char *api = "sceRtcFormatRFC3339";
        tick = utc_tick(wall_time(api), api);
    }
    if (!offset_tick(tick, offset, &tick))
        rl_orbis_stop("orbis-rtc", "sceRtcFormatRFC3339: offset moves tick outside supported calendar");
    const rtc_date d = tick_to_date(tick);
    char out[sizeof "0001-01-01T00:00:00.00+00:00"];
    const int len = snprintf(out, sizeof out, "%04u-%02u-%02uT%02u:%02u:%02u.%02u", (unsigned)d.year,
        (unsigned)d.month, (unsigned)d.day, (unsigned)d.hour, (unsigned)d.minute, (unsigned)d.second,
        (unsigned)d.microsecond / 10000);
    if (len != (int)sizeof "0001-01-01T00:00:00.00" - 1)
        rl_orbis_stop("orbis-rtc", "sceRtcFormatRFC3339: unexpected formatted calendar length");
    if (offset) {
        const unsigned minutes = offset < 0 ? (unsigned)-offset : (unsigned)offset;
        snprintf(out + len, sizeof out - (size_t)len, "%c%02u:%02u", offset < 0 ? '-' : '+',
            minutes / 60, minutes % 60);
    } else {
        out[len] = 'Z';
        out[len + 1] = 0;
    }
    return rl_orbis_write(k->a[0], out, size) ? 0 : RTC_POINTER;
}
