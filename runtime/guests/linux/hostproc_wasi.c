/**
 * @file hostproc_wasi.c
 * @brief Processes on a WASI host: the program is the only process. There is
 * no fork (ENOSYS, as a Linux kernel without an MMU answers), no child to
 * wait for (ECHILD), no other process to signal (ESRCH), no exec, no host
 * signals to route, and the program is its own session and group leader.
 */
#include "hostio.h"

#if defined(__wasi__)

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void hio_unsetenv(const char *name) { unsetenv(name); }

int hio_sig_to_host(int sig) { return sig >= 1 && sig <= 64 ? sig : 0; }

int hio_sig_from_host(int sig) { return sig >= 1 && sig <= 64 ? sig : 0; }

int64_t hio_fork(void) { return -L_ENOSYS; }

int64_t hio_wait4(int32_t pid, int32_t *status, uint32_t options, int64_t cpu_ns[2])
{
    (void)pid;
    (void)status;
    (void)options;
    (void)cpu_ns;
    return -L_ECHILD;
}

int64_t hio_kill(int32_t pid, int sig)
{
    if (sig < 0 || sig > 64)
        return -L_EINVAL;
    return pid == (int32_t)getpid() && sig == 0 ? 0 : -L_ESRCH;
}

int64_t hio_setsid(void) { return -L_EPERM; }

int64_t hio_setpgid(int32_t pid, int32_t pgid)
{
    (void)pid;
    (void)pgid;
    return -L_EPERM;
}

int64_t hio_getpgid(int32_t pid) { return pid == 0 || pid == (int32_t)getpid() ? (int64_t)getpid() : -L_ESRCH; }

int64_t hio_getsid(int32_t pid) { return hio_getpgid(pid); }

bool hio_self_exe(char *buf, size_t n)
{
    (void)buf;
    (void)n;
    return false;
}

bool hio_self_exec_path(char *buf, size_t n) { return hio_self_exe(buf, n); }

bool hio_realpath(const char *path, char *buf, size_t n)
{
    char tmp[4096];
    if (!realpath(path, tmp) || strlen(tmp) >= n)
        return false;
    strcpy(buf, tmp);
    return true;
}

int64_t hio_exec(const char *exe, char *const argv[], char *const envp[], const int (*keep)[2], int n, void (*commit)(void))
{
    (void)commit;
    (void)exe;
    (void)argv;
    (void)envp;
    (void)keep;
    (void)n;
    return -L_ENOSYS;
}

int64_t hio_signal_pipe(void) { return -L_ENOSYS; }

int hio_spawn_blocked(struct rl_thread *thread, void (*body)(struct rl_thread *))
{
    (void)thread;
    (void)body;
    return -1;
}

void hio_signal_accept(void) {}

void hio_die_by_signal(int sig) { (void)sig; }

#endif
