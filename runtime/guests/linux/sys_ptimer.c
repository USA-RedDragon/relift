/**
 * @file sys_ptimer.c
 * @brief POSIX per-process timers (timer_create, timer_settime,
 * timer_gettime, timer_getoverrun, timer_delete) over every clock the kernel
 * arms them on: CLOCK_REALTIME (an absolute expiry follows the wall clock, a
 * relative one counts monotonic time, as hrtimers do), CLOCK_MONOTONIC,
 * CLOCK_BOOTTIME, CLOCK_TAI and the process and thread processor clocks. The
 * helper thread of process.c runs them beside the interval timers
 * (lx_itimer_run): a due timer queues its signal with a full LX_SI_TIMER siginfo
 * through lx_signal_post_info, and an expiry while that signal still waits
 * adds to its overrun, which the queued siginfo carries and timer_getoverrun
 * reports once it is taken. Timers are not inherited by a fork and end at an
 * execve, as the kernel's.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostmisc.h"
#include "lxmisc.h"
#include "sys_proc.h"

#include <stdlib.h>
#include <string.h>

enum { LX_SIGEV_SIGNAL = 0, LX_SIGEV_NONE = 1, LX_SIGEV_THREAD = 2, LX_SIGEV_THREAD_ID = 4 };
enum { LX_SI_TIMER = -2 };
/** @brief The most timers a process holds; the kernel's limit is its memory, which a guest reaches far later. */
#define MAX_TIMERS 65536
/** @brief How often a timer on a processor clock, or on the wall clock with an absolute expiry, looks at its clock, at most. */
#define POLL_CPU_NS 10000000ll
#define POLL_WALL_NS 1000000000ll

typedef struct ptimer {
    bool used;
    /** @brief The timer's id, 0 to INT_MAX: the next free one, or the one PR_TIMER_CREATE_RESTORE_IDS asked for. */
    int32_t id;
    int32_t clock;
    /** @brief The clock the expiry counts: the timer's, or CLOCK_MONOTONIC for a relative CLOCK_REALTIME expiry. */
    int32_t base;
    int notify;
    int signo;
    /** @brief The thread a LX_SIGEV_THREAD_ID timer signals. */
    int32_t tid;
    uint64_t value;
    bool armed;
    /** @brief Whether due holds an expiry (an armed timer's, or a LX_SIGEV_NONE timer's that never fires). */
    bool due_set;
    /** @brief The expiry on clock base, in nanoseconds. */
    int64_t due;
    int64_t interval;
    /** @brief Whether the timer's signal was queued and may not have been taken yet. */
    bool posted;
    /** @brief The overrun the queued signal carries. */
    int64_t overrun;
    /** @brief The overrun of the last signal taken (timer_getoverrun). */
    int64_t overrun_last;
} ptimer;

static lx_mutex g_lock = LX_MUTEX_INIT;
static ptimer *g_timers;
static uint32_t g_count;
static uint32_t g_next;

/** @brief The clock reading a timer counts, for its base clock. */
static int64_t base_now(int32_t base, int64_t *ns)
{
    switch (base) {
    case L_CLOCK_REALTIME:
        *ns = hio_realtime_ns();
        return 0;
    case 11: {
        int64_t v[HMX_TIMEX_FIELDS];
        hmx_timex(false, v);
        *ns = hio_realtime_ns() + v[HMX_TIMEX_TAI] * 1000000000ll;
        return 0;
    }
    case L_CLOCK_MONOTONIC:
    case L_CLOCK_BOOTTIME:
        *ns = (int64_t)rl_clock_ns();
        return 0;
    default: return lx_time_clock_read(base, ns);
    }
}

static bool is_cpu(int32_t base) { return base == L_CLOCK_PROCESS_CPUTIME_ID || base == L_CLOCK_THREAD_CPUTIME_ID || base < 0; }

static ptimer *find(int32_t id)
{
    if (id < 0)
        return NULL;
    if ((uint32_t)id < g_count && g_timers[id].used && g_timers[id].id == id)
        return &g_timers[id];
    for (uint32_t i = 0; i < g_count; i++)
        if (g_timers[i].used && g_timers[i].id == id)
            return &g_timers[i];
    return NULL;
}

/** @brief Whether the timer's signal still waits for its thread or the process; under g_lock. */
static bool still_queued(const ptimer *t)
{
    bool q = false;
    lx_mutex_lock(&lx_big);
    for (lx_thread *x = lx.threads; x && !q; x = x->next)
        if (!(t->notify & LX_SIGEV_THREAD_ID) || x->tid == t->tid)
            q = lx_signal_queued_for(x, t->signo);
    lx_mutex_unlock(&lx_big);
    return q;
}

/** @brief Moves a taken signal's overrun to overrun_last; under g_lock. */
static void settle(ptimer *t)
{
    if (t->posted && !still_queued(t)) {
        t->overrun_last = t->overrun;
        t->overrun = 0;
        t->posted = false;
    }
}

/** @brief Queues the timer's signal with its siginfo, or for LX_SIGEV_THREAD_ID its thread's (dropped when the thread is gone); under g_lock. */
static void post(ptimer *t, int32_t id)
{
    uint8_t info[L_SIGINFO_BYTES];
    memset(info, 0, sizeof info);
    int32_t head[3] = { t->signo, 0, LX_SI_TIMER };
    for (int i = 0; i < 3; i++) {
        uint32_t w = lx_g32((uint32_t)head[i]);
        memcpy(info + 4 * i, &w, 4);
    }
    uint32_t u = lx_siginfo_union_offset();
    uint32_t w = lx_g32((uint32_t)id);
    memcpy(info + u, &w, 4);
    w = lx_g32((uint32_t)(t->overrun > 0x7fffffff ? 0x7fffffff : t->overrun));
    memcpy(info + u + 4, &w, 4);
    if (lx_arch_word == 8) {
        uint64_t v = lx_arch_big ? __builtin_bswap64(t->value) : t->value;
        memcpy(info + u + 8, &v, 8);
    } else {
        w = lx_g32((uint32_t)t->value);
        memcpy(info + u + 8, &w, 4);
    }
    lx_thread *to = NULL;
    if (t->notify & LX_SIGEV_THREAD_ID) {
        lx_mutex_lock(&lx_big);
        for (lx_thread *x = lx.threads; x; x = x->next)
            if (x->tid == t->tid)
                to = x;
        lx_mutex_unlock(&lx_big);
        if (!to)
            return;
    }
    lx_signal_post_info(to, t->signo, info);
    t->posted = true;
}

int64_t lx_ptimer_run(void)
{
    int64_t next = -1;
    lx_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_count; i++) {
        ptimer *t = &g_timers[i];
        if (!t->used || !t->armed)
            continue;
        settle(t);
        int64_t now;
        if (base_now(t->base, &now) < 0) {
            t->armed = false;
            continue;
        }
        if (now >= t->due) {
            int64_t missed = 0;
            if (t->interval > 0) {
                missed = (now - t->due) / t->interval;
                t->due += t->interval * (missed + 1);
            } else {
                t->armed = false;
                t->due_set = false;
            }
            if (t->posted) {
                t->overrun += missed + 1;
            } else {
                t->overrun = missed;
            }
            post(t, t->id);
        }
        if (!t->armed)
            continue;
        int64_t left = t->due - now;
        if (is_cpu(t->base) && left > POLL_CPU_NS)
            left = POLL_CPU_NS;
        if ((t->base == L_CLOCK_REALTIME || t->base == 11) && left > POLL_WALL_NS)
            left = POLL_WALL_NS;
        if (next < 0 || left < next)
            next = left;
    }
    lx_mutex_unlock(&g_lock);
    return next;
}

void lx_ptimer_fork_child(void)
{
    static const lx_mutex fresh = LX_MUTEX_INIT;
    g_lock = fresh;
    free(g_timers);
    g_timers = NULL;
    g_count = 0;
    g_next = 0;
}

/** @brief Reads the guest's struct sigevent: value, signo, notify and the thread id. */
static bool get_sigevent(uint64_t addr, uint64_t *value, int *signo, int *notify, int32_t *tid)
{
    uint32_t w = lx_arch_word;
    uint8_t b[24];
    if (!lx_get(b, addr, w + 12))
        return false;
    if (w == 8) {
        uint64_t v;
        memcpy(&v, b, 8);
        *value = lx_arch_big ? __builtin_bswap64(v) : v;
    } else {
        uint32_t v;
        memcpy(&v, b, 4);
        *value = lx_g32(v);
    }
    uint32_t f[3];
    memcpy(f, b + w, 12);
    *signo = (int)lx_g32(f[0]);
    *notify = (int)lx_g32(f[1]);
    *tid = (int32_t)lx_g32(f[2]);
    return true;
}

/** @brief Whether tid names a thread of this process. */
static bool own_thread(int32_t tid)
{
    bool found = false;
    lx_mutex_lock(&lx_big);
    for (lx_thread *x = lx.threads; x && !found; x = x->next)
        found = x->tid == tid;
    lx_mutex_unlock(&lx_big);
    return found;
}

static int64_t sys_timer_create(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t clock = (int32_t)a[0];
    int64_t ok = lx_time_timer_clock(clock);
    if (ok < 0)
        return ok;
    uint64_t value = 0;
    int signo = L_SIGALRM, notify = LX_SIGEV_SIGNAL;
    int32_t tid = 0;
    bool given = a[1] != 0;
    if (given && !get_sigevent(a[1], &value, &signo, &notify, &tid))
        return -L_EFAULT;
    int32_t req = -1;
    if (lx_timer_restore_ids()) {
        uint32_t want;
        if (!lx_get_u32(a[2], &want))
            return -L_EFAULT;
        if (want > 0x7fffffffu)
            return -L_EINVAL;
        req = (int32_t)want;
    }
    bool bad_event = false;
    if (given) {
        switch (notify) {
        case LX_SIGEV_SIGNAL | LX_SIGEV_THREAD_ID: bad_event = !own_thread(tid) || signo <= 0 || signo > L_NSIG; break;
        case LX_SIGEV_SIGNAL:
        case LX_SIGEV_THREAD: bad_event = signo <= 0 || signo > L_NSIG; break;
        case LX_SIGEV_NONE: break;
        default: bad_event = true;
        }
    }
    lx_mutex_lock(&g_lock);
    int32_t id = -1;
    if (req >= 0) {
        if (find(req)) {
            lx_mutex_unlock(&g_lock);
            return -L_EBUSY;
        }
        id = req;
    } else {
        for (uint32_t n = 0; n <= MAX_TIMERS && id < 0; n++, g_next = (g_next + 1) & 0x7fffffffu)
            if (!find((int32_t)g_next))
                id = (int32_t)g_next;
    }
    int32_t slot = -1;
    if (id >= 0 && (uint32_t)id < g_count && !g_timers[id].used)
        slot = id;
    for (uint32_t i = 0; i < g_count && slot < 0; i++)
        if (!g_timers[i].used)
            slot = (int32_t)i;
    if (id >= 0 && slot < 0 && g_count < MAX_TIMERS) {
        uint32_t cap = g_count ? g_count * 2 : 16;
        if (cap > MAX_TIMERS)
            cap = MAX_TIMERS;
        ptimer *grown = realloc(g_timers, cap * sizeof *grown);
        if (grown) {
            memset(grown + g_count, 0, (cap - g_count) * sizeof *grown);
            g_timers = grown;
            slot = (uint32_t)id >= g_count && (uint32_t)id < cap ? id : (int32_t)g_count;
            g_count = cap;
        }
    }
    if (id < 0 || slot < 0) {
        lx_mutex_unlock(&g_lock);
        return -L_EAGAIN;
    }
    g_next = ((uint32_t)id + 1) & 0x7fffffffu;
    if (bad_event) {
        lx_mutex_unlock(&g_lock);
        return -L_EINVAL;
    }
    ptimer *t = &g_timers[slot];
    memset(t, 0, sizeof *t);
    t->used = true;
    t->id = id;
    t->clock = clock;
    t->base = clock;
    t->notify = given ? notify : LX_SIGEV_SIGNAL;
    t->signo = signo;
    t->tid = tid;
    t->value = given ? value : (uint64_t)(uint32_t)id;
    lx_mutex_unlock(&g_lock);
    if (!lx_put_u32(a[2], (uint32_t)id)) {
        lx_mutex_lock(&g_lock);
        g_timers[slot].used = false;
        lx_mutex_unlock(&g_lock);
        return -L_EFAULT;
    }
    return 0;
}

/** @brief The timer's setting as struct itimerspec (interval then value) in nanoseconds; under g_lock. */
static void current(ptimer *t, int64_t out[2])
{
    out[0] = t->interval;
    out[1] = 0;
    bool none = t->notify == LX_SIGEV_NONE;
    if (!t->due_set || (!t->armed && !none))
        return;
    int64_t now;
    if (base_now(t->base, &now) < 0)
        return;
    int64_t left = t->due - now;
    if (left <= 0)
        out[1] = none ? 0 : 1;
    else
        out[1] = left;
}

static bool put_itimerspec(uint64_t addr, const int64_t v[2])
{
    uint32_t sz = lx_timespec_bytes();
    return lx_put_timespec(addr, v[0] / 1000000000, v[0] % 1000000000) && lx_put_timespec(addr + sz, v[1] / 1000000000, v[1] % 1000000000);
}

static int64_t sys_timer_settime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t id = (int32_t)a[0];
    uint32_t flags = (uint32_t)a[1];
    if (!a[2])
        return -L_EINVAL;
    l_timespec iv, val;
    uint32_t sz = lx_timespec_bytes();
    if (!lx_get_timespec(a[2], &iv) || !lx_get_timespec(a[2] + sz, &val))
        return -L_EFAULT;
    if (iv.sec < 0 || iv.nsec < 0 || iv.nsec >= 1000000000 || val.sec < 0 || val.nsec < 0 || val.nsec >= 1000000000)
        return -L_EINVAL;
    lx_mutex_lock(&g_lock);
    ptimer *t = find(id);
    if (!t) {
        lx_mutex_unlock(&g_lock);
        return -L_EINVAL;
    }
    int64_t old[2];
    current(t, old);
    int64_t value = val.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : val.sec * 1000000000ll + val.nsec;
    int64_t interval = iv.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : iv.sec * 1000000000ll + iv.nsec;
    bool absolute = (flags & L_TIMER_ABSTIME) != 0;
    t->armed = false;
    t->due_set = false;
    t->posted = false;
    t->overrun = 0;
    t->overrun_last = 0;
    t->interval = value ? interval : 0;
    int64_t r = 0;
    if (value) {
        t->base = (t->clock == L_CLOCK_REALTIME && !absolute) ? L_CLOCK_MONOTONIC : t->clock;
        int64_t now;
        r = base_now(t->base, &now);
        if (r == 0) {
            t->due = absolute ? value : (now > INT64_MAX - value ? INT64_MAX : now + value);
            t->armed = t->notify != LX_SIGEV_NONE;
            t->due_set = true;
        }
    }
    lx_mutex_unlock(&g_lock);
    lx_helper_kick();
    if (r < 0)
        return r;
    if (a[3] && !put_itimerspec(a[3], old))
        return -L_EFAULT;
    return 0;
}

static int64_t sys_timer_gettime(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_mutex_lock(&g_lock);
    ptimer *t = find((int32_t)a[0]);
    if (!t) {
        lx_mutex_unlock(&g_lock);
        return -L_EINVAL;
    }
    int64_t v[2];
    current(t, v);
    lx_mutex_unlock(&g_lock);
    return put_itimerspec(a[1], v) ? 0 : -L_EFAULT;
}

static int64_t sys_timer_getoverrun(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_mutex_lock(&g_lock);
    ptimer *t = find((int32_t)a[0]);
    int64_t r = -L_EINVAL;
    if (t) {
        settle(t);
        r = t->overrun_last > 0x7fffffff ? 0x7fffffff : t->overrun_last;
    }
    lx_mutex_unlock(&g_lock);
    return r;
}

static int64_t sys_timer_delete(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_mutex_lock(&g_lock);
    ptimer *t = find((int32_t)a[0]);
    if (t)
        memset(t, 0, sizeof *t);
    lx_mutex_unlock(&g_lock);
    return t ? 0 : -L_EINVAL;
}

lx_sys_fn *lx_ptimer_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_timer_create: return sys_timer_create;
    case NR_timer_settime: return sys_timer_settime;
    case NR_timer_gettime: return sys_timer_gettime;
    case NR_timer_getoverrun: return sys_timer_getoverrun;
    case NR_timer_delete: return sys_timer_delete;
    default: return NULL;
    }
    /// coverage:end
}
