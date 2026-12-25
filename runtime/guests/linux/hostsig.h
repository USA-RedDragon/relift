/**
 * @file hostsig.h
 * @brief Queued signals to another host process (hostsig_posix.c,
 * hostsig_win.c), for rt_sigqueueinfo and rt_tgsigqueueinfo aimed outside
 * the program. Results are 0 or -errno in Linux values.
 */
#ifndef RL_LINUX_HOSTSIG_H
#define RL_LINUX_HOSTSIG_H

#include "abi.h"

#include <stdint.h>

/**
 * @brief Queues Linux signal sig (0: only checks the target) with si_code
 * code, si_pid, si_uid and si_value value to host process tgid, or to its
 * thread tid when tid is positive. Linux hosts carry every field; macOS has
 * no sigqueue and sends a plain signal to the process (a thread of another
 * process cannot be named there: -ESRCH); Windows has no other processes to
 * signal (-ESRCH).
 */
int64_t hsig_queue(int32_t tgid, int32_t tid, int sig, int32_t code, int32_t pid, uint32_t uid, uint64_t value);

#endif
