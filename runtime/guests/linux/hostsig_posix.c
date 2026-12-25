/**
 * @file hostsig_posix.c
 * @brief Queued signals to another process on a POSIX host: Linux runs
 * rt_sigqueueinfo and rt_tgsigqueueinfo itself, so the receiver gets the
 * whole siginfo and the host applies the same permission rules; macOS has
 * no sigqueue, so the signal goes as a kill without its value.
 */
#include "hostsig.h"

#if !defined(_WIN32) && !defined(__wasi__)

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

int lx_errno(int e);
int hio_sig_to_host(int sig);

int64_t hsig_queue(int32_t tgid, int32_t tid, int sig, int32_t code, int32_t pid, uint32_t uid, uint64_t value)
{
    int h = sig ? hio_sig_to_host(sig) : 0;
    if (sig && !h)
        return -L_EINVAL;
#if defined(__linux__)
    siginfo_t si;
    memset(&si, 0, sizeof si);
    si.si_signo = h;
    si.si_code = code;
    si.si_pid = (pid_t)pid;
    si.si_uid = (uid_t)uid;
    si.si_value.sival_ptr = (void *)(uintptr_t)value;
    long r = tid > 0 ? syscall(SYS_rt_tgsigqueueinfo, (pid_t)tgid, (pid_t)tid, h, &si)
                     : syscall(SYS_rt_sigqueueinfo, (pid_t)tgid, h, &si);
    return r == 0 ? 0 : -(int64_t)lx_errno(errno);
#else
    (void)code;
    (void)pid;
    (void)uid;
    (void)value;
    if (tid > 0 && tid != tgid)
        return -L_ESRCH;
    return kill((pid_t)tgid, h) == 0 ? 0 : -(int64_t)lx_errno(errno);
#endif
}

#endif
