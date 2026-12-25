/**
 * @file hostsched_win.c
 * @brief Scheduling on a Windows host: a guest thread's nice value becomes
 * its host thread's priority and its CPU mask the host thread's affinity
 * (processor group 0); Windows has no Linux policies and no process groups.
 */
#include "hostsched.h"

#if defined(_WIN32)

#include <string.h>
#include <windows.h>

static uint32_t online(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uint32_t n = si.dwNumberOfProcessors;
    return n < 1 ? 1 : n > 64 ? 64 : n;
}

uint64_t hsched_self(void) { return GetCurrentThreadId(); }

static int prio_of(int nice)
{
    if (nice <= -15)
        return THREAD_PRIORITY_HIGHEST;
    if (nice <= -5)
        return THREAD_PRIORITY_ABOVE_NORMAL;
    if (nice < 5)
        return THREAD_PRIORITY_NORMAL;
    if (nice < 15)
        return THREAD_PRIORITY_BELOW_NORMAL;
    return THREAD_PRIORITY_LOWEST;
}

int hsched_nice(uint64_t h)
{
    (void)h;
    return 0;
}

int64_t hsched_set_nice(uint64_t h, int nice)
{
    HANDLE t = OpenThread(THREAD_SET_LIMITED_INFORMATION, FALSE, (DWORD)h);
    if (!t)
        return 0;
    SetThreadPriority(t, prio_of(nice));
    CloseHandle(t);
    return 0;
}

void hsched_policy(uint64_t h, int *policy, int *prio)
{
    (void)h;
    *policy = 0;
    *prio = 0;
}

int64_t hsched_set_policy(uint64_t h, int policy, int prio, bool reset)
{
    (void)h;
    (void)policy;
    (void)prio;
    (void)reset;
    return 0;
}

void hsched_affinity(uint64_t h, uint64_t mask[HSCHED_WORDS])
{
    (void)h;
    memset(mask, 0, HSCHED_WORDS * 8);
    DWORD_PTR proc = 0, sys = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) && proc) {
        mask[0] = (uint64_t)proc;
        return;
    }
    uint32_t n = online();
    mask[0] = n >= 64 ? ~0ull : (1ull << n) - 1;
}

int64_t hsched_set_affinity(uint64_t h, const uint64_t mask[HSCHED_WORDS])
{
    if (!mask[0])
        return 0;
    HANDLE t = OpenThread(THREAD_SET_LIMITED_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)h);
    if (!t)
        return 0;
    SetThreadAffinityMask(t, (DWORD_PTR)mask[0]);
    CloseHandle(t);
    return 0;
}

void hsched_getcpu(uint32_t *cpu, uint32_t *node)
{
    *cpu = GetCurrentProcessorNumber();
    *node = 0;
}

int64_t hsched_rr_interval(uint64_t h)
{
    (void)h;
    return -1;
}

int64_t hsched_pid_exists(int32_t pid)
{
    if (pid <= 0)
        return -L_ESRCH;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!p)
        return GetLastError() == ERROR_ACCESS_DENIED ? 0 : -L_ESRCH;
    CloseHandle(p);
    return 0;
}

int64_t hsched_getpriority(int which, int32_t who)
{
    (void)which;
    return hsched_pid_exists(who) == 0 ? 20 : -L_ESRCH;
}

int64_t hsched_setpriority(int which, int32_t who, int nice)
{
    (void)which;
    (void)nice;
    return hsched_pid_exists(who) == 0 ? -L_EPERM : -L_ESRCH;
}

void hsched_rlimits(uint64_t out[2][2]) { memset(out, 0, 4 * sizeof out[0][0]); }

#endif
