#include "orbis_int.h"
#include "hle_handlers.h"
#include "relift/mutex.h"
#include <stdio.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/resource.h>
#endif

#define NS_PER_S UINT64_C(1000000000)
#define NS_PER_US UINT64_C(1000)

static uint64_t g_start_tsc;
static uint64_t g_start_cpu_ns;
static bool g_cpu_available;

static bool process_cpu_ns(uint64_t *out)
{
#if defined(_WIN32)
    FILETIME creation, exit, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user))
        return false;
    uint64_t k = ((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
    uint64_t u = ((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime;
    *out = (k + u) * 100;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
        return false;
    *out = (uint64_t)ts.tv_sec * NS_PER_S + (uint64_t)ts.tv_nsec;
#endif
    return true;
}

void rl_orbis_time_reset(void)
{
    rl_orbis_timers_reset();
    g_start_tsc = rl_guest_clock_ns();
    g_cpu_available = process_cpu_ns(&g_start_cpu_ns);
}

enum { TIMER_FIRST = 3, TIMER_SLOTS = 32, TIMER_REALTIME = 0, TIMER_MONOTONIC = 4, TIMER_ABSOLUTE = 1 };

typedef struct guest_timer {
    uint64_t due, interval;
    bool used, absolute_mono;
    uint32_t clock;
} guest_timer;

static guest_timer g_timers[TIMER_SLOTS];
static rl_mutex g_timer_lock = RL_MUTEX_INIT;
static rl_cond g_timer_change = RL_COND_INIT;
static pthread_t g_timer_worker;
static bool g_timer_running, g_timer_end;

static void *timer_worker(void *arg)
{
    (void)arg;
    rl_mutex_lock(&g_timer_lock);
    while (!g_timer_end) {
        const uint64_t host_now = rl_clock_ns();
        uint64_t wait = UINT64_MAX;
        for (unsigned id = 0; id < TIMER_SLOTS; ++id) {
            guest_timer *t = &g_timers[id];
            if (!t->due)
                continue;
            const uint64_t now = t->absolute_mono ? rl_guest_clock_ns() : host_now;
            if (now >= t->due) {
                const uint64_t next = t->interval ? t->interval - (now - t->due) % t->interval : 0;
                t->due = next && next <= UINT64_MAX - now ? now + next : 0;
                rl_orbis_timer_alarm(id);
            }
            if (t->due && t->due - now < wait)
                wait = t->due - now;
        }
        const int64_t block = wait == UINT64_MAX ? -1 : wait > NS_PER_S ? (int64_t)NS_PER_S : (int64_t)wait;
        (void)rl_cond_wait(&g_timer_change, &g_timer_lock, block);
    }
    rl_mutex_unlock(&g_timer_lock);
    return NULL;
}

void rl_orbis_timers_reset(void)
{
    rl_mutex_lock(&g_timer_lock);
    memset(g_timers, 0, sizeof g_timers);
    const bool running = g_timer_running;
    g_timer_end = true;
    rl_cond_broadcast(&g_timer_change);
    rl_mutex_unlock(&g_timer_lock);
    if (running)
        (void)pthread_join(g_timer_worker, NULL);
    rl_mutex_lock(&g_timer_lock);
    g_timer_running = false;
    g_timer_end = false;
    rl_orbis_timer_cancel(0);
    for (unsigned i = TIMER_FIRST; i < TIMER_SLOTS; ++i)
        rl_orbis_timer_cancel(i);
    rl_mutex_unlock(&g_timer_lock);
}

typedef enum timer_duration_status {
    TIMER_DURATION_VALID, TIMER_DURATION_INVALID, TIMER_DURATION_OUTSIDE_RANGE
} timer_duration_status;

static timer_duration_status timer_duration(const int64_t words[2], bool interval, uint64_t *ns)
{
    const uint64_t scale = interval ? NS_PER_US : 1;
    if (words[0] < 0 || words[1] < 0 || (uint64_t)words[1] >= NS_PER_S / scale ||
        (interval && words[0] > INT32_MAX / 2))
        return TIMER_DURATION_INVALID;
    if ((uint64_t)words[0] > (INT64_MAX - (uint64_t)words[1] * scale) / NS_PER_S)
        return TIMER_DURATION_OUTSIDE_RANGE;
    *ns = (uint64_t)words[0] * NS_PER_S + (uint64_t)words[1] * scale;
    return TIMER_DURATION_VALID;
}

static void timer_words(const guest_timer *t, uint64_t host_now, bool interval, int64_t words[4])
{
    const uint64_t divisor = interval ? NS_PER_US : 1;
    const uint64_t now = t->absolute_mono ? rl_guest_clock_ns() : host_now;
    const uint64_t left = t->due > now ? t->due - now : 0;
    words[0] = (int64_t)(t->interval / NS_PER_S);
    words[1] = (int64_t)(t->interval % NS_PER_S / divisor);
    words[2] = (int64_t)(left / NS_PER_S);
    words[3] = (int64_t)(left % NS_PER_S / divisor);
}

static bool timer_copy_out(uint64_t addr, const void *data, size_t size)
{
    return addr && rl_orbis_guest_accessible(addr, size, RL_VM_W) && rl_orbis_write(addr, data, size);
}

static const char *timer_create_call(const rl_orbis_call *k, int64_t *result)
{
    const uint32_t clock = (uint32_t)k->a[0];
    if (k->a[1]) {
        if (!rl_orbis_guest_accessible(k->a[1], 80, RL_VM_R)) {
            *result = -RL_ORBIS_EFAULT;
            return NULL;
        }
        return "ktimer_create: explicit notification modes are not modeled";
    }
    if (clock != TIMER_REALTIME && clock != TIMER_MONOTONIC)
        return "ktimer_create: clock is not modeled";
    rl_mutex_lock(&g_timer_lock);
    uint32_t id = TIMER_FIRST;
    while (id < TIMER_SLOTS && g_timers[id].used)
        ++id;
    const char *stop = NULL;
    if (id == TIMER_SLOTS) {
        stop = "ktimer_create: guest timer limit is not verified";
    } else if (timer_copy_out(k->a[2], &id, sizeof id)) {
        g_timers[id] = (guest_timer){ .used = true, .clock = clock };
        *result = 0;
    } else {
        *result = -RL_ORBIS_EFAULT;
    }
    rl_mutex_unlock(&g_timer_lock);
    return stop;
}

const char *rl_orbis_sys_timer(const rl_orbis_call *k, uint32_t nr, int64_t *result)
{
    if (nr == 235)
        return timer_create_call(k, result);
    const bool interval = nr == 83 || nr == 86;
    const bool set = nr == 237 || (nr == 83 && k->a[1]);
    const uint32_t id = (uint32_t)k->a[0];
    const uint64_t input = nr == 237 ? k->a[2] : k->a[1];
    const uint64_t output = nr == 83 ? k->a[2] : nr == 237 ? k->a[3] : k->a[1];
    int64_t words[4];
    if (set && (!input || !rl_orbis_guest_accessible(input, sizeof words, RL_VM_R) ||
                !rl_orbis_read(input, words, sizeof words))) {
        *result = -RL_ORBIS_EFAULT;
        return NULL;
    }
    *result = -RL_ORBIS_EINVAL;
    if ((interval && id > 2) || (!interval && (id < TIMER_FIRST || id >= TIMER_SLOTS)))
        return NULL;
    if (interval && id)
        return nr == 83 ? "setitimer: CPU-accounted timers are not modeled" : "getitimer: CPU-accounted timers are not modeled";
    rl_mutex_lock(&g_timer_lock);
    guest_timer *t = &g_timers[id];
    const char *stop = NULL;
    const uint64_t now = rl_clock_ns();
    if (!interval && !t->used)
        goto finish;
    if (nr == 236) {
        *t = (guest_timer){ 0 };
        rl_orbis_timer_cancel(id);
        rl_cond_broadcast(&g_timer_change);
    } else if (nr != 239) {
        int64_t old[4];
        timer_words(t, now, interval, old);
        if (set) {
            uint64_t value, period = 0;
            const timer_duration_status initial = timer_duration(words + 2, interval, &value);
            if (initial == TIMER_DURATION_INVALID)
                goto finish;
            const timer_duration_status repeat = (words[2] || words[3]) ? timer_duration(words, interval, &period)
                                                                         : TIMER_DURATION_VALID;
            if (repeat == TIMER_DURATION_INVALID)
                goto finish;
            if (initial == TIMER_DURATION_OUTSIDE_RANGE || repeat == TIMER_DURATION_OUTSIDE_RANGE) {
                stop = interval ? "setitimer: duration outside host clock range" : "ktimer_settime: duration outside host clock range";
                goto finish;
            }
            const uint32_t flags = interval ? 0 : (uint32_t)k->a[1];
            const bool absolute_mono = flags == TIMER_ABSOLUTE && t->clock == TIMER_MONOTONIC;
            if (!interval && ((flags && !absolute_mono) || period || (value && rl_orbis_timer_waiting(id)))) {
                stop = "ktimer_settime: requested flags, periodic timer or pending-notification rearm not modeled";
                goto finish;
            }
            if (!absolute_mono && value > UINT64_MAX - now) {
                stop = interval ? "setitimer: deadline outside host clock range" : "ktimer_settime: deadline outside host clock range";
                goto finish;
            }
            if (value && !g_timer_running) {
                if (pthread_create(&g_timer_worker, NULL, timer_worker, NULL)) {
                    *result = -RL_ORBIS_EAGAIN;
                    goto finish;
                }
                g_timer_running = true;
            }
            t->due = !value ? 0 : absolute_mono ? value : now + value;
            t->interval = period;
            t->absolute_mono = absolute_mono;
            rl_cond_broadcast(&g_timer_change);
        }
        if ((!set || output) && !timer_copy_out(output, old, sizeof old)) {
            *result = -RL_ORBIS_EFAULT;
            goto finish;
        }
    }
    *result = 0;
finish:
    rl_mutex_unlock(&g_timer_lock);
    return stop;
}

uint64_t h_sceKernelReadTsc(rl_orbis_call *k)
{
    (void)k;
    return rl_guest_clock_ns();
}

uint64_t h_sceKernelGetTscFrequency(rl_orbis_call *k)
{
    (void)k;
    return NS_PER_S;
}

uint64_t h_sceKernelGetProcessTimeCounter(rl_orbis_call *k)
{
    (void)k;
    return rl_guest_clock_ns() - g_start_tsc;
}

uint64_t h_sceKernelGetProcessTimeCounterFrequency(rl_orbis_call *k) { return h_sceKernelGetTscFrequency(k); }

uint64_t rl_orbis_elapsed_us(void)
{
    return (rl_guest_clock_ns() - g_start_tsc) / NS_PER_US;
}

uint64_t h_sceKernelGetProcessTime(rl_orbis_call *k)
{
    (void)k;
    if (!rl_orbis_is_ps5())
        return rl_orbis_elapsed_us();
    uint64_t ns;
    if (!g_cpu_available || !process_cpu_ns(&ns))
        rl_orbis_stop("orbis-time", "sceKernelGetProcessTime: no host process CPU clock");
    return (ns - g_start_cpu_ns) / NS_PER_US;
}

static int copy_time(uint64_t out, int64_t seconds, int64_t subsecond)
{
    int64_t value[2] = { seconds, subsecond };
    return out && rl_orbis_guest_accessible(out, sizeof value, RL_VM_W) && rl_orbis_write(out, value, sizeof value) ? 0 : RL_ORBIS_EFAULT;
}

static struct timespec realtime(void)
{
    struct timespec ts;
    if (!timespec_get(&ts, TIME_UTC))
        rl_orbis_stop("orbis-time", "no host realtime clock");
    return ts;
}

typedef enum guest_clock {
    CLOCK_UNSUPPORTED, CLOCK_WALL, CLOCK_MONO, CLOCK_BOOT, CLOCK_WHOLE_SECOND,
    CLOCK_PROCESS_USER, CLOCK_PROCESS_TOTAL, CLOCK_THREAD_TOTAL, CLOCK_PROCESS_ELAPSED, CLOCK_PROCESS_MICRO
} guest_clock;

/** FreeBSD 11.0 ABI IDs: https://github.com/freebsd/freebsd-src/blob/8d2708de5d6112a492744d367cfdfb8fd219227a/sys/sys/time.h#L338-L352
 * PS5 12.00 title and 13.59/13.60 payload measurements: https://github.com/boykopovar/AnyPS5/issues/15725
 * PS5 diverges at 15 (elapsed time, no resolution query) and 21 (process CPU at microsecond precision).
 * FAST uses the corresponding precise host source; the original cached update cadence is not modeled.
 */
static const guest_clock clock_ids[] = {
    [0] = CLOCK_WALL, [1] = CLOCK_PROCESS_USER, [2] = CLOCK_PROCESS_TOTAL,
    [4] = CLOCK_MONO, [5] = CLOCK_BOOT, [7] = CLOCK_BOOT, [8] = CLOCK_BOOT,
    [9] = CLOCK_WALL, [10] = CLOCK_WALL, [11] = CLOCK_MONO, [12] = CLOCK_MONO,
    [13] = CLOCK_WHOLE_SECOND, [14] = CLOCK_THREAD_TOTAL, [15] = CLOCK_PROCESS_TOTAL,
};

static struct timespec nanos(uint64_t ns)
{
    return (struct timespec){ .tv_sec = (time_t)(ns / NS_PER_S), .tv_nsec = (long)(ns % NS_PER_S) };
}

#if defined(_WIN32)
typedef void (WINAPI *precise_clock)(PULONGLONG);
static INIT_ONCE boot_once = INIT_ONCE_STATIC_INIT;
static precise_clock boot_sample;

static BOOL CALLBACK resolve_boot_clock(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    (void)once;
    (void)parameter;
    (void)context;
    HMODULE base = GetModuleHandleW(L"kernelbase.dll");
    if (base)
        boot_sample = (precise_clock)(uintptr_t)GetProcAddress(base, "QueryUnbiasedInterruptTimePrecise");
    return TRUE;
}

static bool boot_clock_sample(bool resolution, struct timespec *ts)
{
    if (!InitOnceExecuteOnce(&boot_once, resolve_boot_clock, NULL, NULL))
        return false;
    ULONGLONG ticks = 1;
    if (!resolution) {
        if (boot_sample)
            boot_sample(&ticks);
        else if (!QueryUnbiasedInterruptTime(&ticks))
            return false;
    } else if (!boot_sample) {
        DWORD adjustment, increment;
        BOOL disabled;
        if (!GetSystemTimeAdjustment(&adjustment, &increment, &disabled) || !increment)
            return false;
        ticks = increment;
    }
    *ts = nanos(ticks * 100);
    return true;
}

static uint64_t file_ticks(FILETIME t)
{
    return ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
}

static bool clock_sample(guest_clock clock, bool resolution, struct timespec *ts)
{
    if (clock == CLOCK_BOOT)
        return boot_clock_sample(resolution, ts);
    if (clock == CLOCK_WALL) {
        if (!resolution) {
            FILETIME ft;
            GetSystemTimePreciseAsFileTime(&ft);
            const uint64_t epoch = UINT64_C(116444736000000000), ticks = file_ticks(ft);
            if (ticks < epoch)
                return false;
            *ts = nanos((ticks - epoch) * 100);
            return true;
        }
    } else if (clock == CLOCK_MONO) {
        LARGE_INTEGER f;
        if (resolution && (!QueryPerformanceFrequency(&f) || f.QuadPart <= 0))
            return false;
        *ts = nanos(resolution ? (NS_PER_S + (uint64_t)f.QuadPart - 1) / (uint64_t)f.QuadPart : rl_guest_clock_ns());
        return true;
    } else if (!resolution) {
        FILETIME creation, exit, kernel, user;
        BOOL ok = clock == CLOCK_THREAD_TOTAL ? GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)
                                              : GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user);
        if (!ok)
            return false;
        uint64_t ticks = file_ticks(user) + (clock == CLOCK_PROCESS_USER ? 0 : file_ticks(kernel));
        *ts = nanos(ticks * 100);
        return true;
    }
    *ts = nanos(100);
    return true;
}
#else
static bool clock_sample(guest_clock clock, bool resolution, struct timespec *ts)
{
    clockid_t id = CLOCK_REALTIME;
    if (clock == CLOCK_MONO && !resolution) {
        *ts = nanos(rl_guest_clock_ns());
        return true;
    }
    if (clock == CLOCK_PROCESS_USER) {
        if (!resolution) {
            struct rusage usage;
            if (getrusage(RUSAGE_SELF, &usage) != 0)
                return false;
            *ts = (struct timespec){ .tv_sec = usage.ru_utime.tv_sec, .tv_nsec = usage.ru_utime.tv_usec * 1000 };
        } else {
            *ts = nanos(1000);
        }
        return true;
    }
    switch (clock) {
    case CLOCK_BOOT:
#if defined(__APPLE__)
        id = CLOCK_UPTIME_RAW;
#else
        id = CLOCK_MONOTONIC;
#endif
        break;
    case CLOCK_MONO: id = CLOCK_MONOTONIC; break;
    case CLOCK_PROCESS_TOTAL: id = CLOCK_PROCESS_CPUTIME_ID; break;
    case CLOCK_THREAD_TOTAL:
#if defined(CLOCK_THREAD_CPUTIME_ID)
        id = CLOCK_THREAD_CPUTIME_ID;
        break;
#else
        return false;
#endif
    default: break;
    }
    return (resolution ? clock_getres(id, ts) : clock_gettime(id, ts)) == 0;
}
#endif

#define CPU_CLOCK_TAG UINT32_C(0x80000000)
#define PROCESS_CLOCK_TAG UINT32_C(0x40000000)

int64_t rl_orbis_sys_clock_getcpuclockid2(rl_orbis_call *k)
{
    uint32_t id = (uint32_t)k->a[0];
    switch ((uint32_t)k->a[1]) {
    case 0:
        if (k->a[0] && id != RL_ORBIS_PROC_PID)
            return -RL_ORBIS_ESRCH;
        id = PROCESS_CLOCK_TAG | RL_ORBIS_PROC_PID;
        break;
    case 1:
        if (!k->a[0])
            id = (uint32_t)h_scePthreadGetthreadid(k);
        break;
    default: return -RL_ORBIS_EINVAL;
    }
    id |= CPU_CLOCK_TAG;
    const uint64_t out = k->a[2];
    return out && rl_orbis_guest_accessible(out, sizeof id, RL_VM_W) && rl_orbis_write(out, &id, sizeof id) ? 0 : -RL_ORBIS_EFAULT;
}

static int clock_time(rl_orbis_call *k, const char *name, bool resolution)
{
    uint32_t id = (uint32_t)k->a[0];
    guest_clock clock = id < sizeof clock_ids / sizeof clock_ids[0] ? clock_ids[id] : CLOCK_UNSUPPORTED;
    bool ps5 = rl_orbis_ps5_space();
    if (ps5 && (id & CPU_CLOCK_TAG)) {
        const uint32_t target = id & ~(CPU_CLOCK_TAG | PROCESS_CLOCK_TAG);
        if (id & PROCESS_CLOCK_TAG) {
            if (!resolution && target != RL_ORBIS_PROC_PID && !(target > 99999 && rl_orbis_guest_thread_live(target)))
                return RL_ORBIS_EINVAL;
            clock = CLOCK_PROCESS_MICRO;
        } else {
            if (!resolution && target != h_scePthreadGetthreadid(k)) {
                if (!rl_orbis_guest_thread_live(target))
                    return RL_ORBIS_EINVAL;
                rl_orbis_stop_import_args(k->a, "orbis-time", name, "peer thread CPU accounting unavailable");
            }
            clock = CLOCK_THREAD_TOTAL;
        }
    }
    if (ps5 && id == 15)
        clock = CLOCK_PROCESS_ELAPSED;
    if (ps5 && id == 21)
        clock = CLOCK_PROCESS_MICRO;
    if (!clock) {
        char reason[48];
        snprintf(reason, sizeof reason, "unsupported clock ID %#x", id);
        rl_orbis_stop_import_args(k->a, "orbis-time", name, reason);
    }
    struct timespec ts;
    if (clock == CLOCK_PROCESS_ELAPSED) {
        if (resolution)
            return RL_ORBIS_EINVAL;
        uint64_t now = rl_guest_clock_ns();
        ts = nanos(now >= g_start_tsc ? now - g_start_tsc : 0);
    } else if (clock == CLOCK_PROCESS_MICRO || (ps5 && clock == CLOCK_THREAD_TOTAL)) {
        guest_clock source = clock == CLOCK_PROCESS_MICRO ? CLOCK_PROCESS_TOTAL : CLOCK_THREAD_TOTAL;
        if (!clock_sample(source, resolution, &ts))
            rl_orbis_stop_import_args(k->a, "orbis-time", name, "host CPU clock unavailable");
        if (resolution)
            ts = nanos(NS_PER_US);
        else
            ts.tv_nsec -= ts.tv_nsec % (long)NS_PER_US;
    } else if (clock == CLOCK_WHOLE_SECOND && resolution) {
        ts = nanos(NS_PER_S);
    } else if (ps5 && resolution && (id == 1 || id == 2)) {
        ts = nanos(1000000);
    } else {
        if (!clock_sample(clock == CLOCK_WHOLE_SECOND ? CLOCK_WALL : clock, resolution, &ts))
            rl_orbis_stop_import_args(k->a, "orbis-time", name, "host clock unavailable");
        if (clock == CLOCK_WHOLE_SECOND)
            ts.tv_nsec = 0;
    }
    return resolution && !k->a[1] ? 0 : copy_time(k->a[1], (int64_t)ts.tv_sec, ts.tv_nsec);
}

static int wall_time(uint64_t out)
{
    struct timespec ts = realtime();
    return copy_time(out, (int64_t)ts.tv_sec, ts.tv_nsec / (int64_t)NS_PER_US);
}

int64_t rl_orbis_sys_gettimeofday(rl_orbis_call *k)
{
    const uint64_t tv = k->a[0], tz = k->a[1];
    int error = tv ? wall_time(tv) : 0;
    static const int32_t kernel_timezone[2] = { 0, 0 };
    if (!error && tz && (!rl_orbis_guest_accessible(tz, sizeof kernel_timezone, RL_VM_W) ||
                        !rl_orbis_write(tz, kernel_timezone, sizeof kernel_timezone)))
        error = RL_ORBIS_EFAULT;
    return -error;
}

uint64_t h_sceKernelClockGettime(rl_orbis_call *k)
{
    return rl_orbis_sce_error(clock_time(k, "sceKernelClockGettime", false));
}

uint64_t h_sceKernelClockGetres(rl_orbis_call *k)
{
    return rl_orbis_sce_error(clock_time(k, "sceKernelClockGetres", true));
}

uint64_t h_sceKernelGettimeofday(rl_orbis_call *k)
{
    return rl_orbis_sce_error(wall_time(k->a[0]));
}

uint64_t h_clock_gettime(rl_orbis_call *k)
{
    int e = clock_time(k, "clock_gettime", false);
    return e ? rl_orbis_fail(e) : 0;
}

uint64_t h_clock_getres(rl_orbis_call *k)
{
    int e = clock_time(k, "clock_getres", true);
    return e ? rl_orbis_fail(e) : 0;
}

uint64_t h_gettimeofday(rl_orbis_call *k)
{
    if (k->a[1])
        rl_orbis_stop_import_args(k->a, "orbis-time", "gettimeofday", "guest timezone output is not verified");
    if (!k->a[0])
        return 0;
    int e = wall_time(k->a[0]);
    return e ? rl_orbis_fail(e) : 0;
}

uint64_t h_sceKernelNanosleep(rl_orbis_call *k)
{
    int64_t v[2];
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof v, RL_VM_R) || !rl_orbis_read(k->a[0], v, sizeof v))
        return rl_orbis_sce_error(RL_ORBIS_EFAULT);
    if (v[0] < 0 || v[1] < 0 || (uint64_t)v[1] >= NS_PER_S ||
        (uint64_t)v[0] > (UINT64_MAX - (uint64_t)v[1] - 1000000) / NS_PER_S)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    if (k->a[1] && !rl_orbis_guest_accessible(k->a[1], sizeof v, RL_VM_W))
        return rl_orbis_sce_error(RL_ORBIS_EFAULT);
    rl_orbis_sleep((uint64_t)v[0] * NS_PER_S + (uint64_t)v[1], k->a[0]);
    return k->a[1] ? rl_orbis_sce_error(copy_time(k->a[1], 0, 0)) : 0;
}

int64_t rl_orbis_sys_clock(rl_orbis_call *k, bool resolution)
{
    if (resolution && !k->a[1] && !rl_orbis_ps5_space())
        return 0;
    return -clock_time(k, resolution ? "sys_clock_getres" : "sys_clock_gettime", resolution);
}

int64_t rl_orbis_sys_nanosleep(rl_orbis_call *k)
{
    int64_t req[2];
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof req, RL_VM_R) || !rl_orbis_read(k->a[0], req, sizeof req))
        return -RL_ORBIS_EFAULT;
    if (k->a[1] && !rl_orbis_guest_accessible(k->a[1], sizeof req, RL_VM_W))
        return -RL_ORBIS_EFAULT;
    if ((uint64_t)req[1] >= NS_PER_S)
        return -RL_ORBIS_EINVAL;
    if (req[0] < 0 || (!req[0] && !req[1]))
        return 0;
    return rl_orbis_nanosleep_request(k, req);
}

int64_t rl_orbis_nanosleep_request(rl_orbis_call *k, const int64_t req[2])
{
    const uint64_t max_slice = (UINT32_MAX - UINT64_C(1)) * (NS_PER_S / 1000);
    const int64_t secs = req[0] > INT32_MAX / 2 ? INT32_MAX / 2 : req[0];
    const int64_t excess = req[0] - secs;
    uint64_t remaining = (uint64_t)secs * NS_PER_S + (uint64_t)req[1];
    while (remaining) {
        const uint64_t slice = remaining > max_slice ? max_slice : remaining;
        uint64_t left;
        remaining -= slice;
        if (!rl_orbis_signal_sleep(k, slice, &left))
            continue;
        remaining += left;
        if (k->a[1] && copy_time(k->a[1], excess + (int64_t)(remaining / NS_PER_S), remaining % NS_PER_S))
            return -RL_ORBIS_EFAULT;
        return -RL_ORBIS_EINTR;
    }
    return 0;
}
