/**
 * @file hostwait_wasi.c
 * @brief waitid, wait4 and getrusage on a WASI host: the program runs as one
 * process with no children, so a wait finds none (ECHILD) and the children's
 * usage is zero. The process's and thread's processor time comes from the
 * WASI clocks, which do not split user from system time: all of it is user
 * time (WebAssembly has no kernel time of its own). WASI counts no memory,
 * faults, block I/O, messages, signals or context switches.
 */
#include "hostwait.h"

#if defined(__wasi__)

#include <string.h>
#include <wasi/api.h>

int64_t hwait_waitid(int idtype, int32_t id, uint32_t options, hwait_info *info, int64_t ru[18])
{
    (void)idtype;
    (void)id;
    (void)options;
    (void)info;
    (void)ru;
    return -L_ECHILD;
}

int64_t hwait_wait4(int32_t pid, int32_t *status, uint32_t options, int64_t ru[18])
{
    (void)pid;
    (void)status;
    (void)options;
    (void)ru;
    return -L_ECHILD;
}

int64_t hwait_rusage(int who, int64_t ru[18])
{
    memset(ru, 0, 18 * sizeof *ru);
    if (who == -1)
        return 0;
    __wasi_timestamp_t t;
    if (__wasi_clock_time_get(who == 1 ? __WASI_CLOCKID_THREAD_CPUTIME_ID : __WASI_CLOCKID_PROCESS_CPUTIME_ID, 1, &t) == 0) {
        ru[0] = (int64_t)(t / 1000000000u);
        ru[1] = (int64_t)(t % 1000000000u / 1000u);
    }
    return 0;
}

#endif
