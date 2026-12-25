#include "mac_priv.h"

#include <stdatomic.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
static SRWLOCK timer_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE timer_changed = CONDITION_VARIABLE_INIT;
static void lock(void) { AcquireSRWLockExclusive(&timer_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&timer_lock); }
static void notify(void) { WakeAllConditionVariable(&timer_changed); }
static void wait_for(uint64_t ns)
{
    DWORD ms = INFINITE;
    if (ns != UINT64_MAX) {
        uint64_t n = ns / 1000000 + (ns % 1000000 != 0);
        ms = n >= INFINITE ? INFINITE - 1 : (DWORD)n;
    }
    SleepConditionVariableSRW(&timer_changed, &timer_lock, ms, 0);
}
#else
#include <pthread.h>
#include <time.h>
static pthread_mutex_t timer_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t timer_changed = PTHREAD_COND_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&timer_lock); }
static void unlock(void) { pthread_mutex_unlock(&timer_lock); }
static void notify(void) { pthread_cond_broadcast(&timer_changed); }
static void wait_for(uint64_t ns)
{
    if (ns == UINT64_MAX) {
        pthread_cond_wait(&timer_changed, &timer_lock);
        return;
    }
    if (ns > 1000000000ull)
        ns = 1000000000ull;
#if defined(__APPLE__)
    struct timespec when = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
    pthread_cond_timedwait_relative_np(&timer_changed, &timer_lock, &when);
#else
    struct timespec when;
    clock_gettime(CLOCK_REALTIME, &when);
    uint64_t end_ns = (uint64_t)when.tv_nsec + ns;
    when.tv_sec += (time_t)(end_ns / 1000000000);
    when.tv_nsec = (long)(end_ns % 1000000000);
    pthread_cond_timedwait(&timer_changed, &timer_lock, &when);
#endif
}
#endif

static struct {
    uint64_t due, interval;
    rl_ctx *ctx;
    bool started;
} timer;
static atomic_bool expired;

static void timer_loop(void)
{
    lock();
    for (;;) {
        uint64_t now = rl_clock_ns();
        if (!timer.due || now < timer.due) {
            wait_for(timer.due ? timer.due - now : UINT64_MAX);
            continue;
        }
        if (!timer.interval) {
            timer.due = 0;
        } else {
            uint64_t remaining = timer.interval - (now - timer.due) % timer.interval;
            timer.due = now <= UINT64_MAX - remaining ? now + remaining : 0;
        }
        atomic_store_explicit(&expired, true, memory_order_release);
        if (timer.ctx)
            rl_preempt_request(timer.ctx);
        notify();
        mac_kevent_kick();
    }
}

#if defined(_WIN32)
static DWORD WINAPI timer_main(LPVOID arg)
{
    (void)arg;
    timer_loop();
    return 0;
}
static bool start_timer(void)
{
    HANDLE thread = CreateThread(NULL, 0, timer_main, NULL, 0, NULL);
    if (!thread)
        return false;
    CloseHandle(thread);
    return true;
}
#else
static void *timer_main(void *arg)
{
    (void)arg;
    timer_loop();
    return NULL;
}
static bool start_timer(void)
{
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return false;
    pthread_t thread;
    bool ok = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0 &&
              pthread_create(&thread, &attr, timer_main, NULL) == 0;
    pthread_attr_destroy(&attr);
    return ok;
}
#endif

void mac_timer_reset(rl_ctx *c)
{
    lock();
    timer.due = timer.interval = 0;
    timer.ctx = c;
    atomic_store_explicit(&expired, false, memory_order_release);
    notify();
    unlock();
}

static uint32_t g_kicks;

uint32_t mac_timer_kicks(void)
{
    lock();
    uint32_t n = g_kicks;
    unlock();
    return n;
}

void mac_timer_nap(uint64_t ns, uint32_t seen)
{
    lock();
    if (!atomic_load_explicit(&expired, memory_order_acquire) && g_kicks == seen)
        wait_for(ns);
    unlock();
}

void mac_timer_kick(void)
{
    lock();
    g_kicks++;
    notify();
    unlock();
}

bool mac_timer_take(void)
{
    return atomic_load_explicit(&expired, memory_order_acquire) &&
           atomic_exchange_explicit(&expired, false, memory_order_acq_rel);
}

void mac_timer_wait(void)
{
    lock();
    while (!atomic_load_explicit(&expired, memory_order_acquire))
        wait_for(UINT64_MAX);
    unlock();
}

static bool timeval_ns(const uint8_t *b, uint64_t *n)
{
    int64_t sec;
    int32_t usec;
    memcpy(&sec, b, sizeof sec);
    memcpy(&usec, b + 8, sizeof usec);
    if (sec < 0 || usec < 0 || usec >= 1000000 || (uint64_t)sec > (INT64_MAX - (uint64_t)usec * 1000) / 1000000000)
        return false;
    *n = (uint64_t)sec * 1000000000 + (uint64_t)usec * 1000;
    return true;
}

static void timeval_write(uint8_t *b, uint64_t value)
{
    uint64_t sec = value / 1000000000;
    uint32_t usec = (uint32_t)(value % 1000000000 / 1000);
    memcpy(b, &sec, sizeof sec);
    memcpy(b + 8, &usec, sizeof usec);
}

int mac_timer_call(rl_ctx *c, bool set, const uint64_t a[8])
{
    uint32_t which = (uint32_t)a[0];
    if (which > 2)
        return 22;
    if (which != 0)
        return 78;
    uint64_t from = set ? a[1] : 0, to = set ? a[2] : a[1];
    if ((!set && !to) || (from && !mac_signal_span(from, 32, RL_VM_R)) ||
        (to && !mac_signal_span(to, 32, RL_VM_W)))
        return 14;
    uint64_t interval = 0, value = 0;
    if (from) {
        uint8_t b[32];
        rl_vm_kernel_read(&mac.vm, b, from, sizeof b);
        if (!timeval_ns(b, &interval) || !timeval_ns(b + 16, &value))
            return 22;
    }
    lock();
    uint64_t now = rl_clock_ns();
    if (from && value && !timer.started) {
        timer.started = start_timer();
        if (!timer.started) {
            unlock();
            return 11;
        }
    }
    if (to) {
        uint8_t b[32] = { 0 };
        timeval_write(b, timer.interval);
        timeval_write(b + 16, timer.due > now ? timer.due - now : 0);
        rl_vm_kernel_write(&mac.vm, to, b, sizeof b);
    }
    if (from) {
        timer.ctx = c;
        timer.due = value ? now + value : 0;
        timer.interval = value ? interval : 0;
        notify();
    }
    unlock();
    return 0;
}
