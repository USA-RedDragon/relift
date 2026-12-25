/**
 * @file mhost_m_win.c
 * @brief The host counters host_statistics and host_processor_info report (mhost.h), on Windows: the CPU times of the
 * whole machine from GetSystemTimes (reported as one CPU), memory from GlobalMemoryStatusEx. Windows keeps no load
 * average, so mh_load_avg fails and the layer reports none.
 */
#if defined(_WIN32)

#include "mhost.h"

#include <string.h>
#include <windows.h>

enum { D_EIO = 5 };

static uint64_t ft(FILETIME t) { return ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime; }

int64_t mh_load_avg(double out[3])
{
    out[0] = out[1] = out[2] = 0;
    return -D_EIO;
}

int64_t mh_cpu_ticks(uint64_t *ticks, uint32_t max)
{
    FILETIME idle, kernel, user;
    if (!GetSystemTimes(&idle, &kernel, &user))
        return -D_EIO;
    if (max) {
        ticks[0] = ft(user) / 100000;
        ticks[1] = (ft(kernel) - ft(idle)) / 100000;
        ticks[2] = ft(idle) / 100000;
        ticks[3] = 0;
    }
    return 1;
}

int64_t mh_vm_stats(mh_vmstat *out)
{
    memset(out, 0, sizeof *out);
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    if (!GlobalMemoryStatusEx(&m))
        return -D_EIO;
    out->free = m.ullAvailPhys;
    out->active = m.ullTotalPhys - m.ullAvailPhys;
    return 0;
}

#endif
