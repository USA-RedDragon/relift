/**
 * @file mhost_b_linux.c
 * @brief mhost.h's process, memory and clock-discipline calls on Linux and Android: another process's ids from
 * /proc/<pid>/status, the memory level from /proc/meminfo (MemAvailable of MemTotal), the clock discipline from
 * adjtimex with no modes (the same NTP kernel model as xnu's kern_ntptime.c).
 */
#if defined(__linux__)

#include "mac_priv.h"
#include "mhost.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/timex.h>
#include <time.h>

enum { D_ESRCH = 3, D_EIO = 5 };

int64_t mh_pid_ids(uint32_t pid, uint32_t *uid, uint32_t *gid)
{
    char path[64], line[256];
    snprintf(path, sizeof path, "/proc/%u/status", pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return -D_ESRCH;
    unsigned r, e;
    int got = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "Uid: %u %u", &r, &e) == 2) {
            *uid = e;
            got |= 1;
        } else if (sscanf(line, "Gid: %u %u", &r, &e) == 2) {
            *gid = e;
            got |= 2;
        }
    }
    fclose(f);
    return got == 3 ? 0 : -D_ESRCH;
}

int64_t mh_memory_level(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f)
        return -D_EIO;
    char line[256];
    unsigned long long total = 0, avail = 0, v;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "MemTotal: %llu", &v) == 1)
            total = v;
        else if (sscanf(line, "MemAvailable: %llu", &v) == 1)
            avail = v;
    }
    fclose(f);
    if (!total)
        return -D_EIO;
    return (int64_t)(avail * 100 / total);
}

int64_t mh_ntp_read(mh_ntp *out)
{
    struct timex t;
    memset(&t, 0, sizeof t);
    int state = adjtimex(&t);
    if (state < 0)
        return -(int64_t)mac_errno(errno);
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    memset(out, 0, sizeof *out);
    out->sec = now.tv_sec;
    out->nsec = now.tv_nsec;
    out->offset = t.offset;
    out->freq = t.freq;
    out->maxerror = t.maxerror;
    out->esterror = t.esterror;
    out->constant = t.constant;
    out->precision = t.precision;
    out->tolerance = t.tolerance;
    out->tai = t.tai;
    out->status = t.status & 0xffff;
    return state;
}

#endif
