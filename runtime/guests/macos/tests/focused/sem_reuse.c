#include "mac_priv.h"

#include <assert.h>
#include <pthread.h>

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static bool awakened, resume_waiter;
static uint32_t next_port, retired_port, wait_result;

uint32_t mac_new_port(void) { return ++next_port; }

int __real_pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);

int __wrap_pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    int rc = __real_pthread_cond_wait(cond, mutex);
    assert(pthread_mutex_unlock(mutex) == 0);
    assert(pthread_mutex_lock(&gate) == 0);
    awakened = true;
    assert(pthread_cond_signal(&ready) == 0);
    while (!resume_waiter)
        assert(__real_pthread_cond_wait(&ready, &gate) == 0);
    assert(pthread_mutex_unlock(&gate) == 0);
    assert(pthread_mutex_lock(mutex) == 0);
    return rc;
}

static void *wait_on_retired_port(void *arg)
{
    (void)arg;
    wait_result = mac_sem_wait(retired_port, -1);
    return NULL;
}

int main(void)
{
    retired_port = mac_sem_create(0);
    assert(retired_port != 0);
    uint32_t other[1024];
    size_t n = 0;
    while (n < sizeof other / sizeof *other && (other[n] = mac_sem_create(0)) != 0)
        n++;
    assert(n > 0 && n < sizeof other / sizeof *other);

    pthread_t worker;
    assert(pthread_create(&worker, NULL, wait_on_retired_port, NULL) == 0);
    while (mac_sem_waiters(retired_port) != 1)
        sched_yield();
    assert(mac_sem_destroy(retired_port) == 0);
    assert(pthread_mutex_lock(&gate) == 0);
    while (!awakened)
        assert(__real_pthread_cond_wait(&ready, &gate) == 0);
    assert(mac_sem_create(0) == 0);
    resume_waiter = true;
    assert(pthread_cond_signal(&ready) == 0);
    assert(pthread_mutex_unlock(&gate) == 0);
    assert(pthread_join(worker, NULL) == 0);
    assert(wait_result == 15);
    uint32_t replacement = mac_sem_create(0);
    assert(replacement != 0 && replacement != retired_port);
    assert(mac_sem_waiters(replacement) == 0);
    return 0;
}
