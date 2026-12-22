/**
 * @file allocation.c
 * @brief Linux allocation and start failures, isolated from the shared runner.
 * From runtime/:
 * cc -std=c11 -D_GNU_SOURCE -Icore -Icore/include -pthread core/render.c core/tests/render/allocation.c \
 *    -Wl,--wrap=malloc,--wrap=free,--wrap=pthread_create -o render-allocation && ./render-allocation
 */
#include "core.h"
#include <relift/render.h>

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint64_t rl_clock_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + now.tv_nsec;
}

enum { RING = 4 << 20, MAX_PAYLOAD = RING / 4 - 8 };
static unsigned requests, starts, applied;
static bool fail_ring, fail_start, fail_scratch;
static void *ring, *scratch;

void *__real_malloc(size_t);
void __real_free(void *);
int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

void *__wrap_malloc(size_t size)
{
    if (size == RING) {
        requests++;
        assert(!ring);
        ring = fail_ring ? NULL : __real_malloc(size);
        return ring;
    }
    if (size == MAX_PAYLOAD) {
        assert(!scratch);
        scratch = fail_scratch ? NULL : __real_malloc(size);
        return scratch;
    }
    return __real_malloc(size);
}

void __wrap_free(void *p)
{
    if (p == ring)
        ring = NULL;
    if (p == scratch)
        scratch = NULL;
    __real_free(p);
}

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    starts++;
    return fail_start ? EAGAIN : __real_pthread_create(thread, attr, fn, arg);
}

static void apply(void *user, uint32_t kind, const void *data, uint32_t len)
{
    (void)user;
    assert(kind == applied + 1);
    if (len) {
        const uint8_t *bytes = data;
        assert(len == MAX_PAYLOAD && bytes[0] == 42 && bytes[len - 1] == 42);
    }
    applied++;
}

static void check_sync(rl_render *r)
{
    assert(r && rl_render_is_sync(r));
    unsigned before = applied;
    void *buf = rl_render_begin(r, before + 1, MAX_PAYLOAD);
    assert(buf && buf == scratch);
    memset(buf, 42, MAX_PAYLOAD);
    rl_render_commit(r);
    rl_render_put(r, before + 2, NULL, 0);
    assert(applied == before + 2);
    rl_render_flush(r);
    rl_render_drain(r);
}

int main(void)
{
    rl_render_config cfg = {.apply = apply};
    assert(rl_render_max_record(0) == MAX_PAYLOAD);
    assert(setenv("RELIFT_RENDER", "sync", 1) == 0);
    rl_render *r = rl_render_create(&cfg);
    check_sync(r);
    fprintf(stderr, "sync: ring requests=%u bytes=%zu scratch=%u starts=%u applied=%u\n",
            requests, (size_t)requests * RING, MAX_PAYLOAD, starts, applied);
    assert(!requests && !starts);
    rl_render_free(r);
    assert(!ring && !scratch);

    assert(unsetenv("RELIFT_RENDER") == 0);
    cfg.sync = true;
    r = rl_render_create(&cfg);
    check_sync(r);
    assert(!requests && !starts);
    fail_ring = true;
    rl_render_set_sync(r, false);
    check_sync(r);
    assert(requests == 1 && !starts && !ring);
    fail_ring = false;
    fail_start = true;
    rl_render_set_sync(r, false);
    check_sync(r);
    assert(requests == 2 && starts == 1 && !ring);
    fail_start = false;
    rl_render_set_sync(r, false);
    assert(!rl_render_is_sync(r) && requests == 3 && starts == 2 && ring);
    unsigned next = applied + 1;
    rl_render_put(r, next, NULL, 0);
    rl_render_set_sync(r, true);
    assert(applied == next);
    check_sync(r);
    rl_render_set_sync(r, false);
    assert(!rl_render_is_sync(r) && requests == 3 && starts == 2);
    next = applied + 1;
    rl_render_put(r, next, NULL, 0);
    rl_render_drain(r);
    assert(applied == next);
    rl_render_put(r, next + 1, NULL, 0);
    rl_render_free(r);
    assert(applied == next + 1 && !ring && !scratch);

    /* A renderer requested as async still reports startup failure to its caller. */
    cfg.sync = false;
    fail_scratch = true;
    assert(!rl_render_create(&cfg) && !scratch && !ring);
    fail_scratch = false;
    fail_ring = true;
    assert(!rl_render_create(&cfg) && !scratch && !ring);
    fail_ring = false;
    fail_start = true;
    assert(!rl_render_create(&cfg) && !scratch && !ring);
    fail_start = false;
    r = rl_render_create(&cfg);
    assert(r && !rl_render_is_sync(r) && ring && scratch);
    rl_render_free(r);
    assert(!scratch && !ring);
    fprintf(stderr, "fallback, retry, drain, reuse, teardown and async creation passed\n");
    return 0;
}
