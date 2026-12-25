/**
 * @file hostsig_wasi.c
 * @brief Queued signals to another process on a WASI host: the program runs
 * as the only process, so no other process exists to signal (-ESRCH, as
 * kill answers for a process that is gone).
 */
#include "hostsig.h"

#if defined(__wasi__)

int64_t hsig_queue(int32_t tgid, int32_t tid, int sig, int32_t code, int32_t pid, uint32_t uid, uint64_t value)
{
    (void)tgid;
    (void)tid;
    (void)sig;
    (void)code;
    (void)pid;
    (void)uid;
    (void)value;
    return -L_ESRCH;
}

#endif
