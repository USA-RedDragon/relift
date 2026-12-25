/**
 * @file hostsched_wasi.c
 * @brief Scheduling on a WASI host: it has one thread, no priorities,
 * policies or CPU placement, so the guest's nice value, policy and CPU mask
 * are kept by the Linux layer alone (as on macOS, which places no thread on a
 * chosen CPU). The only process is the program itself.
 */
#include "hostsched.h"

#if defined(__wasi__)

#include <string.h>
#include <unistd.h>

uint64_t hsched_self(void) { return 0; }

int hsched_nice(uint64_t h)
{
    (void)h;
    return 0;
}

int64_t hsched_set_nice(uint64_t h, int nice)
{
    (void)h;
    (void)nice;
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
    mask[0] = 1;
}

int64_t hsched_set_affinity(uint64_t h, const uint64_t mask[HSCHED_WORDS])
{
    (void)h;
    (void)mask;
    return 0;
}

void hsched_getcpu(uint32_t *cpu, uint32_t *node)
{
    *cpu = 0;
    *node = 0;
}

int64_t hsched_rr_interval(uint64_t h)
{
    (void)h;
    return -1;
}

int64_t hsched_pid_exists(int32_t pid) { return pid == (int32_t)getpid() ? 0 : -L_ESRCH; }

int64_t hsched_getpriority(int which, int32_t who)
{
    (void)which;
    return hsched_pid_exists(who) == 0 ? 20 : -L_ESRCH;
}

int64_t hsched_setpriority(int which, int32_t who, int nice)
{
    (void)which;
    (void)nice;
    return hsched_pid_exists(who) == 0 ? 0 : -L_ESRCH;
}

void hsched_rlimits(uint64_t out[2][2]) { memset(out, 0, 4 * sizeof out[0][0]); }

#endif
