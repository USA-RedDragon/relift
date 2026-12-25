/**
 * @file hostsig_win.c
 * @brief Queued signals to another process on a Windows host: the program
 * runs as one process and reaches no other with signals (-ESRCH, as kill).
 */
#include "hostsig.h"

#if defined(_WIN32)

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
