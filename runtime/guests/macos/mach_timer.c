/**
 * @file mach_timer.c
 * @brief Time on the Mac's terms: mach_absolute_time units (24 MHz ticks on arm64, nanoseconds for an x86_64
 * process), the mk_timer traps (91 to 95) as xnu's mk_timer.c answers them, mach_wait_until (90), the yield traps swtch
 * (60), swtch_pri (59) and thread_switch (61), and one host thread that fires every armed mk_timer and clock_alarm at
 * its deadline. A timer's port is an ordinary receive right the kernel holds a send right to (mach_space.c); its
 * expiry message is the Mac's (oracle timer1.c): 48 bytes, bits 0x1100, id 0, all zero after the header, at most one
 * queued at a time. mk_timer_cancel reports the deadline the kernel armed, which on the Mac carries the timer
 * coalescing slop of a normal user timer: half the time left, at most 10 ms, or the leeway asked for when larger, and
 * exactly the leeway for MK_TIMER_CRITICAL (oracle host2.c).
 */
#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
typedef SRWLOCK tm_lock;
#define TM_LOCK_INIT SRWLOCK_INIT
static CONDITION_VARIABLE g_cond = CONDITION_VARIABLE_INIT;
static void lock(tm_lock *m) { AcquireSRWLockExclusive(m); }
static void unlock(tm_lock *m) { ReleaseSRWLockExclusive(m); }
static void notify(void) { WakeAllConditionVariable(&g_cond); }
static void wait_ns(tm_lock *m, uint64_t ns)
{
    DWORD ms = INFINITE;
    if (ns != UINT64_MAX) {
        uint64_t n = ns / 1000000 + (ns % 1000000 != 0);
        ms = n >= INFINITE ? INFINITE - 1 : (DWORD)n;
    }
    SleepConditionVariableSRW(&g_cond, m, ms, 0);
}
static void sleep_ns(uint64_t ns)
{
    uint64_t ms = ns / 1000000 + (ns % 1000000 != 0);
    Sleep(ms >= INFINITE ? INFINITE - 1 : (DWORD)ms);
}
static void yield(void) { SwitchToThread(); }
static DWORD WINAPI timer_main(LPVOID arg);
static bool start_thread(void)
{
    HANDLE t = CreateThread(NULL, 0, timer_main, NULL, 0, NULL);
    if (!t)
        return false;
    CloseHandle(t);
    return true;
}
#else
#include <pthread.h>
#include <sched.h>
#include <time.h>
typedef pthread_mutex_t tm_lock;
#define TM_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static void lock(tm_lock *m) { pthread_mutex_lock(m); }
static void unlock(tm_lock *m) { pthread_mutex_unlock(m); }
static void notify(void) { pthread_cond_broadcast(&g_cond); }
static void wait_ns(tm_lock *m, uint64_t ns)
{
    if (ns == UINT64_MAX) {
        pthread_cond_wait(&g_cond, m);
        return;
    }
    if (ns > 1000000000ull)
        ns = 1000000000ull;
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    uint64_t end = (uint64_t)t.tv_nsec + ns;
    t.tv_sec += (time_t)(end / 1000000000);
    t.tv_nsec = (long)(end % 1000000000);
    pthread_cond_timedwait(&g_cond, m, &t);
}
static void sleep_ns(uint64_t ns)
{
    struct timespec t = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
    while (nanosleep(&t, &t) != 0)
        ;
}
static void yield(void) { sched_yield(); }
static void *timer_main(void *arg);
static bool start_thread(void)
{
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return false;
    pthread_t t;
    bool ok = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0 &&
              pthread_create(&t, &attr, timer_main, NULL) == 0;
    pthread_attr_destroy(&attr);
    return ok;
}
#endif

enum {
    KERN_SUCCESS = 0,
    KERN_INVALID_ARGUMENT = 4,
    KERN_FAILURE = 5,
    MK_TIMER_CRITICAL = 1,
    SWITCH_OPTION_NONE = 0,
    SWITCH_OPTION_DEPRESS = 1,
    SWITCH_OPTION_WAIT = 2,
    SWITCH_OPTION_DISPATCH_CONTENTION = 3,
    SWITCH_OPTION_OSLOCK_DEPRESS = 4,
    SWITCH_OPTION_OSLOCK_WAIT = 5,
    ALARMS = 64,
};

/** @brief An mk_timer: its serial (mach_space.c), whether it is armed, its deadline and what cancel reports. */
typedef struct tmr {
    uint64_t serial;
    bool armed;
    uint64_t due;
    uint64_t report;
} tmr;

/** @brief A clock_alarm waiting for its time: the reply right it holds and the alarm type it answers. */
typedef struct alarm {
    bool used;
    uint64_t due;
    mac_right r;
    uint32_t type;
} alarm;

static tm_lock g_lock = TM_LOCK_INIT;
static tm_lock g_deliver = TM_LOCK_INIT;
static tmr *g_t;
static uint32_t g_nt, g_capt;
static alarm g_a[ALARMS];
static bool g_started;

uint64_t mac_abs_now(void) { return mac_ticks(NULL); }

#if defined(RL_MAC_X64)
uint64_t mac_abs_to_ns(uint64_t abs) { return abs; }
uint64_t mac_ns_to_abs(uint64_t ns) { return ns; }
#else
uint64_t mac_abs_to_ns(uint64_t abs) { return rl_ticks_to_ns(abs); }
uint64_t mac_ns_to_abs(uint64_t ns) { return rl_ns_to_ticks(ns); }
#endif

void mac_sleep_until(uint64_t abs)
{
    for (;;) {
        uint64_t now = mac_abs_now();
        if (now >= abs)
            return;
        uint64_t left = mac_abs_to_ns(abs - now);
        sleep_ns(left ? left : 1);
    }
}

static tmr *find(uint64_t serial)
{
    for (uint32_t i = 0; i < g_nt; i++)
        if (g_t[i].serial == serial)
            return &g_t[i];
    return NULL;
}

static tmr *find_or_add(uint64_t serial)
{
    tmr *t = find(serial);
    if (t)
        return t;
    if (g_nt == g_capt) {
        uint32_t n = g_capt ? g_capt * 2 : 16;
        tmr *p = realloc(g_t, n * sizeof *p);
        if (!p)
            return NULL;
        g_t = p;
        g_capt = n;
    }
    t = &g_t[g_nt++];
    memset(t, 0, sizeof *t);
    t->serial = serial;
    return t;
}

/** @brief Takes everything due at now off the lists (into fire and al) and returns how long the next one is off,
 * UINT64_MAX for nothing armed. */
static uint64_t collect(uint64_t now, uint64_t *fire, uint32_t *nfire, uint32_t max, alarm *al, uint32_t *nal)
{
    uint64_t next = UINT64_MAX;
    *nfire = *nal = 0;
    for (uint32_t i = 0; i < g_nt; i++) {
        tmr *t = &g_t[i];
        if (!t->armed)
            continue;
        if (t->due <= now && *nfire < max) {
            t->armed = false;
            fire[(*nfire)++] = t->serial;
        } else {
            uint64_t d = t->due > now ? t->due - now : 0;
            if (d < next)
                next = d;
        }
    }
    for (uint32_t i = 0; i < ALARMS; i++) {
        alarm *a = &g_a[i];
        if (!a->used)
            continue;
        if (a->due <= now) {
            al[(*nal)++] = *a;
            a->used = false;
        } else if (a->due - now < next) {
            next = a->due - now;
        }
    }
    return next;
}

static void timer_loop(void)
{
    enum { BATCH = 64 };
    uint64_t fire[BATCH];
    alarm al[ALARMS];
    for (;;) {
        lock(&g_deliver);
        lock(&g_lock);
        uint32_t nf = 0, na = 0;
        uint64_t next = collect(mac_abs_now(), fire, &nf, BATCH, al, &na);
        if (!nf && !na) {
            unlock(&g_deliver);
            wait_ns(&g_lock, next == UINT64_MAX ? UINT64_MAX : mac_abs_to_ns(next) + 1);
            unlock(&g_lock);
            continue;
        }
        unlock(&g_lock);
        for (uint32_t i = 0; i < nf; i++)
            mac_ipc_timer_fire(fire[i]);
        for (uint32_t i = 0; i < na; i++)
            mac_clock_alarm_reply(al[i].r, KERN_SUCCESS, al[i].type);
        unlock(&g_deliver);
    }
}

#if defined(_WIN32)
static DWORD WINAPI timer_main(LPVOID arg)
{
    (void)arg;
    timer_loop();
    return 0;
}
#else
static void *timer_main(void *arg)
{
    (void)arg;
    timer_loop();
    return NULL;
}
#endif

/** @brief Starts the timer thread the first time something is armed (the lock held); false when it cannot run. */
static bool started_locked(void)
{
    if (!g_started)
        g_started = start_thread();
    return g_started;
}

void mac_timer_gone(uint64_t serial)
{
    lock(&g_lock);
    tmr *t = find(serial);
    if (t)
        *t = g_t[--g_nt];
    unlock(&g_lock);
}

void mac_timer_forget(void)
{
    lock(&g_deliver);
    lock(&g_lock);
    g_nt = 0;
    memset(g_a, 0, sizeof g_a);
    notify();
    unlock(&g_lock);
    unlock(&g_deliver);
}

bool mac_timer_alarm(uint64_t abs, mac_right r, uint32_t type)
{
    lock(&g_lock);
    bool ok = false;
    for (uint32_t i = 0; i < ALARMS && !ok; i++) {
        if (g_a[i].used)
            continue;
        if (!started_locked())
            break;
        g_a[i] = (alarm){ true, abs, r, type };
        ok = true;
        notify();
    }
    unlock(&g_lock);
    return ok;
}

/// coverage: macos/mach-traps 91
uint64_t mac_t_timer_create(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    uint64_t serial = 0;
    return mac_ipc_timer_create(&serial);
}

/// coverage: macos/mach-traps 92
uint64_t mac_t_timer_destroy(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint64_t serial = 0;
    int32_t kr = mac_ipc_timer_lookup((uint32_t)a[0], &serial);
    return kr ? (uint64_t)kr : (uint64_t)mac_ipc_destroy((uint32_t)a[0]);
}

/** @brief Arms the timer name for deadline (mach_absolute_time) with leeway and flags, as mk_timer_arm_trap_internal:
 * a deadline that has passed fires at once. */
static uint64_t arm(uint32_t name, uint64_t deadline, uint64_t leeway, uint64_t flags)
{
    uint64_t serial = 0;
    int32_t kr = mac_ipc_timer_lookup(name, &serial);
    if (kr)
        return (uint64_t)kr;
    uint64_t now = mac_abs_now();
    if (deadline <= now) {
        lock(&g_lock);
        tmr *t = find(serial);
        if (t)
            t->armed = false;
        unlock(&g_lock);
        mac_ipc_timer_fire(serial);
        return KERN_SUCCESS;
    }
    uint64_t slop = leeway;
    if (!(flags & MK_TIMER_CRITICAL)) {
        uint64_t coalesce = (deadline - now) / 2, cap = mac_ns_to_abs(10000000);
        if (coalesce > cap)
            coalesce = cap;
        if (coalesce > slop)
            slop = coalesce;
    }
    lock(&g_lock);
    tmr *t = started_locked() ? find_or_add(serial) : NULL;
    if (t) {
        t->armed = true;
        t->due = deadline;
        t->report = deadline + slop;
        notify();
    }
    unlock(&g_lock);
    return t ? KERN_SUCCESS : (uint64_t)KERN_FAILURE;
}

/// coverage: macos/mach-traps 93
uint64_t mac_t_timer_arm(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return arm((uint32_t)a[0], a[1], 0, 0);
}

/// coverage: macos/mach-traps 95
uint64_t mac_t_timer_arm_leeway(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    return arm((uint32_t)a[0], a[2], a[3], a[1]);
}

/// coverage: macos/mach-traps 94
uint64_t mac_t_timer_cancel(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint64_t serial = 0, armed = 0;
    int32_t kr = mac_ipc_timer_lookup((uint32_t)a[0], &serial);
    if (kr)
        return (uint64_t)kr;
    lock(&g_lock);
    tmr *t = find(serial);
    if (t && t->armed) {
        armed = t->report;
        t->armed = false;
    }
    unlock(&g_lock);
    if (a[1] && !mac_copyout(a[1], &armed, sizeof armed))
        return KERN_FAILURE;
    return KERN_SUCCESS;
}

/**
 * @brief swtch_pri and swtch: the calling thread yields its CPU. The result is the scheduler's thread_should_yield
 * after the yield; the Mac answers an arm64 process TRUE and an x86_64 one FALSE (oracle timer1.c), and so does relift.
 */
#if defined(RL_MAC_X64)
#define SWTCH_RESULT 0u
#else
#define SWTCH_RESULT 1u
#endif

/// coverage: macos/mach-traps 59
uint64_t mac_t_swtch_pri(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    yield();
    return SWTCH_RESULT;
}

/// coverage: macos/mach-traps 60
uint64_t mac_t_swtch(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    (void)a;
    yield();
    return SWTCH_RESULT;
}

/**
 * @brief thread_switch(thread, option, time): a bad option is KERN_INVALID_ARGUMENT before anything else; the wait
 * options sleep the host thread for time milliseconds (microseconds for SWITCH_OPTION_DISPATCH_CONTENTION), the others
 * yield. A handoff to the named thread is a yield too, and a name that is no thread is ignored, as on the Mac.
 */
/// coverage: macos/mach-traps 61
uint64_t mac_t_thread_switch(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint32_t option = (uint32_t)a[1], time = (uint32_t)a[2];
    switch (option) {
    case SWITCH_OPTION_WAIT:
    case SWITCH_OPTION_OSLOCK_WAIT:
        sleep_ns((uint64_t)time * 1000000);
        return KERN_SUCCESS;
    case SWITCH_OPTION_DISPATCH_CONTENTION:
        sleep_ns((uint64_t)time * 1000);
        return KERN_SUCCESS;
    case SWITCH_OPTION_NONE:
    case SWITCH_OPTION_DEPRESS:
    case SWITCH_OPTION_OSLOCK_DEPRESS:
        yield();
        return KERN_SUCCESS;
    default:
        return KERN_INVALID_ARGUMENT;
    }
}

/**
 * @brief mach_wait_until(deadline): sleeps until mach_absolute_time reaches deadline and answers KERN_SUCCESS. A
 * deadline of 0 sets no timeout on the Mac, so the thread sleeps until a signal ends the wait with KERN_ABORTED; relift
 * does not end a trap's sleep for a signal yet, so that thread sleeps for good.
 */
/// coverage: macos/mach-traps 90
uint64_t mac_t_wait_until(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    if (a[0] == 0)
        for (;;)
            sleep_ns(1000000000ull);
    mac_sleep_until(a[0]);
    return KERN_SUCCESS;
}
