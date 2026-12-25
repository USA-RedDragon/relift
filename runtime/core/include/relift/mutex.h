/**
 * @file mutex.h
 * @brief A mutex and a condition variable over the host's primitives, for any layer that blocks host threads: POSIX
 * threads where the host has them (WASI included: wasi-libc's single-threaded build provides them, and a timed wait
 * times out), Win32 slim reader/writer locks and condition variables on Windows, where the core links no pthread.
 *
 * Both have static initialisers (RL_MUTEX_INIT, RL_COND_INIT) and need no destruction when made that way; rl_mutex_init
 * and rl_cond_init set up one in memory that cannot use an initialiser. A wait takes a relative timeout in nanoseconds
 * (negative: no timeout) and returns false when it timed out. Like every condition variable, a wait may also return
 * true with no signal (a spurious wakeup), so callers wait in a loop on their own condition.
 */
#ifndef RELIFT_MUTEX_H
#define RELIFT_MUTEX_H

#include <stdbool.h>
#include <stdint.h>

#if defined(_WIN32)
#include <windows.h>

/** @brief A mutex (not recursive). */
typedef struct rl_mutex {
    SRWLOCK m;
} rl_mutex;
/** @brief A condition variable. */
typedef struct rl_cond {
    CONDITION_VARIABLE c;
} rl_cond;
#define RL_MUTEX_INIT {SRWLOCK_INIT}
#define RL_COND_INIT {CONDITION_VARIABLE_INIT}
static inline void rl_mutex_init(rl_mutex *m) { InitializeSRWLock(&m->m); }
static inline void rl_mutex_destroy(rl_mutex *m) { (void)m; }
static inline void rl_mutex_lock(rl_mutex *m) { AcquireSRWLockExclusive(&m->m); }
static inline bool rl_mutex_trylock(rl_mutex *m) { return TryAcquireSRWLockExclusive(&m->m) != 0; }
static inline void rl_mutex_unlock(rl_mutex *m) { ReleaseSRWLockExclusive(&m->m); }
static inline void rl_cond_init(rl_cond *c) { InitializeConditionVariable(&c->c); }
static inline void rl_cond_destroy(rl_cond *c) { (void)c; }
static inline void rl_cond_signal(rl_cond *c) { WakeConditionVariable(&c->c); }
static inline void rl_cond_broadcast(rl_cond *c) { WakeAllConditionVariable(&c->c); }
/** @brief Waits on c with m held, at most timeout_ns (negative: for ever); false when the wait timed out. */
static inline bool rl_cond_wait(rl_cond *c, rl_mutex *m, int64_t timeout_ns)
{
    DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)((timeout_ns + 999999) / 1000000);
    return SleepConditionVariableSRW(&c->c, &m->m, ms, 0) != 0;
}
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>

/** @brief A mutex (not recursive). */
typedef struct rl_mutex {
    pthread_mutex_t m;
} rl_mutex;
/** @brief A condition variable. */
typedef struct rl_cond {
    pthread_cond_t c;
} rl_cond;
#define RL_MUTEX_INIT {PTHREAD_MUTEX_INITIALIZER}
#define RL_COND_INIT {PTHREAD_COND_INITIALIZER}
static inline void rl_mutex_init(rl_mutex *m) { pthread_mutex_init(&m->m, NULL); }
static inline void rl_mutex_destroy(rl_mutex *m) { pthread_mutex_destroy(&m->m); }
static inline void rl_mutex_lock(rl_mutex *m) { pthread_mutex_lock(&m->m); }
static inline bool rl_mutex_trylock(rl_mutex *m) { return pthread_mutex_trylock(&m->m) == 0; }
static inline void rl_mutex_unlock(rl_mutex *m) { pthread_mutex_unlock(&m->m); }
static inline void rl_cond_init(rl_cond *c) { pthread_cond_init(&c->c, NULL); }
static inline void rl_cond_destroy(rl_cond *c) { pthread_cond_destroy(&c->c); }
static inline void rl_cond_signal(rl_cond *c) { pthread_cond_signal(&c->c); }
static inline void rl_cond_broadcast(rl_cond *c) { pthread_cond_broadcast(&c->c); }
/** @brief Waits on c with m held, at most timeout_ns (negative: for ever); false when the wait timed out. */
static inline bool rl_cond_wait(rl_cond *c, rl_mutex *m, int64_t timeout_ns)
{
    if (timeout_ns < 0)
        return pthread_cond_wait(&c->c, &m->m) == 0;
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    int64_t ns = (int64_t)t.tv_nsec + timeout_ns % 1000000000;
    t.tv_sec += (time_t)(timeout_ns / 1000000000 + ns / 1000000000);
    t.tv_nsec = (long)(ns % 1000000000);
    return pthread_cond_timedwait(&c->c, &m->m, &t) != ETIMEDOUT;
}
#endif

#endif
