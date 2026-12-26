#include "orbis_int.h"
#include "hle_handlers.h"
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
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
    g_start_tsc = rl_guest_clock_ns();
    g_cpu_available = process_cpu_ns(&g_start_cpu_ns);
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

uint64_t h_sceKernelGetProcessTime(rl_orbis_call *k)
{
    (void)k;
    uint64_t ns;
    if (!g_cpu_available || !process_cpu_ns(&ns))
        rl_orbis_stop("orbis-time", "sceKernelGetProcessTime: no host process CPU clock");
    return (ns - g_start_cpu_ns) / NS_PER_US;
}

static uint64_t copy_time(uint64_t out, int64_t seconds, int64_t subsecond)
{
    int64_t value[2] = { seconds, subsecond };
    return rl_orbis_sce_error(out && rl_orbis_guest_accessible(out, sizeof value, RL_VM_W) && rl_orbis_write(out, value, sizeof value) ? 0 : RL_ORBIS_EFAULT);
}

static struct timespec realtime(void)
{
    struct timespec ts;
    if (!timespec_get(&ts, TIME_UTC))
        rl_orbis_stop("orbis-time", "no host realtime clock");
    return ts;
}

uint64_t h_sceKernelClockGettime(rl_orbis_call *k)
{
    switch ((uint32_t)k->a[0]) {
    case 0: {
        struct timespec ts = realtime();
        return copy_time(k->a[1], (int64_t)ts.tv_sec, ts.tv_nsec);
    }
    case 4: {
        uint64_t ns = rl_guest_clock_ns();
        return copy_time(k->a[1], (int64_t)(ns / NS_PER_S), (int64_t)(ns % NS_PER_S));
    }
    default:
        rl_orbis_stop("orbis-time", "sceKernelClockGettime: unsupported clock ID %#x", (uint32_t)k->a[0]);
    }
}

uint64_t h_sceKernelGettimeofday(rl_orbis_call *k)
{
    struct timespec ts = realtime();
    return copy_time(k->a[0], (int64_t)ts.tv_sec, ts.tv_nsec / (int64_t)NS_PER_US);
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
    rl_sleep_ns((uint64_t)v[0] * NS_PER_S + (uint64_t)v[1]);
    return k->a[1] ? copy_time(k->a[1], 0, 0) : 0;
}
