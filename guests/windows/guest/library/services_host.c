#include "svcprobe.h"
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static svcprobe_instance *a;
static int dispatch(void *user, const char *name, svcprobe_frame *f, uint64_t *out)
{
    assert(!strcmp(name, "peer.dll!lock_peer"));
    *out = f->args[0];
    return 0;
}
static void *worker(void *arg)
{
    uint64_t r;
    int rc;
    for (int i = 0; i < 200; ++i) {
        while ((rc = svcprobe_call_locks(a, 1, &r)) == SVCPROBE_BUSY)
            sched_yield();
        assert(!rc);
    }
    while ((rc = svcprobe_call_state(a, 7, &r)) == SVCPROBE_BUSY)
        sched_yield();
    assert(!rc && r == 7008);
    while ((rc = svcprobe_thread_detach(a)) == SVCPROBE_BUSY)
        sched_yield();
    assert(!rc);
    return arg;
}
int main(void)
{
    svcprobe_config cfg = {.size = sizeof cfg, .version = SVCPROBE_ABI, .dispatch = dispatch};
    assert(!svcprobe_open(&cfg, &a));
    uint64_t r;
    assert(!svcprobe_call_raise_test(a, 0, &r) && r == 42);
    assert(svcprobe_call_raise_test(a, 1, &r) == SVCPROBE_GUEST);
    assert(!svcprobe_call_raise_test(a, 2, &r) && r == 73);
    assert(!svcprobe_call_exception_state(a, 0, &r) && r == 1);
    assert(!svcprobe_call_condition(a, 0, &r) && r == 1);
    assert(svcprobe_call_condition(a, 1, &r) == SVCPROBE_BUSY);
    assert(svcprobe_call_exception_state(a, 1, &r) == SVCPROBE_GUEST);
    assert(!svcprobe_call_casts(a, &r) && r == 1);
    assert(!svcprobe_call_tasks(a, &r) && r == 100);
    assert(!svcprobe_call_streams(a, &r) && r == 100);
    assert(!svcprobe_call_counters(a, &r) && r == 123000);
    for (uint64_t n = 1; n < 70000; n = n * 3 + 1) {
        assert(!svcprobe_call_heap(a, n, &r));
        if (r < 100)
            printf("heap(%lu) = %lu\n", (unsigned long)n, (unsigned long)r);
        assert(r >= 100);
    }
    assert(!svcprobe_call_strings(a, 41, &r) && r == 42);
    assert(!svcprobe_call_state(a, 5, &r) && r == 5006);
    pthread_t t[4];
    for (int i = 0; i < 4; ++i)
        assert(!pthread_create(&t[i], NULL, worker, NULL));
    for (int i = 0; i < 4; ++i)
        assert(!pthread_join(t[i], NULL));
    assert(!svcprobe_call_state(a, 0, &r) && r == 5006);
    assert(!svcprobe_call_locks(a, 0, &r) && r == 800);
    assert(!svcprobe_call_module(a, 9, &r) && r == 10);
    assert(!svcprobe_call_math(a, 9, &r) && r == 100);
    assert(!svcprobe_call_strops(a, 0, &r) && r == 100);
    setenv("RELIFT_PROBE_VAR", "abc", 1);
    unsetenv("RELIFT_PROBE_MISSING");
    assert(!svcprobe_call_mutexes(a, 0, &r) && r == 100);
    assert(svcprobe_call_mutexes(a, 1, &r) == SVCPROBE_GUEST);
    assert(svcprobe_call_mutexes(a, 2, &r) == SVCPROBE_GUEST);
    assert(!svcprobe_call_secure(a, 0, &r) && r == 100);
    assert(svcprobe_call_secure(a, 1, &r) == SVCPROBE_GUEST);
    assert(svcprobe_call_secure(a, 2, &r) == SVCPROBE_GUEST);
    assert(!svcprobe_call_typeinfo(a, &r) && r == 100);
    assert(!svcprobe_call_system(a, 0, &r) && r == 100);
    assert(!svcprobe_call_self(a, 0, &r) && r == 100);
    assert(!svcprobe_call_paths(a, 0, &r) && r == 100);
    assert(svcprobe_call_system(a, 1, &r) == SVCPROBE_BUSY);
    assert(svcprobe_call_strops(a, 0x7fff0000, &r) == SVCPROBE_MEMORY);
    assert(svcprobe_call_fail(a, &r) == SVCPROBE_GUEST);
    assert(!svcprobe_call_finish(a, &r) && r == 21);
    assert(!svcprobe_close(a));
    puts("services: CRT heap, strings, init/exit tables, locks across 4 threads, last error/errno per thread, module lookup, math, UTF-8, CPUID, rep string ops, STL mutexes, getenv_s/wcscpy_s, type_info list, system modules, module self-lookup, paths/env/registry OK");
}