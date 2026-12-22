#ifndef RELIFT_HOST_CODE_FAILURE_H
#define RELIFT_HOST_CODE_FAILURE_H
#include "../core/fault_exit.h"
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

static int patch_diagnostic(void)
{
#if defined(__linux__)
    struct stat st;
    if (!fstat(STDERR_FILENO, &st) && S_ISFIFO(st.st_mode))
        return open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
#endif
    return -1;
}

static _Noreturn void code_failed(int fd, const char *msg, size_t len)
{
    if (fd >= 0)
        close(fd);
    rl_signal_stop(msg, len);
}

#endif
