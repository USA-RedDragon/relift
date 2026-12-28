#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

int main(void)
{
    uint64_t mask = UINT64_C(1) << (SIGUSR1 - 1);
    uint64_t result = 0;
    if (syscall(SYS_rt_sigprocmask, SIG_BLOCK, &mask, &result, 7) != -1 || errno != EINVAL)
        return 101;
    if (syscall(SYS_rt_sigprocmask, SIG_BLOCK, &mask, &result, 8) != 0 || (result & mask))
        return 101;
    long pid = syscall(SYS_getpid), tid = syscall(SYS_gettid);
    if (syscall(SYS_tgkill, pid, tid, SIGUSR1) != 0)
        return 102;
    if (syscall(SYS_rt_sigpending, &result, 8) != 0 || !(result & mask))
        return 103;
    struct timespec zero = {0, 0};
    if (syscall(SYS_rt_sigtimedwait, &mask, NULL, &zero, 8) != SIGUSR1)
        return 104;
    if (syscall(SYS_rt_sigtimedwait, &mask, NULL, &zero, 8) != -1 || errno != EAGAIN)
        return 104;
    return 0;
}
