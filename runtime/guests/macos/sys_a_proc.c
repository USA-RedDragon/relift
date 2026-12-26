/**
 * @file sys_a_proc.c
 * @brief The process calls as xnu's kern_prot.c and kern_resource.c answer them: getlogin (the session's login name,
 * namelen bytes copied, capped at MAXLOGNAME 255), getgroups (0 asks nothing; fewer slots than groups is EINVAL),
 * getpgrp, getpgid, setpgid, setsid, getpriority and setpriority (nice values for a process, group or user, and the
 * Darwin background classes for this thread and process; a thread's first background change drops the QoS policy it
 * was started with and answers -2, as EIDRM is reported), getrusage (the 144-byte struct rusage), and getrlimit and
 * setrlimit, kept per process as the kernel keeps them: RLIMIT_NOFILE starts at the Mac's launchd default (256 soft,
 * unlimited hard) and is capped by kern.maxfilesperproc wherever the process reads it back as a count.
 */
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <string.h>

enum {
    E_PERM = 1,
    E_SRCH = 3,
    E_ACCES = 13,
    E_FAULT = 14,
    E_INVAL = 22,
    MAXLOGNAME = 255,
    NGROUPS = 16,
    RLIM_NLIMITS = 9,
    RLIMIT_POSIX_FLAG = 0x1000,
    RLIMIT_STACK = 3,
    RLIMIT_NOFILE = 8,
    PRIO_PROCESS = 0,
    PRIO_PGRP = 1,
    PRIO_USER = 2,
    PRIO_DARWIN_THREAD = 3,
    PRIO_DARWIN_PROCESS = 4,
    PRIO_DARWIN_GPU = 5,
    PRIO_DARWIN_ROLE = 6,
    PRIO_DARWIN_GAME_MODE = 7,
    PRIO_DARWIN_CARPLAY_MODE = 8,
    PRIO_DARWIN_RUNAWAY_MITIGATION = 9,
    PRIO_DARWIN_BG = 0x1000,
    PRIO_DARWIN_NONUI = 0x1001,
    PRIO_MIN = -20,
    PRIO_MAX = 20,
    MAXFILESPERPROC = 0x280000,
};

static struct {
    bool set;
    uint64_t lim[RLIM_NLIMITS][2];
    bool proc_bg;
} P;

static _Thread_local struct {
    bool bg;
    bool qos_removed;
} T;

static void limits_init(void)
{
    if (P.set)
        return;
    for (int i = 0; i < RLIM_NLIMITS; i++)
        if (mh_getrlimit(i, P.lim[i]) != 0)
            P.lim[i][0] = P.lim[i][1] = MH_RLIM_INFINITY;
    P.lim[RLIMIT_STACK][0] = MAC_STACK_SIZE;
    P.lim[RLIMIT_NOFILE][0] = 256;
    P.lim[RLIMIT_NOFILE][1] = MH_RLIM_INFINITY;
    P.set = true;
}

uint64_t mac_rlimit_cur(int res)
{
    limits_init();
    return res >= 0 && res < RLIM_NLIMITS ? P.lim[res][0] : MH_RLIM_INFINITY;
}

int mac_nofile(void)
{
    uint64_t n = mac_rlimit_cur(RLIMIT_NOFILE);
    if (n > MAXFILESPERPROC)
        n = MAXFILESPERPROC;
    return n > MAC_FDS ? MAC_FDS : (int)n;
}

static int do_getlogin(uint64_t buf, uint64_t len)
{
    uint32_t n = (uint32_t)len;
    if (n > MAXLOGNAME)
        n = MAXLOGNAME;
    char name[MAXLOGNAME + 1];
    memset(name, 0, sizeof name);
    if (!mac_login_name(name, sizeof name) && mh_login(name, sizeof name) != 0)
        name[0] = 0;
    return mac_copyout(buf, name, n) ? 0 : E_FAULT;
}

static int do_getgroups(uint64_t size, uint64_t at, uint64_t r[2])
{
    uint32_t g[NGROUPS];
    int64_t n = mh_getgroups(g, NGROUPS);
    if (n < 0)
        return (int)-n;
    if (n > NGROUPS)
        n = NGROUPS;
    int32_t want = (int32_t)size;
    if (want == 0) {
        r[0] = (uint64_t)n;
        return 0;
    }
    if (want < n)
        return E_INVAL;
    if (!mac_copyout(at, g, (uint64_t)n * 4))
        return E_FAULT;
    r[0] = (uint64_t)n;
    return 0;
}

static int other_pid(uint32_t pid) { return pid != 0 && pid != mh_pid(); }

static int do_getpriority(uint64_t which, uint64_t who, uint64_t r[2])
{
    if (who > 0x7fffffff)
        return E_INVAL;
    uint32_t w = (uint32_t)who;
    int prio = 0;
    switch ((uint32_t)which) {
    case PRIO_PROCESS:
    case PRIO_PGRP:
    case PRIO_USER: {
        int64_t rc = mh_getpriority((int)which, w, &prio);
        if (rc != 0)
            return rc == -3 ? E_SRCH : (int)-rc;
        break;
    }
    case PRIO_DARWIN_THREAD:
        if (w != 0)
            return E_INVAL;
        prio = T.bg;
        break;
    case PRIO_DARWIN_PROCESS:
        if (other_pid(w))
            return E_SRCH;
        prio = P.proc_bg ? PRIO_DARWIN_BG : 0;
        break;
    case PRIO_DARWIN_ROLE:
    case PRIO_DARWIN_GAME_MODE:
    case PRIO_DARWIN_CARPLAY_MODE:
    case PRIO_DARWIN_GPU:
    case PRIO_DARWIN_RUNAWAY_MITIGATION:
        if (other_pid(w))
            return E_SRCH;
        prio = 0;
        break;
    default:
        return E_INVAL;
    }
    r[0] = (uint64_t)(int64_t)prio;
    return 0;
}

static int do_setpriority(uint64_t which, uint64_t who, uint64_t prio, uint64_t *r0)
{
    if (who > 0x7fffffff)
        return E_INVAL;
    uint32_t w = (uint32_t)who;
    int p = (int)(int32_t)prio;
    switch ((uint32_t)which) {
    case PRIO_PROCESS:
    case PRIO_PGRP:
    case PRIO_USER: {
        if (p > PRIO_MAX)
            p = PRIO_MAX;
        if (p < PRIO_MIN)
            p = PRIO_MIN;
        int now = 0;
        mh_identity id;
        bool root = mh_ids(&id) == 0 && id.euid == 0;
        if (!root && mh_getpriority((int)which, w, &now) == 0 && p < now)
            return E_ACCES;
        int64_t rc = mh_setpriority((int)which, w, p);
        return rc != 0 ? (int)-rc : 0;
    }
    case PRIO_DARWIN_THREAD:
        if (w != 0)
            return E_INVAL;
        T.bg = p == PRIO_DARWIN_BG;
        if (!T.qos_removed) {
            T.qos_removed = true;
            *r0 = (uint64_t)(int64_t)-2;
        }
        return 0;
    case PRIO_DARWIN_PROCESS:
        if (other_pid(w))
            return E_SRCH;
        if (p != PRIO_DARWIN_NONUI)
            P.proc_bg = p == PRIO_DARWIN_BG;
        return 0;
    case PRIO_DARWIN_GPU:
        if (w == 0)
            return E_INVAL;
        return E_SRCH;
    default:
        return E_INVAL;
    }
}

static int do_getrusage(uint64_t who, uint64_t at)
{
    int32_t w = (int32_t)who;
    if (w != 0 && w != -1)
        return E_INVAL;
    mh_usage u;
    memset(&u, 0, sizeof u);
    int64_t rc = mh_rusage(w == -1, &u);
    if (rc != 0)
        return (int)-rc;
    uint8_t b[144];
    memset(b, 0, sizeof b);
    int64_t t[4] = { u.utime_us / 1000000, u.utime_us % 1000000, u.stime_us / 1000000, u.stime_us % 1000000 };
    memcpy(b + 0, &t[0], 8);
    memcpy(b + 8, &t[1], 4);
    memcpy(b + 16, &t[2], 8);
    memcpy(b + 24, &t[3], 4);
    memcpy(b + 32, u.counts, sizeof u.counts);
    return mac_copyout(at, b, sizeof b) ? 0 : E_FAULT;
}

static int do_getrlimit(uint64_t which, uint64_t at)
{
    uint32_t w = (uint32_t)which & ~(uint32_t)RLIMIT_POSIX_FLAG;
    if (w >= RLIM_NLIMITS)
        return E_INVAL;
    limits_init();
    return mac_copyout(at, P.lim[w], 16) ? 0 : E_FAULT;
}

static int do_setrlimit(uint64_t which, uint64_t at)
{
    uint64_t n[2];
    if (!mac_copyin(n, at, 16))
        return E_FAULT;
    uint32_t w = (uint32_t)which & ~(uint32_t)RLIMIT_POSIX_FLAG;
    if (w >= RLIM_NLIMITS)
        return E_INVAL;
    limits_init();
    if (n[0] > n[1])
        return E_INVAL;
    if (n[0] > P.lim[w][1] || n[1] > P.lim[w][1]) {
        mh_identity id;
        if (mh_ids(&id) != 0 || id.euid != 0)
            return E_PERM;
    }
    if (w == RLIMIT_STACK && n[0] > MAC_STACK_SIZE && n[0] != P.lim[w][0])
        return E_INVAL;
    int64_t rc = mh_setrlimit((int)w, n);
    if (rc != 0)
        return (int)-rc;
    P.lim[w][0] = n[0];
    P.lim[w][1] = n[1];
    return 0;
}

int mac_sys_a_proc(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    int64_t rc;
    switch (nr) {
    case 49:
        return do_getlogin(a[0], a[1]);
    case 79:
        return do_getgroups(a[0], a[1], r);
    case 81:
        rc = mh_getpgid(0);
        break;
    case 151:
        rc = mh_getpgid((uint32_t)a[0]);
        if (rc == -3 || (rc < 0 && rc != -1))
            return E_SRCH;
        break;
    case 82:
        if ((int32_t)a[1] < 0) {
            uint32_t self = mh_pid();
            if (a[0] != 0 && (uint32_t)a[0] != self)
                return mh_getpgid((uint32_t)a[0]) < 0 ? E_SRCH : E_PERM;
            return mh_getsid(0) == (int64_t)self ? E_PERM : E_INVAL;
        }
        rc = mh_setpgid((uint32_t)a[0], (uint32_t)a[1]);
        break;
    case 147:
        rc = mh_setsid();
        break;
    case 96:
        return do_setpriority(a[0], a[1], a[2], &r[0]);
    case 100:
        return do_getpriority(a[0], a[1], r);
    case 117:
        return do_getrusage(a[0], a[1]);
    case 194:
        return do_getrlimit(a[0], a[1]);
    case 195:
        return do_setrlimit(a[0], a[1]);
    default:
        return E_INVAL;
    }
    if (rc < 0)
        return (int)-rc;
    r[0] = (uint64_t)rc;
    return 0;
}
