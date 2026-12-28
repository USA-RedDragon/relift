/**
 * @file hostmisc_wasi.c
 * @brief hostmisc.h on a WASI host. WebAssembly linear memory is always
 * resident and never swapped, the program is the only process and has one
 * thread, and WASI has no shared memory between processes, no named pipes
 * and no NTP view: each call answers as a Linux kernel does when that
 * facility is not there. Processor time comes from the WASI clocks, which
 * do not split user from system time.
 */
#if defined(__wasi__)
#include "hostmisc.h"
#include "hostio.h"
#include "linux_priv.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <wasi/api.h>

void *hmx_futex_table(size_t bytes) { (void)bytes; return NULL; }
void hmx_futex_lock(void) {}
void hmx_futex_unlock(void) {}
int hmx_futex_park(uint32_t *gate, uint32_t generation, int64_t ns)
{
    (void)gate;
    (void)generation;
    (void)ns;
    return -L_ENOSYS;
}
void hmx_futex_ring(uint32_t *gate) { (void)gate; }

size_t hmx_page(void)
{
    static size_t page;
    if (!page) {
        long p = sysconf(_SC_PAGESIZE);
        page = p > 0 ? (size_t)p : 65536;
    }
    return page;
}

int64_t hmx_lock(void *p, size_t n, bool on)
{
    (void)p;
    (void)n;
    (void)on;
    return 0;
}

int64_t hmx_sync(void *p, size_t n, bool sync)
{
    (void)p;
    (void)n;
    (void)sync;
    return 0;
}

int64_t hmx_resident(void *p, size_t n, uint8_t *out)
{
    (void)p;
    size_t pages = (n + hmx_page() - 1) / hmx_page();
    for (size_t i = 0; i < pages; i++)
        out[i] = 1;
    return 0;
}

bool hmx_has_barrier(void) { return true; }

int64_t hmx_barrier(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
}

bool hmx_has_global(void) { return false; }

int64_t hmx_barrier_global(bool reg)
{
    (void)reg;
    return -L_EINVAL;
}

bool hmx_has_system(void) { return false; }

int64_t hmx_barrier_system(void) { return -L_EINVAL; }

int64_t hmx_fadvise(int fd, int64_t off, int64_t len, int advice)
{
    static const int map[6] = { POSIX_FADV_NORMAL, POSIX_FADV_RANDOM, POSIX_FADV_SEQUENTIAL, POSIX_FADV_WILLNEED, POSIX_FADV_DONTNEED, POSIX_FADV_NOREUSE };
    if (advice < 0 || advice > 5)
        return -L_EINVAL;
    int r = posix_fadvise(fd, (off_t)off, (off_t)len, map[advice]);
    return r == 0 ? 0 : -lx_errno(r);
}

int64_t hmx_timex(bool adjtime_left, int64_t v[HMX_TIMEX_FIELDS])
{
    (void)adjtime_left;
    memset(v, 0, HMX_TIMEX_FIELDS * sizeof v[0]);
    v[HMX_TIMEX_MAXERROR] = 16000000;
    v[HMX_TIMEX_ESTERROR] = 16000000;
    v[HMX_TIMEX_STATUS] = 0x40;
    v[HMX_TIMEX_CONSTANT] = 2;
    v[HMX_TIMEX_PRECISION] = 1;
    v[HMX_TIMEX_TOLERANCE] = 32768000;
    v[HMX_TIMEX_TICK] = 10000;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    v[HMX_TIMEX_SEC] = (int64_t)tv.tv_sec;
    v[HMX_TIMEX_USEC] = (int64_t)tv.tv_usec;
    return 5;
}

static int64_t wasi_cpu_ns(__wasi_clockid_t id, int64_t *ns)
{
    __wasi_timestamp_t t;
    if (__wasi_clock_time_get(id, 1, &t) != 0)
        return -L_EINVAL;
    *ns = (int64_t)t;
    return 0;
}

void hmx_times(int64_t ns[4])
{
    ns[0] = ns[1] = ns[2] = ns[3] = 0;
    wasi_cpu_ns(__WASI_CLOCKID_PROCESS_CPUTIME_ID, &ns[0]);
}

uint64_t hmx_thread_self(void) { return 0; }

int64_t hmx_thread_cpu_ns(const void *host, uint64_t handle, bool user, int64_t *ns)
{
    if (host || handle || user)
        return -L_EINVAL;
    return wasi_cpu_ns(__WASI_CLOCKID_THREAD_CPUTIME_ID, ns);
}

int64_t hmx_proc_cpu_ns(int32_t pid, bool user, int64_t *ns)
{
    if (pid != 0 && pid != hio_pid())
        return -L_EINVAL;
    if (user)
        return -L_EINVAL;
    return wasi_cpu_ns(__WASI_CLOCKID_PROCESS_CPUTIME_ID, ns);
}

int64_t hmx_proc_peer(int32_t pid) { return pid == hio_pid() ? 0 : -L_ESRCH; }

int64_t hmx_tick_ns(void)
{
    __wasi_timestamp_t res;
    if (__wasi_clock_res_get(__WASI_CLOCKID_REALTIME, &res) == 0 && res)
        return (int64_t)res;
    return 4000000;
}

int64_t hmx_punch(int fd, uint64_t off, uint64_t len)
{
    struct stat st;
    if (fstat(fd, &st) != 0)
        return lx_fail();
    uint64_t size = (uint64_t)st.st_size;
    if (off >= size)
        return 0;
    if (len > size - off)
        len = size - off;
    static const char zero[4096];
    while (len) {
        size_t n = len < sizeof zero ? (size_t)len : sizeof zero;
        ssize_t w = pwrite(fd, zero, n, (off_t)off);
        if (w < 0)
            return lx_fail();
        off += (uint64_t)w;
        len -= (uint64_t)w;
    }
    return 0;
}

int64_t hmx_cachestat(int fd, uint64_t off, uint64_t len, uint64_t page, uint64_t out[5])
{
    (void)fd;
    (void)off;
    (void)len;
    (void)page;
    memset(out, 0, 5 * sizeof out[0]);
    return -L_ENOSYS;
}

int64_t hmx_ipc_dir(char *out, size_t cap)
{
    const char *d = getenv("RELIFT_IPC_DIR");
    int n;
    if (d && *d) {
        n = snprintf(out, cap, "%s", d);
    } else {
        const char *base = getenv("XDG_RUNTIME_DIR");
        if (!base || !*base)
            base = getenv("TMPDIR");
        if (!base || !*base)
            base = "/tmp";
        n = snprintf(out, cap, "%s/relift-ipc-%u", base, (unsigned)hio_uid());
    }
    if (n < 0 || (size_t)n >= cap)
        return -L_ENAMETOOLONG;
    if (mkdir(out, 0700) != 0 && errno != EEXIST)
        return lx_fail();
    return 0;
}

int64_t hmx_ns_map(const char *path, size_t size, int *fd, void **base)
{
    int f = open(path, O_RDWR | O_CREAT, 0600);
    if (f < 0)
        return lx_fail();
    void *m = calloc(1, size);
    if (!m) {
        close(f);
        return -L_ENOMEM;
    }
    *fd = f;
    *base = m;
    return 0;
}

void hmx_ns_lock(int fd, bool on)
{
    (void)fd;
    (void)on;
}

void hmx_ns_wait(uint32_t *addr, uint32_t val, int64_t ns)
{
    if (ns <= 0 || __atomic_load_n(addr, __ATOMIC_ACQUIRE) != val)
        return;
    if (ns > 1000000)
        ns = 1000000;
    struct timespec t = { 0, (long)ns };
    nanosleep(&t, NULL);
}

void hmx_ns_wake(uint32_t *addr) { (void)addr; }

int64_t hmx_shm_map(uint64_t addr, uint64_t size, int fd) { return rl_vm_map_fd(&lx.vm, addr, size, fd, 0) == 0 ? 0 : -1; }

int64_t hmx_mq_obj_make(const char *path)
{
    int f = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (f < 0)
        return lx_fail();
    close(f);
    return 0;
}

int64_t hmx_mq_obj_open(const char *path, bool nonblock)
{
    int f = open(path, O_RDWR | (nonblock ? O_NONBLOCK : 0));
    return f < 0 ? lx_fail() : f;
}

void hmx_mq_obj_level(const char *path, int level)
{
    (void)path;
    (void)level;
}

bool hmx_mq_obj_alive(const char *path)
{
    (void)path;
    return false;
}

#endif
