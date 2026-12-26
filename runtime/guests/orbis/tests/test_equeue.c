#include "equeue.h"
#include "orbis.h"
#include "relift/mutex.h"
#include "runner.h"

#include <pthread.h>
#include <string.h>

enum { EQ_BASE = 0x410000, EQ_HANDLE = EQ_BASE, EQ_NAME = EQ_BASE + 16, EQ_EVENTS = EQ_BASE + 64,
       EQ_COUNT = EQ_BASE + 256, EQ_TIMEOUT = EQ_BASE + 264 };

static uint64_t eq_call(const char *name, rl_orbis_call *call)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (strcmp(rl_orbis_hle_table[i].name, name) == 0)
            return rl_orbis_hle_find(rl_orbis_hle_table[i].nid)->fn(call);
    return UINT64_MAX;
}

static void eq_setup(void)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(EQ_BASE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(EQ_NAME, "synthetic", sizeof "synthetic"));
}

#define EQ_CALL(name, ...) eq_call("sceKernel" #name, &(rl_orbis_call){ .mem = rl_orbis_mem(), .a = { __VA_ARGS__ } })
#define EQ_ERR(e) (UINT32_C(0x80020000) | RL_ORBIS_##e)

TEST(orbis_equeue_lifecycle_and_poll)
{
    eq_setup();
    CHECK_EQ(EQ_CALL(CreateEqueue, EQ_HANDLE, EQ_NAME), 0);
    uint64_t first = 0, second = 0;
    CHECK(rl_orbis_read(EQ_HANDLE, &first, sizeof first));
    CHECK(first != 0);

    uint32_t value = 99, timeout = 0;
    CHECK(rl_orbis_write(EQ_COUNT, &value, sizeof value));
    CHECK(rl_orbis_write(EQ_TIMEOUT, &timeout, sizeof timeout));
    CHECK_EQ(EQ_CALL(WaitEqueue, first, EQ_EVENTS, 1, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(ETIMEDOUT));
    CHECK(rl_orbis_read(EQ_COUNT, &value, sizeof value));
    CHECK_EQ(value, 0);
    CHECK_EQ(EQ_CALL(WaitEqueue, first, EQ_EVENTS, 0, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(EINVAL));
    CHECK_EQ(EQ_CALL(WaitEqueue, first, 1, 1, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(EFAULT));
    CHECK_EQ(EQ_CALL(WaitEqueue, first, EQ_EVENTS, 1, 1, EQ_TIMEOUT), EQ_ERR(EFAULT));
    CHECK_EQ(EQ_CALL(WaitEqueue, first, EQ_EVENTS, 1, EQ_COUNT, 1), EQ_ERR(EFAULT));
    CHECK_EQ(EQ_CALL(DeleteEqueue, first), 0);
    CHECK_EQ(EQ_CALL(DeleteEqueue, first), EQ_ERR(EBADF));
    CHECK_EQ(EQ_CALL(CreateEqueue, 1, EQ_NAME), EQ_ERR(EFAULT));
    CHECK_EQ(EQ_CALL(CreateEqueue, EQ_HANDLE, 1), EQ_ERR(EFAULT));
    CHECK_EQ(EQ_CALL(CreateEqueue, EQ_HANDLE, EQ_NAME), 0);
    CHECK(rl_orbis_read(EQ_HANDLE, &second, sizeof second));
    CHECK(second != first);
    CHECK_EQ(EQ_CALL(WaitEqueue, first, EQ_EVENTS, 1, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(EBADF));
    CHECK_EQ(EQ_CALL(DeleteEqueue, second), 0);
}

static uint64_t eq_create(void)
{
    uint64_t handle = 0;
    if (!T_CHECK_SETUP(EQ_CALL(CreateEqueue, EQ_HANDLE, EQ_NAME) == 0))
        return 0;
    return T_CHECK_SETUP(rl_orbis_read(EQ_HANDLE, &handle, sizeof handle)) ? handle : 0;
}

static int32_t eq_count(void)
{
    int32_t count = -1;
    (void)T_CHECK_SETUP(rl_orbis_read(EQ_COUNT, &count, sizeof count));
    return count;
}

static void eq_set_timeout(uint32_t usecs)
{
    CHECK(rl_orbis_write(EQ_TIMEOUT, &usecs, sizeof usecs));
}

TEST(orbis_equeue_producer_coalesces_and_preserves_queue_order)
{
    static const uint8_t expected[64] = {
        0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xf3, 0xff, 0, 0, 4, 3, 2, 1,
        0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
        0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xf2, 0xff, 0, 0, 9, 0, 0, 0,
        7, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0,
    };
    const uint64_t id = UINT64_C(0x1122334455667788);
    eq_setup();
    uint64_t queue = eq_create(), other = eq_create();
    CHECK(queue && other && queue != other);
    CHECK(!rl_orbis_equeue_trigger(queue, -13, id, 0, 0));
    CHECK_EQ(rl_orbis_equeue_register(queue, -13, id, 0), 0);
    CHECK_EQ(rl_orbis_equeue_register(queue, -14, id, 3), 0);
    CHECK(rl_orbis_equeue_trigger(queue, -13, id, 0, 0));
    CHECK(rl_orbis_equeue_trigger(queue, -14, id, 9, 7));
    CHECK_EQ(rl_orbis_equeue_register(queue, -13, id, UINT64_C(0x0102030405060708)), 0);
    CHECK(rl_orbis_equeue_trigger(queue, -13, id, UINT32_C(0x01020304), -2));
    CHECK(!rl_orbis_equeue_trigger(other, -13, id, 0, 0));
    eq_set_timeout(0);
    CHECK_EQ(EQ_CALL(WaitEqueue, other, EQ_EVENTS, 1, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(ETIMEDOUT));
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS, 1, 1, EQ_TIMEOUT), EQ_ERR(EFAULT));
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS, 1, EQ_COUNT, EQ_TIMEOUT), 0);
    CHECK_EQ(eq_count(), 1);
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS + 32, 2, EQ_COUNT, EQ_TIMEOUT), 0);
    CHECK_EQ(eq_count(), 1);
    uint8_t bytes[64];
    CHECK(rl_orbis_read(EQ_EVENTS, bytes, sizeof bytes));
    CHECK(memcmp(bytes, expected, sizeof bytes) == 0);
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS, 2, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(ETIMEDOUT));
    CHECK_EQ(eq_count(), 0);

    CHECK(rl_orbis_equeue_trigger(queue, -13, id, 1, 1));
    CHECK(rl_orbis_equeue_trigger(queue, -14, id, 2, 2));
    CHECK_EQ(rl_orbis_protect(EQ_BASE, 0x4000, RL_ORBIS_PROT_READ), 0);
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS, 2, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(EFAULT));
    CHECK_EQ(rl_orbis_protect(EQ_BASE, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS, 2, EQ_COUNT, EQ_TIMEOUT), 0);
    CHECK_EQ(eq_count(), 2);
    CHECK(rl_orbis_read(EQ_EVENTS, bytes, sizeof bytes));
    CHECK_EQ(bytes[16], 1);
    CHECK_EQ(bytes[48], 2);

    CHECK(rl_orbis_equeue_trigger(queue, -14, id, 0, 0));
    CHECK_EQ(rl_orbis_equeue_unregister(queue, -14, id), 0);
    CHECK_EQ(rl_orbis_equeue_unregister(queue, -14, id), RL_ORBIS_ENOENT);
    CHECK(!rl_orbis_equeue_trigger(queue, -14, id, 0, 0));
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS, 2, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(ETIMEDOUT));
    CHECK_EQ(EQ_CALL(DeleteEqueue, queue), 0);
    CHECK(!rl_orbis_equeue_trigger(queue, -13, id, 0, 0));
    CHECK_EQ(rl_orbis_equeue_register(queue, -13, id, 0), RL_ORBIS_EBADF);
    CHECK_EQ(rl_orbis_equeue_unregister(queue, -13, id), RL_ORBIS_EBADF);
    rl_orbis_equeue_reset();
    CHECK_EQ(EQ_CALL(DeleteEqueue, other), EQ_ERR(EBADF));
}

TEST(orbis_equeue_finite_wait_uses_microseconds)
{
    eq_setup();
    uint64_t queue = eq_create();
    CHECK(queue != 0);
    eq_set_timeout(20000);
    uint64_t then = rl_clock_ns();
    CHECK_EQ(EQ_CALL(WaitEqueue, queue, EQ_EVENTS, 1, EQ_COUNT, EQ_TIMEOUT), EQ_ERR(ETIMEDOUT));
    CHECK(rl_clock_ns() - then >= UINT64_C(20000000));
    CHECK_EQ(eq_count(), 0);
    CHECK_EQ(EQ_CALL(DeleteEqueue, queue), 0);
}

typedef struct eq_waiter {
    uint64_t queue, result;
    rl_mutex lock;
    rl_cond changed;
    bool started, finished;
} eq_waiter;

static void *eq_wait_worker(void *arg)
{
    eq_waiter *w = arg;
    rl_mutex_lock(&w->lock);
    w->started = true;
    rl_cond_signal(&w->changed);
    rl_mutex_unlock(&w->lock);
    uint64_t result = EQ_CALL(WaitEqueue, w->queue, EQ_EVENTS, 1, EQ_COUNT, 0);
    rl_mutex_lock(&w->lock);
    w->result = result;
    w->finished = true;
    rl_cond_signal(&w->changed);
    rl_mutex_unlock(&w->lock);
    return NULL;
}

static void eq_wake_waiter(bool close)
{
    eq_waiter w = { .queue = eq_create(), .lock = RL_MUTEX_INIT, .changed = RL_COND_INIT };
    CHECK(w.queue != 0);
    CHECK_EQ(rl_orbis_equeue_register(w.queue, -13, 4, 5), 0);
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, eq_wait_worker, &w), 0);
    rl_mutex_lock(&w.lock);
    while (!w.started)
        rl_cond_wait(&w.changed, &w.lock, -1);
    uint64_t until = rl_clock_ns() + UINT64_C(20000000);
    while (!w.finished) {
        uint64_t now = rl_clock_ns();
        if (now >= until)
            break;
        rl_cond_wait(&w.changed, &w.lock, (int64_t)(until - now));
    }
    bool blocked = !w.finished;
    rl_mutex_unlock(&w.lock);
    bool woke = close ? EQ_CALL(DeleteEqueue, w.queue) == 0 : rl_orbis_equeue_trigger(w.queue, -13, 4, 6, 7);
    if (!woke)
        rl_orbis_equeue_reset();
    CHECK_EQ(pthread_join(worker, NULL), 0);
    CHECK(woke);
    CHECK(blocked);
    CHECK_EQ(w.result, close ? EQ_ERR(EBADF) : 0);
    if (!close) {
        CHECK_EQ(eq_count(), 1);
        CHECK_EQ(EQ_CALL(DeleteEqueue, w.queue), 0);
    }
    rl_cond_destroy(&w.changed);
    rl_mutex_destroy(&w.lock);
}

TEST(orbis_equeue_waiter_wakes_on_event_or_delete)
{
    eq_setup();
    eq_wake_waiter(false);
    eq_wake_waiter(true);
}
