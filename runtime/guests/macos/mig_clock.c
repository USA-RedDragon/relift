/**
 * @file mig_clock.c
 * @brief The clock (1000 to 1002) and clock_priv (1200, 1201) routines and clock_sleep_trap (62) as xnu's
 * clock_oldops.c answers them, checked against the Mac (oracle host1.c and timer1.c on Mac14,3, macOS 26.4.1). The
 * system clock counts mach_absolute_time in nanoseconds, the calendar clock is the wall clock; both a
 * mach_timespec_t of 32-bit seconds and nanoseconds. Only the system clock sleeps and keeps alarms; the calendar clock
 * answers KERN_FAILURE. The Mac's kernel serves no clock_priv routine to any port, so 1200 and 1201 are MIG_BAD_ID.
 */
#include "mig_req.h"

#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#endif

enum {
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    KERN_INVALID_VALUE = 18,
    KERN_INVALID_CAPABILITY = 20,
    CLOCK_GET_TIME_RES = 1,
    CLOCK_ALARM_CURRES = 3,
    CLOCK_ALARM_MINRES = 4,
    CLOCK_ALARM_MAXRES = 5,
    TIME_RELATIVE = 1,
    CLOCK_ALARM_REPLY = 3125107,
    NSEC = 1000000000,
};

/** @brief A clock's CLOCK_GET_TIME_RES on the Mac, and the system clock's alarm resolutions (both clocks). */
#define MAC_CLOCK_RES_NS 10000000

/** @brief The system clock's time in nanoseconds: mach_absolute_time's. */
static uint64_t system_ns(void) { return mac_abs_to_ns(mac_abs_now()); }

static void calendar(uint32_t t[2])
{
#if defined(_WIN32)
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    uint64_t v = (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) - 116444736000000000ull;
    t[0] = (uint32_t)(v / 10000000);
    t[1] = (uint32_t)(v % 10000000 * 100);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    t[0] = (uint32_t)ts.tv_sec;
    t[1] = (uint32_t)ts.tv_nsec;
#endif
}

static void split(uint64_t ns, uint32_t t[2])
{
    t[0] = (uint32_t)(ns / NSEC);
    t[1] = (uint32_t)(ns % NSEC);
}

/**
 * @brief check_time: -1 for a bad type or nanoseconds, else the alarm's time (made absolute) against now in t, and
 * whether it is still to come. Seconds add as the unsigned mach_timespec does.
 */
static int check_time(uint32_t type, uint32_t t[2], uint64_t now)
{
    if (type & ~(uint32_t)TIME_RELATIVE)
        return -1;
    if ((int32_t)t[1] < 0 || t[1] >= NSEC)
        return -1;
    if (type & TIME_RELATIVE) {
        uint32_t c[2];
        split(now, c);
        t[1] += c[1];
        if (t[1] >= NSEC) {
            t[1] -= NSEC;
            t[0]++;
        }
        t[0] += c[0];
    }
    return (uint64_t)t[0] * NSEC + t[1] > now;
}

void mac_clock_alarm_reply(mac_right r, int32_t code, uint32_t type)
{
    uint32_t b[6] = { 0, 1, (uint32_t)code, type, 0, 0 };
    split(system_ns(), b + 4);
    mac_ipc_kernel_msg(r, CLOCK_ALARM_REPLY, b, sizeof b);
}

/// coverage: macos/mig 1000
static uint32_t get_time(req *q, uint64_t kid)
{
    uint32_t t[2];
    if (kid == 0)
        split(system_ns(), t);
    else
        calendar(t);
    return ret_words(q, 0, t, 2);
}

/** @brief clock_get_attributes: the count must be 1 (the stub's larger count is cut to 1 by the server). */
/// coverage: macos/mig 1001
static uint32_t get_attributes(req *q, uint64_t kid)
{
    uint32_t flavor = rd32(q, BODY), n = rd32(q, 36);
    if (n > 1)
        n = 1;
    if (n != 1)
        return ret_only(q, KERN_FAILURE);
    uint32_t w[2] = { 1, 0 };
    switch (flavor) {
    case CLOCK_GET_TIME_RES: w[1] = MAC_CLOCK_RES_NS; break;
    case CLOCK_ALARM_CURRES:
    case CLOCK_ALARM_MINRES:
    case CLOCK_ALARM_MAXRES: w[1] = kid == 0 ? MAC_CLOCK_RES_NS : 0; break;
    default: return ret_only(q, KERN_INVALID_VALUE);
    }
    return ret_words(q, 0, w, 2);
}

/**
 * @brief clock_alarm(type, time) with the reply right of the request's port descriptor (any send or send-once
 * disposition): a time already past, or a bad one, is answered at once in a clock_alarm_reply message to that right;
 * otherwise the timer thread (mach_timer.c) sends it at the time. Either way the routine itself answers KERN_SUCCESS.
 */
/// coverage: macos/mig 1002
static uint32_t alarm(req *q, uint64_t kid)
{
    if (!complex_ok(q, 60))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (kid != 0)
        return fail(q, KERN_FAILURE);
    mac_right r = q->r[0];
    if (r.port == 0 || r.port == 0xffffffffu)
        return fail(q, KERN_INVALID_CAPABILITY);
    q->nr = 0;
    uint32_t type = rd32(q, 48), t[2] = { rd32(q, 52), rd32(q, 56) };
    uint64_t now = system_ns();
    int chk = check_time(type, t, now);
    if (chk <= 0) {
        mac_clock_alarm_reply(r, chk < 0 ? KERN_INVALID_VALUE : 0, type);
        return ret_only(q, 0);
    }
    if (!mac_timer_alarm(mac_ns_to_abs((uint64_t)t[0] * NSEC + t[1]), r, type))
        mac_clock_alarm_reply(r, KERN_FAILURE, type);
    return ret_only(q, 0);
}

/** @brief clock_set_time (1200) and clock_set_attributes (1201): no server on the Mac's kernel answers them, whatever
 * port they go to (oracle host1.c), so they are MIG_BAD_ID. */
static uint32_t clock_priv(req *q) { return fail(q, MIG_BAD_ID); }

uint32_t mac_mig_clock(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                       uint32_t *mr)
{
    req q;
    if ((*mr = req_begin(&q, buf, len, local, id, rcv)) != 0)
        return 0;
    bool clock = ko == MAC_KO_CLOCK;
    switch (id) {
    case 1000:
        if (!simple_ok(&q, 24))
            return fail(&q, MIG_BAD_ARGUMENTS);
        return clock ? get_time(&q, kid) : ret_only(&q, KERN_INVALID_ARGUMENT);
    case 1001:
        if (!simple_ok(&q, 40))
            return fail(&q, MIG_BAD_ARGUMENTS);
        return clock ? get_attributes(&q, kid) : ret_only(&q, KERN_INVALID_ARGUMENT);
    case 1002:
        if (!clock) {
            if (!complex_ok(&q, 60))
                return fail(&q, MIG_BAD_ARGUMENTS);
            return fail(&q, KERN_INVALID_ARGUMENT);
        }
        return alarm(&q, kid);
    default:
        return clock_priv(&q);
    }
}


/**
 * @brief clock_sleep_trap(clock, type, sec, nsec, wakeup): clock 0 is the system clock, another name must be a clock
 * (KERN_INVALID_ARGUMENT) and the system one (KERN_FAILURE for the calendar clock). A bad time is KERN_INVALID_VALUE.
 * The thread sleeps until the time, then the system clock's time is written to wakeup (when the time had passed
 * already, the time now); a bad wakeup address is ignored, as xnu ignores its copyout. A signal the thread takes ends
 * the sleep early with KERN_ABORTED, and wakeup gets the time it was to wake at, as clock_sleep_internal leaves its
 * alarm's time (oracle sleep1.c).
 */
/// coverage: macos/mach-traps 62
uint64_t mac_t_clock_sleep(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint32_t name = (uint32_t)a[0];
    uint64_t kid = 0;
    if (name) {
        if (mac_ipc_kobject(name, &kid) != MAC_KO_CLOCK)
            return KERN_INVALID_ARGUMENT;
        if (kid != 0)
            return KERN_FAILURE;
    }
    uint32_t t[2] = { (uint32_t)a[2], (uint32_t)a[3] };
    int chk = check_time((uint32_t)a[1], t, system_ns());
    int32_t kr = chk < 0 ? KERN_INVALID_VALUE : 0;
    if (chk > 0)
        kr = mac_signal_sleep_until(mac_ns_to_abs((uint64_t)t[0] * NSEC + t[1]));
    if (chk >= 0 && !kr)
        split(system_ns(), t);
    if (a[4])
        mac_copyout(a[4], t, sizeof t);
    return (uint64_t)(uint32_t)kr;
}
