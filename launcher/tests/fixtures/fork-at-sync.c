// Linux update regression: hold the descriptors inherited at fsync until the
// restart attempt finishes. No timeout or scheduler-dependent race window.
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int gate[2];
static pid_t child;

static void release_child(void)
{
    close(gate[1]);
    waitpid(child, NULL, 0);
}

int fsync(int fd)
{
    if (!child) {
        if (pipe2(gate, O_CLOEXEC) || (child = fork()) < 0)
            abort();
        if (!child) {
            char c;
            close(gate[1]);
            read(gate[0], &c, 1);
            _exit(0);
        }
        close(gate[0]);
        if (atexit(release_child))
            abort();
        static const char marker[] = "forked at sync\n";
        write(STDERR_FILENO, marker, sizeof(marker) - 1);
    }
    return syscall(SYS_fsync, fd);
}
