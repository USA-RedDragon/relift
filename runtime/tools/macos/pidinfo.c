#include <libproc.h>
#include <stdio.h>
#include <sys/proc_info.h>
#include <unistd.h>

/* PROC_PIDT_SHORTBSDINFO for this process, as an ordinary process run from a shell sees it: the flags in particular,
 * and how they follow the session (leader, controlling terminal). */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    struct proc_bsdshortinfo s;
    int n = proc_pidinfo(getpid(), PROC_PIDT_SHORTBSDINFO, 1, &s, sizeof s);
    printf("ret %d pid %u ppid %u pgid %u status %u comm '%s' flags 0x%x uid %u gid %u ruid %u rgid %u svuid %u svgid %u "
           "rfu %u\n",
           n, s.pbsi_pid, s.pbsi_ppid, s.pbsi_pgid, s.pbsi_status, s.pbsi_comm, s.pbsi_flags, s.pbsi_uid, s.pbsi_gid,
           s.pbsi_ruid, s.pbsi_rgid, s.pbsi_svuid, s.pbsi_svgid, s.pbsi_rfu);
    printf("getsid %d getpgrp %d isatty0 %d\n", getsid(0), getpgrp(), isatty(0));
    return 0;
}
