#include "tlsprobe.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
static uint64_t log_[32];
static unsigned n, refuse;
static int dispatch(void *user, const char *name, tlsprobe_frame *f, uint64_t *out)
{
    assert(!strcmp(name, "events.dll!event") && n < 32);
    log_[n++] = f->args[0];
    *out = !(refuse && f->args[0] / 100 == 201);
    return 0;
}
static tlsprobe_instance *a;
static void *other(void *arg)
{
    uint64_t r;
    assert(!tlsprobe_call_tick(a, &r) && r == 43);
    assert(tlsprobe_call_finish(a, &r) == TLSPROBE_THREAD_EXIT && r == 17);
    /* The guest thread exited, not this host thread. No second detach. */
    assert(!tlsprobe_thread_detach(a));
    return arg;
}
static void expect(const uint64_t *want, unsigned count)
{
    for (unsigned i = 0; i < count || i < n; ++i)
        if (i >= count || i >= n || log_[i] != want[i]) {
            for (unsigned j = 0; j < n; ++j)
                printf("%lu ", (unsigned long)log_[j]);
            puts("<- event log mismatch");
            assert(0);
        }
    for (unsigned i = 0; i < n; ++i)
        printf("%lu\n", (unsigned long)log_[i]);
    n = 0;
}
int main(void)
{
    tlsprobe_config cfg = {.size = sizeof cfg, .version = TLSPROBE_ABI, .dispatch = dispatch};
    refuse = 1;
    assert(tlsprobe_open(&cfg, &a) == TLSPROBE_GUEST);
    expect((uint64_t[]){10141, 20142, 10043, 20044}, 4);
    refuse = 0;
    assert(!tlsprobe_open(&cfg, &a));
    expect((uint64_t[]){10141, 20142}, 2);
    uint64_t r;
    assert(!tlsprobe_call_tick(a, &r) && r == 43);
    pthread_t t;
    assert(!pthread_create(&t, NULL, other, NULL) && !pthread_join(t, NULL));
    expect((uint64_t[]){10241, 20242, 10345, 20346, 30044}, 5);
    assert(!tlsprobe_call_tick(a, &r) && r == 44);
    assert(!tlsprobe_close(a));
    expect((uint64_t[]){10045, 30044, 20046}, 3);
    puts("PE TLS: callbacks before entry, process/thread attach and detach, per-thread slots OK");
}
