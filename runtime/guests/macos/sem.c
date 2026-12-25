/**
 * @file sem.c
 * @brief Mach semaphores as relift makes them: semaphore_create (task routine 3418) makes a new object with a send
 * right to its own kernel port in the task's name space (mach_space.c) and a count, and the semaphore traps signal and
 * wait on it, a wait blocking the calling host thread (every guest thread is one) until a signal or its timeout. A
 * name that no longer denotes a send right to the semaphore's port answers KERN_INVALID_NAME, as xnu's
 * port_name_to_semaphore does. Only the reply layout of semaphore_create comes from the Mac (mig.c).
 */
#include "mig_req.h"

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
    KERN_NOT_WAITING = 48,
    KERN_OPERATION_TIMED_OUT = 49,
    SEMS = 1024,
};

/** @brief A thread waiting on a semaphore: its thread table index, and whether semaphore_signal_thread woke it. */
typedef struct waiter {
    struct waiter *next;
    uint64_t kid;
    bool handed;
} waiter;

typedef struct sem {
    uint32_t port;
    int32_t count;
    uint32_t waiters;
    bool initialized;
    sem_cond cond;
    waiter *list;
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
    uint64_t kid = mac_thread_self_kid();
    lock(&g_lock);
    sem *s = find(port);
    if (!s) {
        unlock(&g_lock);
        return KERN_INVALID_NAME;
    }
    uint32_t kr = KERN_SUCCESS;
    waiter me = { s->list, kid, false };
    if (s->count <= 0 && timeout_ns != 0)
        s->list = &me;
    while (s->count <= 0 && !me.handed) {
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
        if (!woke && s->count <= 0 && !me.handed) {
            kr = KERN_OPERATION_TIMED_OUT;
            break;
        }
    }
    for (waiter **at = &s->list; *at; at = &(*at)->next)
        if (*at == &me) {
            *at = me.next;
            break;
        }
    if (kr == KERN_SUCCESS && !me.handed)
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
/**
 * @brief semaphore_signal_thread_trap(semaphore, thread): the thread name must be a thread port (KERN_INVALID_ARGUMENT)
 * or null, then the semaphore's (KERN_INVALID_NAME). A named thread waiting on the semaphore is woken alone, without
 * the count changing; with no thread named, one waiter is woken. Nobody to wake is KERN_NOT_WAITING, and the signal is
 * not kept, as xnu's semaphore_signal_internal does without SEMAPHORE_SIGNAL_PREPOST.
 */
/// coverage: macos/mach-traps 35
uint64_t mac_t_sem_signal_thread(rl_ctx *c, const uint64_t a[8])
{
    (void)c;
    uint32_t name = (uint32_t)a[1];
    uint64_t kid = 0;
    if (name && mac_ipc_kobject(name, &kid) != MAC_KO_THREAD)
        return KERN_INVALID_ARGUMENT;
    lock(&g_lock);
    sem *s = find((uint32_t)a[0]);
    uint32_t kr = s ? KERN_NOT_WAITING : KERN_INVALID_NAME;
    if (s && name) {
        for (waiter *w = s->list; w; w = w->next)
            if (w->kid == kid && !w->handed) {
                w->handed = true;
                cond_broadcast(&s->cond);
                kr = KERN_SUCCESS;
                break;
            }
    } else if (s && (int64_t)s->waiters > (int64_t)s->count) {
        s->count++;
        cond_signal(&s->cond);
        kr = KERN_SUCCESS;
    }
    unlock(&g_lock);
    return kr;
}

/** @brief The semaphore routines of semaphore.defs (617200 to 617206): the Mac's kernel serves none of them, to a
 * semaphore port or any other (libSystem calls the traps), so each is MIG_BAD_ID and its rights are destroyed. */
uint32_t mac_mig_semaphore(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t *mr)
{
    req q;
    if ((*mr = req_begin(&q, buf, len, local, id, rcv)) != 0)
        return 0;
    return fail(&q, MIG_BAD_ID);
}
