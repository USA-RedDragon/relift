#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <windows.h>

static unsigned coarse_waits;
static int count_coarse_wait(pthread_cond_t *cv, pthread_mutex_t *lock, const struct timespec *deadline)
{
    coarse_waits++;
    return pthread_cond_timedwait(cv, lock, deadline);
}

#define pthread_cond_timedwait count_coarse_wait
#include "../../kobj.c"
#undef pthread_cond_timedwait

uint64_t rl_clock_ns(void)
{
    struct timespec ts;
    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (uint64_t)ts.tv_sec * 1000000000 + (uint64_t)ts.tv_nsec;
}

void hos_fs_set_deadline(hos_thread *t, int64_t ns)
{
    (void)t;
    (void)ns;
    abort();
}

hos_thread *hos_current(void) { abort(); }
hos_thread *hos_thread_get(uint32_t h) { (void)h; abort(); }
void hos_sched_ready(hos_thread *t) { (void)t; abort(); }
void hos_sched_unready(hos_thread *t) { (void)t; abort(); }
void hos_sched_run(hos_thread *t) { (void)t; abort(); }
rl_vm_block rl_vm_query(const rl_vm *vm, uint64_t addr) { (void)vm; (void)addr; abort(); }
void rl_dirty_mark_vm(const rl_vm *vm, uint64_t addr, uint64_t size) { (void)vm; (void)addr; (void)size; abort(); }

static void *signal_waiter(void *arg)
{
    hos_thread *t = arg;
    hos_lock();
    t->woken = true;
    hos_signal(t);
    hos_unlock();
    return NULL;
}

static uint64_t thread_cpu_100ns(void)
{
    FILETIME created, exited, kernel, user;
    assert(GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user));
    uint64_t k = ((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
    uint64_t u = ((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime;
    return k + u;
}

int main(void)
{
    hos_thread waiter = {0};
    pthread_condattr_t attr;
    assert(pthread_mutex_init(&hos.lock, NULL) == 0);
    assert(pthread_condattr_init(&attr) == 0);
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    assert(pthread_cond_init(&waiter.cv, &attr) == 0);
    assert(pthread_condattr_destroy(&attr) == 0);
    hos_kobj_init(&waiter.obj, 0, NULL);
    waiter.timed_wake = rl_timed_wake_new();
    assert(waiter.timed_wake);

    hos_lock();
    uint64_t before = rl_clock_ns();
    for (unsigned i = 0; i < 96; i++)
        assert(!wait_woken(&waiter, 20000));
    uint64_t elapsed = rl_clock_ns() - before;
    fprintf(stderr, "96 timed waits: %llu ns\n", (unsigned long long)elapsed);
    assert(elapsed >= 96 * 20000);
    assert(elapsed < 50000000);
    fprintf(stderr, "coarse timed waits: %u\n", coarse_waits);
    assert(coarse_waits == 0);

    uint64_t cpu = thread_cpu_100ns();
    assert(!wait_woken(&waiter, 150000000));
    cpu = thread_cpu_100ns() - cpu;
    fprintf(stderr, "150 ms wait thread CPU: %llu 100ns units\n", (unsigned long long)cpu);
    assert(cpu < 600000);

    pthread_t signaller;
    assert(pthread_create(&signaller, NULL, signal_waiter, &waiter) == 0);
    before = rl_clock_ns();
    assert(wait_woken(&waiter, 5000000000ll));
    assert(rl_clock_ns() - before < 1000000000ll);
    waiter.woken = false;
    assert(!wait_woken(&waiter, 20000));
    hos_unlock();
    assert(pthread_join(signaller, NULL) == 0);
    rl_timed_wake_free(waiter.timed_wake);
    assert(pthread_cond_destroy(&waiter.cv) == 0);
    assert(pthread_mutex_destroy(&hos.lock) == 0);
    return 0;
}
