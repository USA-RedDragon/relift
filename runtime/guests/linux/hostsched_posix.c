/**
 * @file hostsched_posix.c
 * @brief Scheduling on a POSIX host. Linux (and Android) has the guest's
 * calls itself, made per host thread with its thread id. macOS has the nice
 * value per process and thread precedence per Mach thread; it has no Linux
 * policies and places no thread on a chosen CPU, so the guest's mask is
 * kept by the Linux layer alone there.
 */
#include "hostsched.h"

#if !defined(_WIN32) && !defined(__wasi__)

#include <errno.h>
#include <sched.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#endif

int lx_errno(int e);

static int64_t fail(void) { return -(int64_t)lx_errno(errno); }

static uint32_t online(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : n > HSCHED_WORDS * 64 ? HSCHED_WORDS * 64 : (uint32_t)n;
}

uint64_t hsched_self(void)
{
#if defined(__linux__)
    return (uint64_t)syscall(SYS_gettid);
#elif defined(__APPLE__)
    return (uint64_t)pthread_mach_thread_np(pthread_self());
#else
    return 0;
#endif
}

int hsched_nice(uint64_t h)
{
#if defined(__linux__)
    errno = 0;
    int v = getpriority(PRIO_PROCESS, (id_t)h);
    return errno ? 0 : v;
#else
    (void)h;
    errno = 0;
    int v = getpriority(PRIO_PROCESS, 0);
    return errno ? 0 : v;
#endif
}

int64_t hsched_set_nice(uint64_t h, int nice)
{
#if defined(__linux__)
    return setpriority(PRIO_PROCESS, (id_t)h, nice) == 0 ? 0 : fail();
#elif defined(__APPLE__)
    thread_precedence_policy_data_t p = { -nice };
    thread_policy_set((thread_act_t)h, THREAD_PRECEDENCE_POLICY, (thread_policy_t)&p, THREAD_PRECEDENCE_POLICY_COUNT);
    return 0;
#else
    (void)h;
    (void)nice;
    return 0;
#endif
}

void hsched_policy(uint64_t h, int *policy, int *prio)
{
    *policy = 0;
    *prio = 0;
#if defined(__linux__)
    int p = (int)syscall(SYS_sched_getscheduler, (pid_t)h);
    struct sched_param sp;
    if (p >= 0 && syscall(SYS_sched_getparam, (pid_t)h, &sp) == 0) {
        *policy = p;
        *prio = sp.sched_priority;
    }
#else
    (void)h;
#endif
}

int64_t hsched_set_policy(uint64_t h, int policy, int prio, bool reset)
{
#if defined(__linux__)
    struct sched_param sp = { .sched_priority = prio };
    return syscall(SYS_sched_setscheduler, (pid_t)h, policy | (reset ? 0x40000000 : 0), &sp) == 0 ? 0 : fail();
#else
    (void)h;
    (void)policy;
    (void)prio;
    (void)reset;
    return 0;
#endif
}

void hsched_affinity(uint64_t h, uint64_t mask[HSCHED_WORDS])
{
    memset(mask, 0, HSCHED_WORDS * 8);
#if defined(__linux__)
    unsigned long m[HSCHED_WORDS * 64 / (8 * sizeof(unsigned long))];
    long got = syscall(SYS_sched_getaffinity, (pid_t)h, sizeof m, m);
    if (got > 0) {
        for (size_t b = 0; b < (size_t)got * 8; b++)
            if ((m[b / (8 * sizeof *m)] >> (b % (8 * sizeof *m))) & 1)
                mask[b / 64] |= 1ull << (b % 64);
        return;
    }
#else
    (void)h;
#endif
    uint32_t n = online();
    for (uint32_t i = 0; i < n; i++)
        mask[i / 64] |= 1ull << (i % 64);
}

int64_t hsched_set_affinity(uint64_t h, const uint64_t mask[HSCHED_WORDS])
{
#if defined(__linux__)
    unsigned long m[HSCHED_WORDS * 64 / (8 * sizeof(unsigned long))];
    memset(m, 0, sizeof m);
    for (size_t b = 0; b < HSCHED_WORDS * 64; b++)
        if ((mask[b / 64] >> (b % 64)) & 1)
            m[b / (8 * sizeof *m)] |= 1ul << (b % (8 * sizeof *m));
    return syscall(SYS_sched_setaffinity, (pid_t)h, sizeof m, m) == 0 ? 0 : fail();
#else
    (void)h;
    (void)mask;
    return 0;
#endif
}

void hsched_getcpu(uint32_t *cpu, uint32_t *node)
{
    *cpu = 0;
    *node = 0;
#if defined(__linux__)
    unsigned c, n;
    if (syscall(SYS_getcpu, &c, &n, NULL) == 0) {
        *cpu = c;
        *node = n;
    }
#endif
}

int64_t hsched_rr_interval(uint64_t h)
{
#if defined(__linux__)
    struct timespec ts;
    if (syscall(SYS_sched_rr_get_interval, (pid_t)h, &ts) == 0)
        return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
#else
    (void)h;
#endif
    return -1;
}

int64_t hsched_pid_exists(int32_t pid)
{
    if (pid <= 0)
        return -L_ESRCH;
    return kill(pid, 0) == 0 || errno == EPERM ? 0 : -L_ESRCH;
}

int64_t hsched_getpriority(int which, int32_t who)
{
    errno = 0;
    int v = getpriority(which, (id_t)who);
    if (v == -1 && errno)
        return fail();
    return 20 - v;
}

int64_t hsched_setpriority(int which, int32_t who, int nice)
{
    return setpriority(which, (id_t)who, nice) == 0 ? 0 : fail();
}

void hsched_rlimits(uint64_t out[2][2])
{
    memset(out, 0, 4 * sizeof out[0][0]);
#if defined(RLIMIT_NICE) && defined(RLIMIT_RTPRIO)
    const int res[2] = { RLIMIT_NICE, RLIMIT_RTPRIO };
    for (int i = 0; i < 2; i++) {
        struct rlimit r;
        if (getrlimit(res[i], &r) == 0) {
            out[i][0] = r.rlim_cur == RLIM_INFINITY ? ~0ull : (uint64_t)r.rlim_cur;
            out[i][1] = r.rlim_max == RLIM_INFINITY ? ~0ull : (uint64_t)r.rlim_max;
        }
    }
#endif
}

#endif
