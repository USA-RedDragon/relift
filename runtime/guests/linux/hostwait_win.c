/**
 * @file hostwait_win.c
 * @brief waitid, wait4 and getrusage on a Windows host: the program runs
 * as one process with no children, so a wait finds none (ECHILD) and the
 * children's usage is zero. A process's or thread's usage has its CPU
 * times, peak working set and page faults; Windows counts no block I/O,
 * messages, signals or context switches per process.
 */
#include "hostwait.h"

#if defined(_WIN32)

#include <string.h>
#include <windows.h>
#include <psapi.h>

int64_t hwait_waitid(int idtype, int32_t id, uint32_t options, hwait_info *info, int64_t ru[18])
{
    (void)idtype;
    (void)id;
    (void)options;
    (void)info;
    (void)ru;
    return -L_ECHILD;
}

int64_t hwait_wait4(int32_t pid, int32_t *status, uint32_t options, int64_t ru[18])
{
    (void)pid;
    (void)status;
    (void)options;
    (void)ru;
    return -L_ECHILD;
}

static void times_of(const FILETIME *user, const FILETIME *kern, int64_t ru[18])
{
    uint64_t u = ((uint64_t)user->dwHighDateTime << 32 | user->dwLowDateTime) / 10;
    uint64_t k = ((uint64_t)kern->dwHighDateTime << 32 | kern->dwLowDateTime) / 10;
    ru[0] = (int64_t)(u / 1000000);
    ru[1] = (int64_t)(u % 1000000);
    ru[2] = (int64_t)(k / 1000000);
    ru[3] = (int64_t)(k % 1000000);
}

int64_t hwait_rusage(int who, int64_t ru[18])
{
    memset(ru, 0, 18 * sizeof *ru);
    if (who == -1)
        return 0;
    FILETIME c, e, k, u;
    if (who == 1 ? GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u) : GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
        times_of(&u, &k, ru);
    PROCESS_MEMORY_COUNTERS m;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m)) {
        ru[4] = (int64_t)(m.PeakWorkingSetSize / 1024);
        ru[8] = (int64_t)m.PageFaultCount;
    }
    return 0;
}

#endif
