/**
 * @file hostcred.h
 * @brief The host side of the guest's credentials (hostcred_posix.c,
 * hostcred_win.c): what the process starts with, read only. A guest's
 * change of its credentials is never made on the host. Results are 0 or
 * -errno in Linux values.
 */
#ifndef RL_LINUX_HOSTCRED_H
#define RL_LINUX_HOSTCRED_H

#include "abi.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief The host's real, effective and saved user and group ids. */
void hcred_ids(uint32_t u[3], uint32_t g[3]);
/** @brief The host's supplementary groups into out (at most cap); the count. */
uint32_t hcred_groups(uint32_t *out, uint32_t cap);
/** @brief The calling host thread's inheritable, permitted and effective capabilities; false where the host has none. */
bool hcred_caps(uint64_t c[3]);
/** @brief Another process's capabilities as capget(2) reads them: 0, or -ESRCH when it does not exist. */
int64_t hcred_proc_caps(int32_t pid, uint64_t c[3]);

#endif
