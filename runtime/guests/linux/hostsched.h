/**
 * @file hostsched.h
 * @brief The host side of the guest's scheduling state (hostsched_posix.c,
 * hostsched_win.c): a guest thread's nice value, policy and CPU mask are
 * made on the host thread it runs on, and the start values are read from
 * it. A host handle h is the host's thread id (Linux, Windows) or Mach
 * thread port (macOS). Results are 0 or -errno in Linux values.
 */
#ifndef RL_LINUX_HOSTSCHED_H
#define RL_LINUX_HOSTSCHED_H

#include "abi.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief The most CPUs a guest mask names, in 64-bit words. */
#define HSCHED_WORDS 16

/** @brief The calling host thread's handle. */
uint64_t hsched_self(void);
/** @brief Host thread h's nice value, 0 where the host has none. */
int hsched_nice(uint64_t h);
/** @brief Makes host thread h's nice value nice. */
int64_t hsched_set_nice(uint64_t h, int nice);
/** @brief Host thread h's Linux policy and real-time priority (SCHED_OTHER 0 where the host has none). */
void hsched_policy(uint64_t h, int *policy, int *prio);
/** @brief Makes host thread h's policy and priority these (reset: SCHED_RESET_ON_FORK); 0 where the host has no Linux policies. */
int64_t hsched_set_policy(uint64_t h, int policy, int prio, bool reset);
/** @brief The CPUs host thread h may run on (bit n for CPU n). */
void hsched_affinity(uint64_t h, uint64_t mask[HSCHED_WORDS]);
/** @brief Restricts host thread h to the CPUs of mask; 0 where the host cannot place threads. */
int64_t hsched_set_affinity(uint64_t h, const uint64_t mask[HSCHED_WORDS]);
/** @brief The CPU and NUMA node the calling thread runs on. */
void hsched_getcpu(uint32_t *cpu, uint32_t *node);
/** @brief The round-robin time slice of host thread h in nanoseconds, or -1 where the host does not say. */
int64_t hsched_rr_interval(uint64_t h);
/** @brief Whether another host process pid exists: 0, or -ESRCH. */
int64_t hsched_pid_exists(int32_t pid);
/** @brief getpriority(2) on the host for another process, a process group or a user (which: PRIO_*): 20 - nice, or -errno. */
int64_t hsched_getpriority(int which, int32_t who);
/** @brief setpriority(2) on the host for another process, a process group or a user. */
int64_t hsched_setpriority(int which, int32_t who, int nice);
/** @brief The host's soft and hard RLIMIT_NICE (r 0) and RLIMIT_RTPRIO (r 1), 0 where the host has none. */
void hsched_rlimits(uint64_t out[2][2]);

#endif
