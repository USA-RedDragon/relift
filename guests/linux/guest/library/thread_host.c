#include "probe.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>

static probe_instance *lib;
static unsigned calls, refuse;
static uint64_t events[16];
static pthread_barrier_t ready;

static int event(void *user, uint64_t n, uint64_t *result)
{
    assert(user == &calls && calls < 16);
    events[calls++] = n;
    *result = n;
    return n == refuse;
}

static void *thread(void *unused)
{
    uint64_t r;
    assert(!probe_call_step(lib, 6, &r) && r == 23);
    pthread_barrier_wait(&ready);
    pthread_barrier_wait(&ready);
    assert(!probe_call_step(lib, 1, &r) && r == 24);
    assert(!probe_thread_detach(lib));
    assert(!probe_call_step(lib, 0, &r) && r == 17);
    assert(!probe_thread_detach(lib));
    return NULL;
}

int main(void)
{
    probe_config cfg = {sizeof cfg, PROBE_ABI, &calls, event};
    refuse = 18;
    assert(probe_open(&cfg, &lib) == PROBE_IMPORT && !lib);
    assert(calls == 1 && events[0] == 18);
    refuse = 50;
    assert(!probe_open(&cfg, &lib) && calls == 2 && events[1] == 18);
    uint64_t r = 0;
    assert(probe_call_fail(lib, 50, &r) == PROBE_IMPORT && r == 0);
    assert(!probe_call_step(lib, 2, &r) && r == 20);
    pthread_t tid;
    assert(!pthread_barrier_init(&ready, NULL, 2));
    assert(!pthread_create(&tid, NULL, thread, NULL));
    pthread_barrier_wait(&ready);
    assert(!probe_call_step(lib, 1, &r) && r == 21);
    assert(probe_close(lib) == PROBE_BUSY);
    pthread_barrier_wait(&ready);
    assert(!pthread_join(tid, NULL));
    assert(!pthread_barrier_destroy(&ready));
    probe_instance *stale = lib;
    assert(!probe_close(lib) && calls == 4 && events[3] == 99);
    assert(!probe_open(&cfg, &lib));
    assert(probe_call_step(stale, 1, &r) == PROBE_ARGUMENT);
    assert(!probe_call_step(lib, 0, &r) && r == 18);
    assert(!probe_close(lib));
    puts("TLS: failed init rollback, independent templates and zero tails, detach, stale handle, reopen OK");
}
