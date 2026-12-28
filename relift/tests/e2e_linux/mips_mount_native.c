#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(void)
{
    const char *d = ".";
    if (syscall(SYS_mount, 0, d, 0, 0, 0) != -1 || errno != EPERM)
        return 1;
    if (syscall(SYS_umount2, d, 0) != -1 || errno != EPERM)
        return 2;
    if (syscall(SYS_umount2, d, 16) != -1 || errno != EINVAL)
        return 3;
    if (syscall(SYS_pivot_root, d, d) != -1 || errno != EPERM)
        return 4;
    if (syscall(SYS_swapon, d, 0) != -1 || errno != EPERM)
        return 5;
    if (syscall(SYS_swapoff, d) != -1 || errno != EPERM)
        return 6;
    if (syscall(SYS_fsopen, d, 0) != -1 || errno != EPERM)
        return 7;
    if (syscall(SYS_fspick, -100, d, 0) != -1 || errno != EPERM)
        return 8;
    if (syscall(SYS_fsconfig, -1, 0, d, 0, 0) != -1 || errno != EINVAL)
        return 9;
    if (syscall(SYS_fsmount, -1, 0, 0) != -1 || errno != EPERM)
        return 10;
    if (syscall(SYS_move_mount, -100, d, -100, d, 0) != -1 || errno != EPERM)
        return 11;
    if (syscall(SYS_mount_setattr, -100, d, 0, 0, 0) != -1 || errno != EINVAL)
        return 12;
    if (syscall(SYS_quotactl, 255, 0, 0, 0) != -1 || errno != EINVAL)
        return 13;
    if (syscall(SYS_quotactl_fd, -1, 0, 0, 0) != -1 || errno != EBADF)
        return 14;
    return putchar('Y') == 'Y' ? 0 : 15;
}
