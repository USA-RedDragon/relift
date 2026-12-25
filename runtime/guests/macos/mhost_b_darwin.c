/**
 * @file mhost_b_darwin.c
 * @brief mhost.h's process, memory and clock-discipline calls on macOS and iOS: the host is a Mac, so they are its
 * own answers (proc_pidinfo, kern.memorystatus_level, ntp_gettime and ntp_adjtime with no modes).
 */
#if defined(__APPLE__)

#include "mac_priv.h"
#include "mhost.h"

#include <errno.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/timex.h>

extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buf, int size);

enum { PIDT_SHORTBSDINFO = 13, SHORTBSD_SIZE = 64, D_ESRCH = 3 };

int64_t mh_pid_ids(uint32_t pid, uint32_t *uid, uint32_t *gid)
{
    uint32_t w[SHORTBSD_SIZE / 4];
    if (proc_pidinfo((int)pid, PIDT_SHORTBSDINFO, 0, w, sizeof w) != (int)sizeof w)
        return -D_ESRCH;
    *uid = w[9];
    *gid = w[10];
    return 0;
}

int64_t mh_memory_level(void)
{
    int level = 0;
    size_t n = sizeof level;
    if (sysctlbyname("kern.memorystatus_level", &level, &n, NULL, 0) != 0)
        return -(int64_t)mac_errno(errno);
    return level;
}

int64_t mh_ntp_read(mh_ntp *out)
{
    struct ntptimeval g;
    struct timex t;
    memset(&t, 0, sizeof t);
    int state = ntp_adjtime(&t);
    if (state < 0 || ntp_gettime(&g) < 0)
        return -(int64_t)mac_errno(errno);
    memset(out, 0, sizeof *out);
    out->sec = g.time.tv_sec;
    out->nsec = g.time.tv_nsec;
    out->offset = t.offset;
    out->freq = t.freq;
    out->maxerror = t.maxerror;
    out->esterror = t.esterror;
    out->constant = t.constant;
    out->precision = t.precision;
    out->tolerance = t.tolerance;
    out->tai = g.tai;
    out->status = t.status;
    return state;
}

#endif
