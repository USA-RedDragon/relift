/**
 * @file bsync.h
 * @brief A host lock and condition variable for the macOS layer's blocking calls (ulock, psynch): POSIX threads on
 * POSIX hosts, SRW locks and condition variables on Windows. A wait takes a relative timeout in nanoseconds, negative
 * for none, and says whether it was woken before the timeout.
 */
#ifndef RL_MAC_BSYNC_H
#define RL_MAC_BSYNC_H

#include <stdbool.h>
#include <stdint.h>

#if defined(_WIN32)
#include <windows.h>
typedef SRWLOCK mac_lock;
typedef CONDITION_VARIABLE mac_cond;
#define MAC_LOCK_INIT SRWLOCK_INIT
static inline void mac_lock_take(mac_lock *m) { AcquireSRWLockExclusive(m); }
static inline void mac_lock_drop(mac_lock *m) { ReleaseSRWLockExclusive(m); }
static inline void mac_cond_init(mac_cond *c) { InitializeConditionVariable(c); }
static inline void mac_cond_fini(mac_cond *c) { (void)c; }
static inline void mac_cond_wake(mac_cond *c) { WakeAllConditionVariable(c); }
static inline bool mac_cond_wait(mac_cond *c, mac_lock *m, int64_t timeout_ns)
{
    DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)((timeout_ns + 999999) / 1000000);
    return SleepConditionVariableSRW(c, m, ms, 0) != 0;
}
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t mac_lock;
typedef pthread_cond_t mac_cond;
#define MAC_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static inline void mac_lock_take(mac_lock *m) { pthread_mutex_lock(m); }
static inline void mac_lock_drop(mac_lock *m) { pthread_mutex_unlock(m); }
static inline void mac_cond_init(mac_cond *c) { pthread_cond_init(c, NULL); }
static inline void mac_cond_fini(mac_cond *c) { pthread_cond_destroy(c); }
static inline void mac_cond_wake(mac_cond *c) { pthread_cond_broadcast(c); }
static inline bool mac_cond_wait(mac_cond *c, mac_lock *m, int64_t timeout_ns)
{
    if (timeout_ns < 0)
        return pthread_cond_wait(c, m) == 0;
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    int64_t ns = (int64_t)t.tv_nsec + timeout_ns % 1000000000;
    t.tv_sec += (time_t)(timeout_ns / 1000000000 + ns / 1000000000);
    t.tv_nsec = (long)(ns % 1000000000);
    return pthread_cond_timedwait(c, m, &t) != ETIMEDOUT;
}
#endif

#endif
