/**
 * @file mhost_b_posix.c
 * @brief mhost.h's session and thread-time calls over POSIX: Linux, Android, macOS and iOS.
 */
#if !defined(_WIN32)

#include "mac_priv.h"
#include "mhost.h"

#include <errno.h>
#include <time.h>
#include <unistd.h>

int64_t mh_getsid(uint32_t pid)
{
    pid_t s = getsid((pid_t)pid);
    return s < 0 ? -(int64_t)mac_errno(errno) : (int64_t)s;
}

int64_t mh_thread_cpu_ns(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0)
        return -(int64_t)mac_errno(errno);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

#endif
