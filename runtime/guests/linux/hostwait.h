/**
 * @file hostwait.h
 * @brief The host side of waitid and of resource usage (hostwait_posix.c,
 * hostwait_win.c). Results are 0 or -errno in Linux values; a struct
 * rusage is 18 values in the kernel's order (user seconds and
 * microseconds, system seconds and microseconds, then maxrss in KiB,
 * ixrss, idrss, isrss, minflt, majflt, nswap, inblock, oublock, msgsnd,
 * msgrcv, nsignals, nvcsw, nivcsw).
 */
#ifndef RL_LINUX_HOSTWAIT_H
#define RL_LINUX_HOSTWAIT_H

#include "abi.h"

#include <stdint.h>

/** @brief What waitid learned about a child: CLD_* code, the child's pid and uid, and the exit status or Linux signal. */
typedef struct hwait_info {
    int32_t code;
    int32_t pid;
    uint32_t uid;
    int32_t status;
} hwait_info;

/**
 * @brief waitid(2) that never blocks, with Linux idtype (P_ALL 0, P_PID 1,
 * P_PGID 2) and options (WSTOPPED 2, WEXITED 4, WCONTINUED 8, WNOWAIT
 * 0x01000000): 1 with *info and ru (may be NULL) for a child that changed,
 * 0 for none yet, or -errno.
 */
int64_t hwait_waitid(int idtype, int32_t id, uint32_t options, hwait_info *info, int64_t ru[18]);
/** @brief wait4(2) that never blocks (Linux options): the pid, 0, or -errno, with the Linux status word and the child's whole rusage (ru may be NULL). */
int64_t hwait_wait4(int32_t pid, int32_t *status, uint32_t options, int64_t ru[18]);
/** @brief getrusage(2) for who (RUSAGE_SELF 0, RUSAGE_CHILDREN -1, RUSAGE_THREAD 1 for the calling host thread). */
int64_t hwait_rusage(int who, int64_t ru[18]);

#endif
