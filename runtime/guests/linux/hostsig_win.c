/**
 * @file hostsig_win.c
 * @brief Queued signals to another process on a Windows host: another
 * process can be found (signal 0) but takes no queued signal (EPERM, as
 * the kernel answers a sender without the permission).
 */
#include "hostsig.h"
#include "hostio.h"

#if defined(_WIN32)

int64_t hsig_queue(int32_t tgid, int32_t tid, int sig, int32_t code, int32_t pid, uint32_t uid, uint64_t value)
{
    (void)code;
    (void)pid;
    (void)uid;
    (void)value;
    if (tid > 0 && tid != tgid)
        return -L_ESRCH;
    int64_t r = hio_kill(tgid, 0);
    if (r < 0 || !sig)
        return r;
    return -L_EPERM;
}

#endif
