/**
 * @file hostwait_posix.c
 * @brief waitid, wait4 and getrusage on a POSIX host. Linux and Android
 * give every field. macOS leaves si_uid of waitid at 0; the runtime never
 * changes its host ids, so every child it forked has its real uid. macOS keeps maxrss in bytes (made KiB here) and has no
 * RUSAGE_THREAD: a thread's CPU times come from its Mach thread, the other
 * counts are the process's.
 */
#include "hostwait.h"

#if !defined(_WIN32) && !defined(__wasi__)

#include <errno.h>
#include <stdbool.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#include <pthread.h>
#endif

int lx_errno(int e);
int hio_sig_from_host(int sig);

static int64_t fail(void) { return -(int64_t)lx_errno(errno); }

static void from_host(const struct rusage *r, int64_t ru[18])
{
    ru[0] = r->ru_utime.tv_sec;
    ru[1] = r->ru_utime.tv_usec;
    ru[2] = r->ru_stime.tv_sec;
    ru[3] = r->ru_stime.tv_usec;
#if defined(__APPLE__)
    ru[4] = r->ru_maxrss / 1024;
#else
    ru[4] = r->ru_maxrss;
#endif
    ru[5] = r->ru_ixrss;
    ru[6] = r->ru_idrss;
    ru[7] = r->ru_isrss;
    ru[8] = r->ru_minflt;
    ru[9] = r->ru_majflt;
    ru[10] = r->ru_nswap;
    ru[11] = r->ru_inblock;
    ru[12] = r->ru_oublock;
    ru[13] = r->ru_msgsnd;
    ru[14] = r->ru_msgrcv;
    ru[15] = r->ru_nsignals;
    ru[16] = r->ru_nvcsw;
    ru[17] = r->ru_nivcsw;
}

static int host_options(uint32_t o)
{
    int h = WNOHANG;
    if (o & 2)
        h |= WSTOPPED;
    if (o & 4)
        h |= WEXITED;
    if (o & 8)
        h |= WCONTINUED;
    if (o & 0x01000000)
        h |= WNOWAIT;
    return h;
}

int64_t hwait_waitid(int idtype, int32_t id, uint32_t options, hwait_info *info, int64_t ru[18])
{
    idtype_t t = idtype == 1 ? P_PID : idtype == 2 ? P_PGID : P_ALL;
    if (idtype == 2 && id == 0)
        id = (int32_t)getpgid(0);
    siginfo_t s;
    memset(&s, 0, sizeof s);
    struct rusage hr;
    memset(&hr, 0, sizeof hr);
    int o = host_options(options);
    bool reap = ru && !(o & WNOWAIT);
    int r;
    do {
#if defined(__linux__)
        r = (int)syscall(SYS_waitid, t, (id_t)id, &s, o, ru ? &hr : NULL);
        reap = false;
#else
        r = waitid(t, (id_t)id, &s, reap ? o | WNOWAIT : o);
#endif
    } while (r < 0 && errno == EINTR);
    if (r < 0)
        return fail();
    if (s.si_pid == 0)
        return 0;
    if (reap) {
        int st;
        int wo = WNOHANG | (s.si_code == CLD_STOPPED || s.si_code == CLD_TRAPPED ? WUNTRACED : 0) |
                 (s.si_code == CLD_CONTINUED ? WCONTINUED : 0);
        while (wait4(s.si_pid, &st, wo, &hr) < 0 && errno == EINTR) {
        }
    }
    info->pid = (int32_t)s.si_pid;
#if defined(__linux__)
    info->uid = (uint32_t)s.si_uid;
#else
    info->uid = (uint32_t)getuid();
#endif
    info->code = s.si_code;
    info->status = s.si_code == CLD_EXITED ? s.si_status : hio_sig_from_host(s.si_status);
    if (ru)
        from_host(&hr, ru);
    return 1;
}

int64_t hwait_wait4(int32_t pid, int32_t *status, uint32_t options, int64_t ru[18])
{
    int o = WNOHANG;
    if (options & 2)
        o |= WUNTRACED;
    if (options & 8)
        o |= WCONTINUED;
    int st = 0;
    struct rusage hr;
    memset(&hr, 0, sizeof hr);
    pid_t r;
    do
        r = wait4((pid_t)pid, &st, o, &hr);
    while (r < 0 && errno == EINTR);
    if (r < 0)
        return fail();
    if (r == 0)
        return 0;
    int32_t s = 0;
    if (WIFEXITED(st))
        s = (WEXITSTATUS(st) & 0xff) << 8;
    else if (WIFSIGNALED(st))
        s = (hio_sig_from_host(WTERMSIG(st)) & 0x7f) | (WCOREDUMP(st) ? 0x80 : 0);
    else if (WIFSTOPPED(st))
        s = (hio_sig_from_host(WSTOPSIG(st)) << 8) | 0x7f;
#ifdef WIFCONTINUED
    else if (WIFCONTINUED(st))
        s = 0xffff;
#endif
    if (status)
        *status = s;
    if (ru)
        from_host(&hr, ru);
    return r;
}

int64_t hwait_rusage(int who, int64_t ru[18])
{
    struct rusage r;
    memset(ru, 0, 18 * sizeof *ru);
#if defined(RUSAGE_THREAD)
    int h = who == 1 ? RUSAGE_THREAD : who == -1 ? RUSAGE_CHILDREN : RUSAGE_SELF;
    if (getrusage(h, &r) != 0)
        return fail();
    from_host(&r, ru);
    return 0;
#else
    if (getrusage(who == -1 ? RUSAGE_CHILDREN : RUSAGE_SELF, &r) != 0)
        return fail();
    from_host(&r, ru);
#if defined(__APPLE__)
    if (who == 1) {
        mach_port_t t = pthread_mach_thread_np(pthread_self());
        thread_basic_info_data_t b;
        mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
        if (thread_info(t, THREAD_BASIC_INFO, (thread_info_t)&b, &n) == KERN_SUCCESS) {
            ru[0] = b.user_time.seconds;
            ru[1] = b.user_time.microseconds;
            ru[2] = b.system_time.seconds;
            ru[3] = b.system_time.microseconds;
        }
    }
#endif
    return 0;
#endif
}

#endif
