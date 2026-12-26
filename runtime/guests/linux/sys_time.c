/**
 * @file sys_time.c
 * @brief The clocks (clock_gettime, clock_getres, clock_nanosleep and
 * nanosleep, over every clock id the kernel takes, the process and thread
 * processor clocks of any thread included), the calls that set or adjust a
 * clock (clock_settime, settimeofday, stime, adjtimex, clock_adjtime), the old
 * file time calls (utime, utimes), i386 time, alarm and times. An unprivileged program on
 * Linux may read the NTP state but never set a clock, and relift never sets
 * the host's: every setting answers what the kernel answers a process without
 * CAP_SYS_TIME, after the same argument checks in the same order.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostmisc.h"
#include "lxmisc.h"

#include <string.h>

enum { CK_BAD, CK_STATIC, CK_AUX, CK_CPU, CK_FD };

/** @brief The clock ids a kernel without CONFIG_POSIX_AUX_CLOCKS enabled clocks answers ENODEV for: LX_CLOCK_AUX to LX_CLOCK_AUX_LAST. */
enum { LX_CLOCK_AUX = 16, LX_CLOCK_AUX_LAST = 23, LX_CLOCK_SGI_CYCLE = 10, LX_CLOCK_TAI = 11 };

/** @brief Which kind of clock id id is, as clockid_to_kclock sorts it. */
static int clock_kind(int32_t id)
{
    if (id < 0)
        return (id & 7) == 3 ? CK_FD : CK_CPU;
    if (id <= LX_CLOCK_TAI && id != LX_CLOCK_SGI_CYCLE)
        return CK_STATIC;
    if (id >= LX_CLOCK_AUX && id <= LX_CLOCK_AUX_LAST)
        return CK_AUX;
    return CK_BAD;
}

enum { CPU_PROF, CPU_VIRT, CPU_SCHED };

/** @brief How often a sleep on a processor clock looks at it, at most. */
#define CPU_POLL_NS 10000000ll

/** @brief The host handle hmx_thread_self gave on the guest's main thread, 0 before it ran. */
static uint64_t g_main_handle;

void lx_time_main_here(void)
{
    if (!__atomic_load_n(&g_main_handle, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_main_handle, hmx_thread_self(), __ATOMIC_RELEASE);
}

/** @brief The CPU clock id's target: its kind, and its thread (or NULL for the calling one, or the process). */
typedef struct cpuclk {
    int which;
    bool thread;
    const void *host;
    uint64_t handle;
    int32_t pid;
    bool self;
} cpuclk;

/** @brief Resolves a process or thread CPU clock id: 0, or -EINVAL for a clock that names no process or thread of this process. */
static int64_t cpu_resolve(int32_t id, cpuclk *k)
{
    memset(k, 0, sizeof *k);
    k->which = id & 3;
    k->thread = (id & 4) != 0;
    k->pid = ~(id >> 3);
    if (k->which == 3)
        return -L_EINVAL;
    if (k->thread) {
        if (k->pid == 0 || k->pid == lx_cur()->tid) {
            k->self = true;
            return 0;
        }
        int64_t r = -L_EINVAL;
        lx_mutex_lock(&lx_big);
        for (lx_thread *t = lx.threads; t; t = t->next) {
            if (t->tid != k->pid)
                continue;
            if (t->main)
                k->handle = __atomic_load_n(&g_main_handle, __ATOMIC_ACQUIRE);
            else
                k->host = t->rt ? t->rt->host : NULL;
            r = k->host || k->handle ? 0 : -L_EINVAL;
        }
        lx_mutex_unlock(&lx_big);
        return r;
    }
    if (k->pid == 0 || k->pid == lx.pid) {
        k->pid = 0;
        k->self = true;
        return 0;
    }
    if (k->pid < 0)
        return -L_EINVAL;
    int64_t ns;
    return hmx_proc_cpu_ns(k->pid, false, &ns) < 0 ? -L_EINVAL : 0;
}

static int64_t cpu_read(const cpuclk *k, int64_t *ns)
{
    bool user = k->which == CPU_VIRT;
    if (k->thread)
        return hmx_thread_cpu_ns(k->self ? NULL : k->host, k->self ? 0 : k->handle, user, ns);
    return hmx_proc_cpu_ns(k->pid, user, ns);
}

/** @brief The value of static clock id (CLOCK_REALTIME to LX_CLOCK_TAI). */
static int64_t static_read(int32_t id, int64_t *ns)
{
    switch (id) {
    case L_CLOCK_REALTIME:
    case L_CLOCK_REALTIME_COARSE:
    case 8:
        *ns = hio_realtime_ns();
        return 0;
    case LX_CLOCK_TAI: {
        int64_t v[HMX_TIMEX_FIELDS];
        hmx_timex(false, v);
        *ns = hio_realtime_ns() + v[HMX_TIMEX_TAI] * 1000000000ll;
        return 0;
    }
    case L_CLOCK_PROCESS_CPUTIME_ID: return hmx_proc_cpu_ns(0, false, ns);
    case L_CLOCK_THREAD_CPUTIME_ID: return hmx_thread_cpu_ns(NULL, 0, false, ns);
    default:
        *ns = (int64_t)rl_clock_ns();
        return 0;
    }
}

int64_t lx_time_clock_read(int32_t id, int64_t *ns)
{
    if (clock_kind(id) == CK_STATIC)
        return static_read(id, ns);
    cpuclk k;
    int64_t r = cpu_resolve(id, &k);
    return r < 0 ? r : cpu_read(&k, ns);
}

int64_t lx_time_timer_clock(int32_t id)
{
    switch (clock_kind(id)) {
    case CK_STATIC:
        if (id == 8 || id == 9)
            return -L_EPERM;
        if (id == L_CLOCK_MONOTONIC_RAW || id == L_CLOCK_REALTIME_COARSE || id == L_CLOCK_MONOTONIC_COARSE)
            return -L_ENOTSUP;
        return 0;
    case CK_AUX:
    case CK_FD: return -L_ENOTSUP;
    case CK_CPU: {
        cpuclk k;
        return cpu_resolve(id, &k);
    }
    default: return -L_EINVAL;
    }
}

static int64_t put_ns(uint64_t addr, int64_t ns)
{
    if (ns < 0)
        ns = 0;
    return lx_put_timespec(addr, ns / 1000000000, ns % 1000000000) ? 0 : -L_EFAULT;
}

static int64_t sys_clock_gettime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t id = (int32_t)a[0];
    int64_t ns, r;
    switch (clock_kind(id)) {
    case CK_STATIC: r = static_read(id, &ns); break;
    case CK_AUX: return -L_ENODEV;
    case CK_CPU: {
        cpuclk k;
        r = cpu_resolve(id, &k);
        if (r == 0)
            r = cpu_read(&k, &ns);
        break;
    }
    default: return -L_EINVAL;
    }
    return r < 0 ? r : put_ns(a[1], ns);
}

static int64_t sys_clock_getres(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t id = (int32_t)a[0];
    int64_t res = 1;
    switch (clock_kind(id)) {
    case CK_STATIC:
        if (id == L_CLOCK_REALTIME_COARSE || id == L_CLOCK_MONOTONIC_COARSE)
            res = hmx_tick_ns();
        break;
    case CK_AUX: break;
    case CK_CPU: {
        cpuclk k;
        int64_t r = cpu_resolve(id, &k);
        if (r < 0)
            return r;
        if (k.which != CPU_SCHED)
            res = hmx_tick_ns();
        break;
    }
    default: return -L_EINVAL;
    }
    return a[1] ? put_ns(a[1], res) : 0;
}

/**
 * @brief Sleeps until read() reaches target, polling at most every poll ns
 * (0: one wait for the whole time, checked again on waking): 0, or
 * -EINTR when a signal is ready.
 */
static int64_t sleep_until(int64_t (*read)(const void *, int64_t *), const void *arg, int64_t target, int64_t poll)
{
    for (;;) {
        int64_t now;
        int64_t r = read(arg, &now);
        if (r < 0)
            return r;
        if (now >= target)
            return 0;
        int64_t left = target - now;
        if (poll && left > poll)
            left = poll;
        if (lx_wait(-1, 0, left) == -L_EINTR)
            return -L_EINTR;
    }
}

static int64_t read_static(const void *arg, int64_t *ns) { return static_read(*(const int32_t *)arg, ns); }

static int64_t read_cpu(const void *arg, int64_t *ns) { return cpu_read(arg, ns); }

static int64_t read_mono(const void *arg, int64_t *ns)
{
    (void)arg;
    *ns = (int64_t)rl_clock_ns();
    return 0;
}

/**
 * @brief The sleep of clock_nanosleep and nanosleep once the clock and the
 * request are known good. A relative sleep counts monotonic time (or the
 * processor clock's) and stores the time left in rem when a signal ends it;
 * an absolute one sleeps until the clock reaches the time, whatever the clock
 * does meanwhile, and is restarted rather than shortened.
 */
static int64_t do_sleep(int32_t id, bool cpu, const cpuclk *k, bool absolute, int64_t ns, uint64_t rem)
{
    int64_t (*read)(const void *, int64_t *) = cpu ? read_cpu : absolute ? read_static : read_mono;
    const void *arg = cpu ? (const void *)k : (const void *)&id;
    int64_t now;
    int64_t r = read(arg, &now);
    if (r < 0)
        return r;
    int64_t target = absolute ? ns : (now > INT64_MAX - ns ? INT64_MAX : now + ns);
    r = sleep_until(read, arg, target, cpu ? CPU_POLL_NS : 0);
    if (r != -L_EINTR)
        return r;
    if (absolute)
        return -L_ERESTARTNOHAND;
    if (rem) {
        read(arg, &now);
        if (put_ns(rem, target - now) < 0)
            return -L_EFAULT;
    }
    return -L_ERESTART_RESTARTBLOCK;
}

static int64_t sys_clock_nanosleep(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t id = (int32_t)a[0];
    uint32_t flags = (uint32_t)a[1];
    int kind = clock_kind(id);
    bool cpu = false;
    cpuclk k;
    switch (kind) {
    case CK_STATIC:
        if (id == L_CLOCK_THREAD_CPUTIME_ID || id == L_CLOCK_MONOTONIC_RAW || id == L_CLOCK_REALTIME_COARSE ||
            id == L_CLOCK_MONOTONIC_COARSE)
            return -L_ENOTSUP;
        if (id == L_CLOCK_PROCESS_CPUTIME_ID) {
            cpu = true;
            cpu_resolve((int32_t)((~0u << 3) | CPU_SCHED), &k);
        }
        break;
    case CK_AUX:
    case CK_FD: return -L_ENOTSUP;
    case CK_CPU: break;
    default: return -L_EINVAL;
    }
    l_timespec ts;
    if (!lx_get_timespec(a[2], &ts))
        return -L_EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
        return -L_EINVAL;
    if (kind == CK_STATIC && (id == 8 || id == 9)) {
        if (flags & ~(uint32_t)L_TIMER_ABSTIME)
            return -L_EINVAL;
        return -L_EPERM;
    }
    if (kind == CK_CPU) {
        int64_t r = cpu_resolve(id, &k);
        if (r < 0)
            return r;
        if (k.thread)
            return -L_EINVAL;
        cpu = true;
    }
    int64_t ns = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : ts.sec * 1000000000ll + ts.nsec;
    return do_sleep(id, cpu, &k, (flags & L_TIMER_ABSTIME) != 0, ns, (flags & L_TIMER_ABSTIME) ? 0 : a[3]);
}

static int64_t sys_nanosleep(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_timespec ts;
    if (!lx_get_timespec(a[0], &ts))
        return -L_EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
        return -L_EINVAL;
    int64_t ns = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : ts.sec * 1000000000ll + ts.nsec;
    return do_sleep(L_CLOCK_MONOTONIC, false, NULL, false, ns, a[1]);
}

/** @brief KTIME_SEC_MAX less the thirty years of uptime the kernel keeps in reserve (timespec64_valid_settod). */
#define SETTOD_SEC_MAX 8277292036ll

/** @brief do_sys_settimeofday64 without CAP_SYS_TIME: the time's range, then EPERM. */
static int64_t settime_denied(const int64_t *sec, const int64_t *nsec)
{
    if (sec && (*sec < 0 || *nsec < 0 || *nsec >= 1000000000 || *sec > SETTOD_SEC_MAX))
        return -L_EINVAL;
    return -L_EPERM;
}

static int64_t sys_clock_settime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t id = (int32_t)a[0];
    int kind = clock_kind(id);
    if (kind == CK_BAD || (kind == CK_STATIC && id != L_CLOCK_REALTIME))
        return -L_EINVAL;
    l_timespec ts;
    if (!lx_get_timespec(a[1], &ts))
        return -L_EFAULT;
    if (kind == CK_AUX)
        return -L_ENODEV;
    if (kind == CK_FD)
        return -L_EINVAL;
    if (kind == CK_CPU) {
        cpuclk k;
        return cpu_resolve(id, &k) < 0 ? -L_EINVAL : -L_EPERM;
    }
    return settime_denied(&ts.sec, &ts.nsec);
}

static int64_t sys_settimeofday(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t tv[2];
    if (a[0]) {
        if (!lx_get_longs(a[0], tv, 2))
            return -L_EFAULT;
        if (tv[1] > 1000000 || tv[1] < 0)
            return -L_EINVAL;
        tv[1] *= 1000;
    }
    if (a[1]) {
        uint32_t tz[2];
        if (!lx_get_u32(a[1], &tz[0]) || !lx_get_u32(a[1] + 4, &tz[1]))
            return -L_EFAULT;
    }
    return a[0] ? settime_denied(&tv[0], &tv[1]) : -L_EPERM;
}

static int64_t sys_stime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t t;
    if (!lx_get_u32(a[0], &t))
        return -L_EFAULT;
    int64_t sec = (int32_t)t, nsec = 0;
    return settime_denied(&sec, &nsec);
}

static int64_t sys_time32(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t t = (int32_t)(hio_realtime_ns() / 1000000000);
    if (a[0] && !lx_put_u32(a[0], (uint32_t)t))
        return -L_EFAULT;
    return t;
}

enum { LX_ADJ_OFFSET_SINGLESHOT = 0x0001, LX_ADJ_OFFSET_READONLY = 0x2000, LX_ADJ_ADJTIME = 0x8000 };

/** @brief Bytes of the guest's struct timex: the 64-bit __kernel_timex, or the old 32-bit one of i386's adjtimex and clock_adjtime. */
static uint32_t timex_bytes(void) { return lx_ts32 ? 128 : 208; }

/** @brief The field offsets of struct __kernel_timex in the order of hmx_timex's out[], -1 for padding the 32-bit form lacks. */
static const uint8_t g_timex64[HMX_TIMEX_FIELDS] = { 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128, 136, 144, 152, 160 };
/** @brief The same for struct old_timex32: every field one 32-bit word, status, shift and tai included. */
static const uint8_t g_timex32[HMX_TIMEX_FIELDS] = { 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 60, 64, 68, 72, 76, 80 };
/** @brief Which fields of out[] are int (status, shift, tai): 4 bytes in either form. */
static bool timex_int(int i) { return i == HMX_TIMEX_STATUS || i == HMX_TIMEX_SHIFT || i == HMX_TIMEX_TAI; }

/**
 * @brief do_adjtimex for a process without CAP_SYS_TIME: a read (modes 0, or
 * ADJ_OFFSET_SS_READ) fills buf with the clock's NTP state and returns the
 * clock state; any change is EPERM, an LX_ADJ_ADJTIME without
 * LX_ADJ_OFFSET_SINGLESHOT is EINVAL.
 */
static int64_t adjtimex_into(uint8_t *buf)
{
    uint32_t modes;
    memcpy(&modes, buf, 4);
    if (lx_arch_big)
        modes = __builtin_bswap32(modes);
    if (modes & LX_ADJ_ADJTIME) {
        if (!(modes & LX_ADJ_OFFSET_SINGLESHOT))
            return -L_EINVAL;
        if (!(modes & LX_ADJ_OFFSET_READONLY))
            return -L_EPERM;
    } else if (modes) {
        return -L_EPERM;
    }
    int64_t v[HMX_TIMEX_FIELDS];
    int64_t state = hmx_timex((modes & LX_ADJ_ADJTIME) != 0, v);
    const uint8_t *off = lx_ts32 ? g_timex32 : g_timex64;
    for (int i = 0; i < HMX_TIMEX_FIELDS; i++) {
        if (lx_ts32 || timex_int(i)) {
            uint32_t w = (uint32_t)v[i];
            if (lx_arch_big)
                w = __builtin_bswap32(w);
            memcpy(buf + off[i], &w, 4);
        } else {
            uint64_t w = (uint64_t)v[i];
            if (lx_arch_big)
                w = __builtin_bswap64(w);
            memcpy(buf + off[i], &w, 8);
        }
    }
    return state;
}

static int64_t sys_adjtimex(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint8_t buf[208];
    uint32_t n = timex_bytes();
    if (!lx_get(buf, a[0], n))
        return -L_EFAULT;
    int64_t r = adjtimex_into(buf);
    return lx_put(a[0], buf, n) ? r : -L_EFAULT;
}

static int64_t sys_clock_adjtime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint8_t buf[208];
    uint32_t n = timex_bytes();
    if (!lx_get(buf, a[1], n))
        return -L_EFAULT;
    int32_t id = (int32_t)a[0];
    int kind = clock_kind(id);
    int64_t r;
    if (kind == CK_BAD || kind == CK_FD)
        r = -L_EINVAL;
    else if (kind == CK_AUX)
        r = -L_ENODEV;
    else if (kind == CK_CPU || id != L_CLOCK_REALTIME)
        r = -L_ENOTSUP;
    else
        r = adjtimex_into(buf);
    if (r >= 0 && !lx_put(a[1], buf, n))
        return -L_EFAULT;
    return r;
}

/** @brief utime, utimes and futimesat: sets the times of the file at path (followed), relative to dirfd, to t (sec, nsec, sec, nsec; UTIME_NOW when NULL was passed). */
static int64_t set_times_at(int64_t dirfd, uint64_t path_addr, const int64_t t[4])
{
    char path[4096];
    int64_t n = lx_cstr(path_addr, path, sizeof path);
    if (n < 0)
        return n;
    if (n == 0)
        return -L_ENOENT;
    int dir;
    int64_t rc = lx_dir_arg(dirfd, path, &dir);
    if (rc < 0)
        return rc;
    char hp[4096];
    rc = lx_host_path_at(path, hp, sizeof hp, true);
    if (rc < 0)
        return rc;
    return hio_utimens(dir, hp, t, false);
}

static int64_t set_times(uint64_t path_addr, const int64_t t[4]) { return set_times_at((int64_t)L_AT_FDCWD, path_addr, t); }

/** @brief The times of a struct timeval[2] at addr (seconds and microseconds, in the word size of the ABI) as sec, nsec, sec, nsec in t: 0, -EFAULT, or -EINVAL for microseconds out of range; a NULL addr leaves t at UTIME_NOW. */
static int64_t get_timevals(uint64_t addr, int64_t t[4])
{
    if (!addr)
        return 0;
    int64_t v[4];
    if (!lx_get_longs(addr, v, 4))
        return -L_EFAULT;
    if (v[1] >= 1000000 || v[1] < 0 || v[3] >= 1000000 || v[3] < 0)
        return -L_EINVAL;
    t[0] = v[0];
    t[1] = v[1] * 1000;
    t[2] = v[2];
    t[3] = v[3] * 1000;
    return 0;
}

/** @brief UTIME_NOW: the time a NULL times argument sets. */
#define UTIME_NOW 0x3fffffff

static int64_t sys_utime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t t[4] = { 0, UTIME_NOW, 0, UTIME_NOW };
    if (a[1]) {
        int64_t v[2];
        if (!lx_get_longs(a[1], v, 2))
            return -L_EFAULT;
        t[0] = v[0];
        t[1] = 0;
        t[2] = v[1];
        t[3] = 0;
    }
    return set_times(a[0], t);
}

static int64_t sys_utimes(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t t[4] = { 0, UTIME_NOW, 0, UTIME_NOW };
    int64_t rc = get_timevals(a[1], t);
    return rc < 0 ? rc : set_times(a[0], t);
}

/** @brief futimesat(2): utimes relative to a directory descriptor, as the kernel runs it (do_futimesat): the times are read first, and a NULL path names dirfd's own file. */
static int64_t sys_futimesat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t t[4] = { 0, UTIME_NOW, 0, UTIME_NOW };
    int64_t rc = get_timevals(a[2], t);
    if (rc < 0)
        return rc;
    if (a[1])
        return set_times_at((int64_t)(int32_t)a[0], a[1], t);
    int h = lx_host_fd((int)(int32_t)a[0]);
    return h < 0 ? -L_EBADF : hio_utimens(h, "", t, false);
}

static int64_t sys_alarm(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return (int64_t)lx_itimer_alarm((uint32_t)a[0]);
}

/** @brief USER_HZ: the clock ticks of struct tms and times' result. */
#define USER_HZ_NS 10000000ll

static int64_t sys_times(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[0]) {
        int64_t ns[4];
        hmx_times(ns);
        int64_t t[4];
        for (int i = 0; i < 4; i++)
            t[i] = ns[i] / USER_HZ_NS;
        if (!lx_put_longs(a[0], t, 4))
            return -L_EFAULT;
    }
    return (int64_t)(rl_clock_ns() / USER_HZ_NS);
}

lx_sys_fn *lx_time_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64 internal=NR_lx_time,NR_lx_stime,NR_lx_alarm,NR_lx_utime,NR_lx_utimes,NR_lx_futimesat
    switch (nr) {
    case NR_times: return sys_times;
    case NR_clock_gettime: return sys_clock_gettime;
    case NR_clock_getres: return sys_clock_getres;
    case NR_clock_nanosleep: return sys_clock_nanosleep;
    case NR_nanosleep: return sys_nanosleep;
    case NR_clock_settime: return sys_clock_settime;
    case NR_settimeofday: return sys_settimeofday;
    case NR_adjtimex: return sys_adjtimex;
    case NR_clock_adjtime: return sys_clock_adjtime;
    case NR_lx_time: return sys_time32;
    case NR_lx_stime: return sys_stime;
    case NR_lx_alarm: return sys_alarm;
    case NR_lx_utime: return sys_utime;
    case NR_lx_utimes: return sys_utimes;
    case NR_lx_futimesat: return sys_futimesat;
    default: return NULL;
    }
    /// coverage:end
}
