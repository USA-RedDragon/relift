/**
 * @file sem.c
 * @brief Mach semaphores as relift makes them: semaphore_create (task routine 3418) makes a new object with a send
 * right to its own kernel port in the task's name space (mach_space.c) and a count, and the semaphore traps signal and
 * wait on it, a wait blocking the calling host thread (every guest thread is one) until a signal or its timeout. A
 * name that no longer denotes a send right to the semaphore's port answers KERN_INVALID_NAME, as xnu's
 * port_name_to_semaphore does. Only the reply layout of semaphore_create comes from the Mac (mig.c).
 */
#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdbool.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
typedef SRWLOCK sem_lock;
typedef CONDITION_VARIABLE sem_cond;
#define SEM_LOCK_INIT SRWLOCK_INIT
static void lock(sem_lock *m) { AcquireSRWLockExclusive(m); }
static void unlock(sem_lock *m) { ReleaseSRWLockExclusive(m); }
static void cond_init(sem_cond *c) { InitializeConditionVariable(c); }
static void cond_signal(sem_cond *c) { WakeConditionVariable(c); }
static void cond_broadcast(sem_cond *c) { WakeAllConditionVariable(c); }
static bool cond_wait(sem_cond *c, sem_lock *m, int64_t timeout_ns)
{
    DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)((timeout_ns + 999999) / 1000000);
    return SleepConditionVariableSRW(c, m, ms, 0) != 0;
}
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t sem_lock;
typedef pthread_cond_t sem_cond;
#define SEM_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static void lock(sem_lock *m) { pthread_mutex_lock(m); }
static void unlock(sem_lock *m) { pthread_mutex_unlock(m); }
static void cond_init(sem_cond *c) { pthread_cond_init(c, NULL); }
static void cond_signal(sem_cond *c) { pthread_cond_signal(c); }
static void cond_broadcast(sem_cond *c) { pthread_cond_broadcast(c); }
static bool cond_wait(sem_cond *c, sem_lock *m, int64_t timeout_ns)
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

enum {
    KERN_SUCCESS = 0,
    KERN_INVALID_ARGUMENT = 4,
    KERN_RESOURCE_SHORTAGE = 6,
    KERN_INVALID_NAME = 15,
    KERN_OPERATION_TIMED_OUT = 49,
    SEMS = 1024,
};

typedef struct sem {
    uint32_t port;
    int32_t count;
    uint32_t waiters;
    bool initialized;
    sem_cond cond;
} sem;

static sem_lock g_lock = SEM_LOCK_INIT;
static sem g_sems[SEMS];

static sem *find(uint32_t port)
{
    uint64_t id = 0;
    if (!port || mac_ipc_kobject(port, &id) != MAC_KO_SEMAPHORE || id >= SEMS || !g_sems[id].port)
        return NULL;
    return &g_sems[id];
}

uint32_t mac_sem_create(int32_t value)
{
    if (value < 0)
        return 0;
    uint32_t port = 0;
    lock(&g_lock);
    for (int i = 0; i < SEMS; i++) {
        sem *s = &g_sems[i];
        if (s->port || s->waiters)
            continue;
        if (!s->initialized) {
            cond_init(&s->cond);
            s->initialized = true;
        }
        port = mac_ipc_kernel_send(MAC_KO_SEMAPHORE, (uint64_t)i);
        if (!port)
            break;
        s->port = port;
        s->count = value;
        break;
    }
    unlock(&g_lock);
    return port;
}

uint32_t mac_sem_destroy(uint32_t port)
{
    lock(&g_lock);
    sem *s = find(port);
    if (s) {
        mac_ipc_kernel_destroy(port);
        s->port = 0;
        cond_broadcast(&s->cond);
    }
    unlock(&g_lock);
    return s ? KERN_SUCCESS : KERN_INVALID_NAME;
}

uint32_t mac_sem_signal(uint32_t port, bool all)
{
    lock(&g_lock);
    sem *s = find(port);
    if (!s) {
        unlock(&g_lock);
        return KERN_INVALID_NAME;
    }
    if (all) {
        if (s->waiters) {
            s->count += (int32_t)s->waiters;
            cond_broadcast(&s->cond);
        }
    } else {
        s->count++;
        if (s->waiters)
            cond_signal(&s->cond);
    }
    unlock(&g_lock);
    return KERN_SUCCESS;
}

uint32_t mac_sem_wait(uint32_t port, int64_t timeout_ns)
{
    lock(&g_lock);
    sem *s = find(port);
    if (!s) {
        unlock(&g_lock);
        return KERN_INVALID_NAME;
    }
    uint32_t kr = KERN_SUCCESS;
    while (s->count <= 0) {
        if (timeout_ns == 0) {
            kr = KERN_OPERATION_TIMED_OUT;
            break;
        }
        s->waiters++;
        bool woke = cond_wait(&s->cond, &g_lock, timeout_ns);
        s->waiters--;
        if (s->port != port) {
            kr = KERN_INVALID_NAME;
            break;
        }
        if (!woke && s->count <= 0) {
            kr = KERN_OPERATION_TIMED_OUT;
            break;
        }
    }
    if (kr == KERN_SUCCESS)
        s->count--;
    unlock(&g_lock);
    return kr;
}

int32_t mac_sem_count(uint32_t port)
{
    lock(&g_lock);
    sem *s = find(port);
    int32_t n = s ? s->count : -1;
    unlock(&g_lock);
    return n;
}

int32_t mac_sem_waiters(uint32_t port)
{
    lock(&g_lock);
    sem *s = find(port);
    int32_t n = s ? (int32_t)s->waiters : -1;
    unlock(&g_lock);
    return n;
}