#define _GNU_SOURCE
#include <errno.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(void)
{
    long pid = syscall(SYS_getpid);
    if (pid <= 0 || syscall(SYS_gettid) != pid || syscall(SYS_getppid) <= 0)
        return 101;
    unsigned ids[] = {0, 0, 0, 197};
    if (syscall(SYS_getresuid, ids, ids + 1, ids + 2) != 0 || ids[0] != getuid() || ids[1] != geteuid() || ids[3] != 197)
        return 106;
    if (syscall(SYS_getresuid, NULL, ids + 1, ids + 2) != -1 || errno != EFAULT)
        return 106;
    if (syscall(SYS_getresgid, ids, ids + 1, ids + 2) != 0 || ids[0] != getgid() || ids[1] != getegid() || ids[3] != 197)
        return 109;
    if (syscall(SYS_getresgid, NULL, ids + 1, ids + 2) != -1 || errno != EFAULT)
        return 109;
    return 0;
}
