/**
 * @file mhost_b_win.c
 * @brief mhost.h's process, memory and thread-time calls on Windows: the memory level from GlobalMemoryStatusEx and
 * thread time from GetThreadTimes. Windows has no Unix sessions, no Unix process ids of other users and no NTP kernel
 * discipline the layer can read, so those answer ENOSYS and are named (mh_unsupported).
 */
#if defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"

#include <windows.h>

int64_t mh_getsid(uint32_t pid)
{
    (void)pid;
    return mh_unsupported("getsid (Windows has no Unix sessions)");
}

int64_t mh_pid_ids(uint32_t pid, uint32_t *uid, uint32_t *gid)
{
    (void)pid;
    *uid = 0;
    *gid = 0;
    return mh_unsupported("the user ids of another process");
}

int64_t mh_memory_level(void)
{
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    if (!GlobalMemoryStatusEx(&m) || !m.ullTotalPhys)
        return -5;
    return (int64_t)(m.ullAvailPhys * 100 / m.ullTotalPhys);
}

int64_t mh_thread_cpu_ns(void)
{
    FILETIME c, e, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u))
        return -5;
    uint64_t kt = ((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime;
    uint64_t ut = ((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime;
    return (int64_t)((kt + ut) * 100);
}

int64_t mh_ntp_read(mh_ntp *out)
{
    (void)out;
    return mh_unsupported("the clock discipline (ntp_gettime, ntp_adjtime)");
}

#endif
