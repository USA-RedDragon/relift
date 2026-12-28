/**
 * @file hostmisc_posix.c
 * @brief hostmisc.h on POSIX hosts (Linux, Android, macOS, iOS): mlock,
 * msync, mincore, the process barrier (Linux's membarrier, else a register
 * read of every thread on Apple hosts) and posix_fadvise.
 */
#if !defined(_WIN32) && !defined(__wasi__)
#include "hostmisc.h"
#include "linux_priv.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/membarrier.h>
#include <sys/syscall.h>
#endif
#if defined(__linux__)
#include <sys/timex.h>
#endif
#if defined(__wasi__)
#include <wasi/api.h>
#endif
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_state.h>
#endif

#if defined(__linux__) && defined(SYS_futex) && !defined(__ANDROID__)
typedef struct shared_table {
    pthread_mutex_t lock;
    uint64_t payload[];
} shared_table;

static shared_table *table;

void *hmx_futex_table(size_t bytes)
{
    if (table)
        return table->payload;
    size_t size = sizeof *table + bytes;
    shared_table *t = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
    if (t == MAP_FAILED)
        return NULL;
    pthread_mutexattr_t attr;
    if (!pthread_mutexattr_init(&attr)) {
        bool ok = !pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED) &&
                  !pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST) && !pthread_mutex_init(&t->lock, &attr);
        pthread_mutexattr_destroy(&attr);
        if (ok) {
            table = t;
            return t->payload;
        }
    }
    munmap(t, size);
    return NULL;
}

void hmx_futex_lock(void)
{
    if (pthread_mutex_lock(&table->lock) == EOWNERDEAD)
        pthread_mutex_consistent(&table->lock);
}

void hmx_futex_unlock(void) { pthread_mutex_unlock(&table->lock); }

int hmx_futex_park(uint32_t *gate, uint32_t generation, int64_t ns)
{
    struct timespec timeout = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    long rc = syscall(SYS_futex, gate, 0, generation, ns < 0 ? NULL : &timeout, NULL, 0);
    return rc < 0 && errno != EINTR && errno != EAGAIN ? -lx_errno(errno) : 0;
}

void hmx_futex_ring(uint32_t *gate)
{
    __atomic_add_fetch(gate, 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, gate, 1, 1, NULL, NULL, 0);
}
#else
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
#endif

size_t hmx_page(void)
{
    static size_t page;
    if (!page) {
        long p = sysconf(_SC_PAGESIZE);
        page = p > 0 ? (size_t)p : 4096;
    }
    return page;
}

int64_t hmx_lock(void *p, size_t n, bool on)
{
    if (n == 0)
        return 0;
    int r = on ? mlock(p, n) : munlock(p, n);
    return r == 0 ? 0 : lx_fail();
}

int64_t hmx_sync(void *p, size_t n, bool sync)
{
    if (n == 0)
        return 0;
    if (msync(p, n, sync ? MS_SYNC : MS_ASYNC) == 0)
        return 0;
    return errno == ENOMEM || errno == EINVAL ? 0 : lx_fail();
}

int64_t hmx_resident(void *p, size_t n, uint8_t *out)
{
    size_t pages = (n + hmx_page() - 1) / hmx_page();
    if (pages == 0)
        return 0;
#if defined(__APPLE__)
    char *v = malloc(pages);
#else
    unsigned char *v = malloc(pages);
#endif
    if (!v)
        return -L_ENOMEM;
    int r = mincore(p, pages * hmx_page(), v);
    if (r == 0)
        for (size_t i = 0; i < pages; i++)
            out[i] = (uint8_t)(v[i] & 1);
    int e = errno;
    free(v);
    return r == 0 ? 0 : -lx_errno(e);
}

#if defined(__linux__)
static int membarrier(int cmd) { return (int)syscall(__NR_membarrier, cmd, 0u, 0); }

/** @brief The host's membarrier commands (MEMBARRIER_CMD_QUERY), 0 when it has none; read once. */
static int host_cmds(void)
{
    static int cmds = -1;
    int c = __atomic_load_n(&cmds, __ATOMIC_RELAXED);
    if (c < 0) {
        c = membarrier(MEMBARRIER_CMD_QUERY);
        if (c < 0)
            c = 0;
        __atomic_store_n(&cmds, c, __ATOMIC_RELAXED);
    }
    return c;
}

/** @brief Whether this process registered for the host's private expedited barrier. */
static int private_ready;
#endif

bool hmx_has_barrier(void)
{
#if defined(__linux__)
    return (host_cmds() & MEMBARRIER_CMD_PRIVATE_EXPEDITED) != 0;
#elif defined(__APPLE__)
    return true;
#else
    return false;
#endif
}

int64_t hmx_barrier(void)
{
#if defined(__linux__)
    if (!__atomic_load_n(&private_ready, __ATOMIC_ACQUIRE)) {
        if (membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED) != 0)
            return lx_fail();
        __atomic_store_n(&private_ready, 1, __ATOMIC_RELEASE);
    }
    return membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED) == 0 ? 0 : lx_fail();
#elif defined(__APPLE__)
    thread_act_array_t threads;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS)
        return -L_ENOMEM;
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        uintptr_t sp;
        uintptr_t regs[128];
        size_t nregs = sizeof regs / sizeof regs[0];
        thread_get_register_pointer_values(threads[i], &sp, &nregs, regs);
        mach_port_deallocate(mach_task_self(), threads[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof threads[0]);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
#else
    return -L_EINVAL;
#endif
}

bool hmx_has_global(void)
{
#if defined(__linux__)
    return (host_cmds() & MEMBARRIER_CMD_GLOBAL_EXPEDITED) != 0;
#else
    return false;
#endif
}

int64_t hmx_barrier_global(bool reg)
{
#if defined(__linux__)
    int r = membarrier(reg ? MEMBARRIER_CMD_REGISTER_GLOBAL_EXPEDITED : MEMBARRIER_CMD_GLOBAL_EXPEDITED);
    return r == 0 ? 0 : lx_fail();
#else
    (void)reg;
    return -L_EINVAL;
#endif
}

bool hmx_has_system(void)
{
#if defined(__linux__)
    return (host_cmds() & MEMBARRIER_CMD_GLOBAL) != 0;
#else
    return false;
#endif
}

int64_t hmx_barrier_system(void)
{
#if defined(__linux__)
    return membarrier(MEMBARRIER_CMD_GLOBAL) == 0 ? 0 : lx_fail();
#else
    return -L_EINVAL;
#endif
}

int64_t hmx_fadvise(int fd, int64_t off, int64_t len, int advice)
{
#if defined(__APPLE__)
    if (advice == 3) {
        struct stat st;
        if (fstat(fd, &st) != 0)
            return lx_fail();
        int64_t end = len ? off + len : (int64_t)st.st_size;
        if (end > st.st_size)
            end = st.st_size;
        if (end > off) {
            int64_t n = end - off;
            struct radvisory ra = { .ra_offset = off, .ra_count = n > 0x7fffffff ? 0x7fffffff : (int)n };
            fcntl(fd, F_RDADVISE, &ra);
        }
    } else if (advice == 1 || advice == 2) {
        fcntl(fd, F_RDAHEAD, advice == 2 ? 1 : 0);
    } else if (advice == 4) {
        fcntl(fd, F_NOCACHE, 0);
    }
    return 0;
#else
    static const int map[6] = { POSIX_FADV_NORMAL, POSIX_FADV_RANDOM, POSIX_FADV_SEQUENTIAL, POSIX_FADV_WILLNEED, POSIX_FADV_DONTNEED, POSIX_FADV_NOREUSE };
    if (advice < 0 || advice > 5)
        return -L_EINVAL;
    int r = posix_fadvise(fd, (off_t)off, (off_t)len, map[advice]);
    return r == 0 ? 0 : -lx_errno(r);
#endif
}

/** @brief The NTP view of a host clock that has none: unsynchronized, as Linux reports a clock no NTP daemon has touched. */
static int64_t unsynced(int64_t v[HMX_TIMEX_FIELDS])
{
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

int64_t hmx_timex(bool adjtime_left, int64_t v[HMX_TIMEX_FIELDS])
{
#if defined(__linux__)
    struct timex t;
    memset(&t, 0, sizeof t);
    t.modes = adjtime_left ? 0xa001 : 0;
    int r = (int)syscall(SYS_adjtimex, &t);
    if (r < 0)
        return unsynced(v);
    const long f[HMX_TIMEX_FIELDS] = { t.offset, t.freq, t.maxerror, t.esterror, t.status, t.constant, t.precision, t.tolerance,
                                       (long)t.time.tv_sec, (long)t.time.tv_usec, t.tick, t.ppsfreq, t.jitter, t.shift,
                                       t.stabil, t.jitcnt, t.calcnt, t.errcnt, t.stbcnt, t.tai };
    for (int i = 0; i < HMX_TIMEX_FIELDS; i++)
        v[i] = f[i];
    return r;
#else
    (void)adjtime_left;
    return unsynced(v);
#endif
}

static int64_t tv_ns(struct timeval tv) { return (int64_t)tv.tv_sec * 1000000000ll + (int64_t)tv.tv_usec * 1000; }

void hmx_times(int64_t ns[4])
{
    struct rusage self, kids;
    memset(&self, 0, sizeof self);
    memset(&kids, 0, sizeof kids);
    getrusage(RUSAGE_SELF, &self);
    getrusage(RUSAGE_CHILDREN, &kids);
    ns[0] = tv_ns(self.ru_utime);
    ns[1] = tv_ns(self.ru_stime);
    ns[2] = tv_ns(kids.ru_utime);
    ns[3] = tv_ns(kids.ru_stime);
}

static int64_t ts_ns(struct timespec t) { return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec; }

uint64_t hmx_thread_self(void)
{
#if defined(__APPLE__)
    return (uint64_t)pthread_mach_thread_np(pthread_self());
#else
    clockid_t id;
    if (pthread_getcpuclockid(pthread_self(), &id) != 0)
        return 0;
    return (uint64_t)(uint32_t)id | (1ull << 32);
#endif
}

#if defined(__APPLE__)
static int64_t mach_thread_ns(mach_port_t th, bool user, int64_t *ns)
{
    thread_basic_info_data_t info;
    mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
    if (thread_info(th, THREAD_BASIC_INFO, (thread_info_t)&info, &n) != KERN_SUCCESS)
        return -L_EINVAL;
    int64_t u = (int64_t)info.user_time.seconds * 1000000000ll + (int64_t)info.user_time.microseconds * 1000;
    int64_t s = (int64_t)info.system_time.seconds * 1000000000ll + (int64_t)info.system_time.microseconds * 1000;
    *ns = user ? u : u + s;
    return 0;
}
#endif

#if defined(__wasi__)
static int64_t wasi_cpu_ns(__wasi_clockid_t id, int64_t *ns)
{
    __wasi_timestamp_t t;
    if (__wasi_clock_time_get(id, 1, &t) != 0)
        return -L_EINVAL;
    *ns = (int64_t)t;
    return 0;
}
#endif

int64_t hmx_thread_cpu_ns(const void *host, uint64_t handle, bool user, int64_t *ns)
{
#if defined(__wasi__)
    if (host || handle || user)
        return -L_EINVAL;
    return wasi_cpu_ns(__WASI_CLOCKID_THREAD_CPUTIME_ID, ns);
#elif defined(__APPLE__)
    if (host)
        return mach_thread_ns(pthread_mach_thread_np(*(const pthread_t *)host), false, ns);
    if (handle)
        return mach_thread_ns((mach_port_t)handle, false, ns);
    mach_port_t self = mach_thread_self();
    int64_t r = mach_thread_ns(self, user, ns);
    mach_port_deallocate(mach_task_self(), self);
    return r;
#else
    clockid_t id;
    if (host) {
        if (pthread_getcpuclockid(*(const pthread_t *)host, &id) != 0)
            return -L_EINVAL;
    } else if (handle) {
        id = (clockid_t)(int32_t)(uint32_t)handle;
    } else {
#if defined(__linux__) && defined(RUSAGE_THREAD)
        if (user) {
            struct rusage ru;
            if (getrusage(RUSAGE_THREAD, &ru) != 0)
                return lx_fail();
            *ns = (int64_t)ru.ru_utime.tv_sec * 1000000000ll + (int64_t)ru.ru_utime.tv_usec * 1000;
            return 0;
        }
#endif
        id = CLOCK_THREAD_CPUTIME_ID;
    }
    struct timespec t;
    if (clock_gettime(id, &t) != 0)
        return -L_EINVAL;
    *ns = ts_ns(t);
    return 0;
#endif
}

int64_t hmx_proc_cpu_ns(int32_t pid, bool user, int64_t *ns)
{
    if (pid == 0 || pid == (int32_t)getpid()) {
#if defined(__wasi__)
        if (user)
            return -L_EINVAL;
        return wasi_cpu_ns(__WASI_CLOCKID_PROCESS_CPUTIME_ID, ns);
#else
        if (!user) {
            struct timespec t;
            if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) != 0)
                return lx_fail();
            *ns = ts_ns(t);
            return 0;
        }
        struct rusage ru;
        if (getrusage(RUSAGE_SELF, &ru) != 0)
            return lx_fail();
        *ns = (int64_t)ru.ru_utime.tv_sec * 1000000000ll + (int64_t)ru.ru_utime.tv_usec * 1000;
        return 0;
#endif
    }
#if defined(__linux__)
    clockid_t id = (clockid_t)(((unsigned)~pid << 3) | (user ? 1u : 2u));
    struct timespec t;
    if (clock_gettime(id, &t) != 0)
        return errno == EINVAL ? -L_EINVAL : lx_fail();
    *ns = ts_ns(t);
    return 0;
#elif defined(__APPLE__)
    struct rusage_info_v2 ri;
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&ri) != 0)
        return -L_EINVAL;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint64_t u = ri.ri_user_time * tb.numer / tb.denom, s = ri.ri_system_time * tb.numer / tb.denom;
    *ns = (int64_t)(user ? u : u + s);
    return 0;
#else
    (void)user;
    (void)ns;
    return -L_EINVAL;
#endif
}

int64_t hmx_proc_peer(int32_t pid)
{
    if (pid <= 0 || (kill(pid, 0) != 0 && errno == ESRCH))
        return -L_ESRCH;
#if defined(__linux__)
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return -L_ESRCH;
    char line[256];
    char state = 0;
    long uid = -1;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "State:", 6))
            sscanf(line + 6, " %c", &state);
        else if (!strncmp(line, "Uid:", 4))
            sscanf(line + 4, "%*ld %ld", &uid);
    }
    fclose(f);
    if (state == 'Z' || state == 'X')
        return -L_ESRCH;
    return uid == (long)geteuid() ? 0 : -L_EACCES;
#elif defined(__APPLE__)
    struct proc_bsdinfo bi;
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof bi) != (int)sizeof bi)
        return kill(pid, 0) == 0 ? 0 : -L_EACCES;
    if (bi.pbi_status == SZOMB)
        return -L_ESRCH;
    return bi.pbi_uid == geteuid() ? 0 : -L_EACCES;
#else
    return kill(pid, 0) == 0 ? 0 : -L_EACCES;
#endif
}

int64_t hmx_tick_ns(void)
{
#if defined(__linux__) && defined(CLOCK_REALTIME_COARSE)
    struct timespec t;
    if (clock_getres(CLOCK_REALTIME_COARSE, &t) == 0 && (t.tv_sec || t.tv_nsec))
        return ts_ns(t);
#endif
    return 4000000;
}

int64_t hmx_punch(int fd, uint64_t off, uint64_t len)
{
#if defined(__linux__) && defined(FALLOC_FL_PUNCH_HOLE)
    if (fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)off, (off_t)len) == 0)
        return 0;
    if (errno != EOPNOTSUPP && errno != ENOSYS)
        return lx_fail();
#endif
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
    memset(out, 0, 5 * sizeof out[0]);
#if defined(__linux__) && defined(__NR_cachestat)
    struct {
        uint64_t off, len;
    } range = { off, len };
    uint64_t cs[5];
    if (syscall(__NR_cachestat, fd, &range, cs, 0) == 0) {
        memcpy(out, cs, sizeof cs);
        return 0;
    }
    if (errno != ENOSYS)
        return lx_fail();
#endif
    struct stat st;
    if (fstat(fd, &st) != 0)
        return lx_fail();
    uint64_t size = (uint64_t)st.st_size;
    uint64_t first = off / page;
    uint64_t last = len == 0 ? UINT64_MAX : (off + len - 1) / page;
    uint64_t file_pages = (size + page - 1) / page;
    if (first >= file_pages)
        return 0;
    if (last >= file_pages)
        last = file_pages - 1;
    size_t hp = hmx_page();
    uint64_t from = first * page / hp * hp;
    uint64_t to = (last + 1) * page;
    if (to > size)
        to = size;
    size_t span = (size_t)(to - from);
    void *m = mmap(NULL, span, PROT_READ, MAP_SHARED, fd, (off_t)from);
    if (m == MAP_FAILED)
        return 0;
    size_t hpages = (span + hp - 1) / hp;
    uint8_t *res = malloc(hpages ? hpages : 1);
    if (!res) {
        munmap(m, span);
        return -L_ENOMEM;
    }
    int64_t r = hmx_resident(m, span, res);
    if (r == 0)
        for (uint64_t pg = first; pg <= last; pg++)
            out[0] += res[(pg * page - from) / hp] & 1;
    free(res);
    munmap(m, span);
    return r;
}

int64_t hmx_ipc_dir(char *out, size_t cap)
{
    const char *d = getenv("RELIFT_IPC_DIR");
    int n;
    if (d && *d) {
        n = snprintf(out, cap, "%s", d);
    } else {
        const char *base = NULL;
#if !defined(__APPLE__)
        base = getenv("XDG_RUNTIME_DIR");
#endif
        if (!base || !*base)
            base = getenv("TMPDIR");
        if (!base || !*base)
#if defined(__ANDROID__)
            base = "/data/local/tmp";
#else
            base = "/tmp";
#endif
        n = snprintf(out, cap, "%s/relift-ipc-%u", base, (unsigned)getuid());
    }
    if (n < 0 || (size_t)n >= cap)
        return -L_ENAMETOOLONG;
    if (mkdir(out, 0700) != 0 && errno != EEXIST)
        return lx_fail();
    return 0;
}

int64_t hmx_ns_map(const char *path, size_t size, int *fd, void **base)
{
    int f = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (f < 0)
        return lx_fail();
    struct stat st;
    if (fstat(f, &st) != 0 || ((size_t)st.st_size < size && ftruncate(f, (off_t)size) != 0)) {
        int64_t r = lx_fail();
        close(f);
        return r;
    }
    void *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    if (m == MAP_FAILED) {
        int64_t r = lx_fail();
        close(f);
        return r;
    }
    *fd = f;
    *base = m;
    return 0;
}

void hmx_ns_lock(int fd, bool on)
{
    struct flock fl;
    memset(&fl, 0, sizeof fl);
    fl.l_type = on ? F_WRLCK : F_UNLCK;
    fl.l_whence = SEEK_SET;
    while (fcntl(fd, F_SETLKW, &fl) != 0 && errno == EINTR)
        ;
}

void hmx_ns_wait(uint32_t *addr, uint32_t val, int64_t ns)
{
    if (ns <= 0)
        return;
#if defined(__linux__)
    struct timespec t = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
    syscall(SYS_futex, addr, 0, val, &t, NULL, 0);
#else
    if (__atomic_load_n(addr, __ATOMIC_ACQUIRE) != val)
        return;
    if (ns > 1000000)
        ns = 1000000;
    struct timespec t = { 0, (long)ns };
    nanosleep(&t, NULL);
#endif
}

void hmx_ns_wake(uint32_t *addr)
{
#if defined(__linux__)
    syscall(SYS_futex, addr, 1, 0x7fffffff, NULL, NULL, 0);
#else
    (void)addr;
#endif
}

int64_t hmx_shm_map(uint64_t addr, uint64_t size, int fd) { return rl_vm_map_fd(&lx.vm, addr, size, fd, 0) == 0 ? 0 : -1; }

int64_t hmx_mq_obj_make(const char *path) { return mkfifo(path, 0600) == 0 ? 0 : lx_fail(); }

int64_t hmx_mq_obj_open(const char *path, bool nonblock)
{
    int f = open(path, O_RDWR | O_CLOEXEC | (nonblock ? O_NONBLOCK : 0));
    return f < 0 ? lx_fail() : f;
}

void hmx_mq_obj_level(const char *path, int level)
{
    int f = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (f < 0)
        return;
    char b[4096];
    while (read(f, b, sizeof b) > 0)
        ;
    if (level == 1) {
        b[0] = 1;
        while (write(f, b, 1) < 0 && errno == EINTR)
            ;
    } else if (level == 2) {
        memset(b, 2, sizeof b);
        while (write(f, b, sizeof b) > 0)
            ;
        while (write(f, b, 1) > 0)
            ;
    }
    close(f);
}

bool hmx_mq_obj_alive(const char *path)
{
    int f = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (f >= 0) {
        close(f);
        return true;
    }
    return errno != ENXIO && errno != ENOENT;
}
#endif