#define _GNU_SOURCE
#include <errno.h>
#include <linux/capability.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(void)
{
    struct __user_cap_header_struct h = { .version = _LINUX_CAPABILITY_VERSION_3 };
    struct __user_cap_data_struct caps[2];
    if (syscall(SYS_capget, &h, caps) || caps[0].effective || caps[1].effective)
        return 1;
    const char *d = ".";
    if (syscall(SYS_setgroups, 0, 0) != -1 || errno != EPERM)
        return 2;
    if (syscall(SYS_sethostname, d, 65) != -1 || errno != EPERM)
        return 3;
    if (syscall(SYS_setdomainname, d, 65) != -1 || errno != EPERM)
        return 4;
    if (syscall(SYS_acct, d) != -1 || errno != EPERM)
        return 5;
    if (syscall(SYS_reboot, 0, 0, 0, 0) != -1 || errno != EPERM)
        return 6;
    if (syscall(SYS_syslog, 1, 0, 0) != -1 || errno != EPERM)
        return 7;
    if (syscall(SYS_vhangup) != -1 || errno != EPERM)
        return 8;
    if (syscall(SYS_unshare, 1) != -1 || errno != EINVAL)
        return 9;
    if (syscall(SYS_init_module, 0, 0, 0) != -1 || errno != EPERM)
        return 12;
    if (syscall(SYS_finit_module, -1, 0, 0) != -1 || errno != EPERM)
        return 13;
    if (syscall(SYS_delete_module, d, 0) != -1 || errno != EPERM)
        return 14;
    if (syscall(SYS_kexec_load, 0, 0, 0, 0) != -1 || errno != EPERM)
        return 15;
    if (syscall(SYS_bpf, -1, 0, 8192) != -1 || errno != E2BIG)
        return 17;
    return putchar('Y') == 'Y' ? 0 : 18;
}
