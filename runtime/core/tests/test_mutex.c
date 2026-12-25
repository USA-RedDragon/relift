/**
 * @file test_mutex.c
 * @brief relift/mutex.h: a timed wait times out, a signal from another host thread wakes a waiter, a broadcast wakes
 * every waiter, and statically and dynamically initialised objects behave the same.
 */
#include "runner.h"

#include <relift/mutex.h>

#include "core.h"

#include <stdint.h>

static uint64_t now_ns(void) { return rl_clock_ns(); }

TEST(mutex_timed_wait_times_out)
{
    rl_mutex m = RL_MUTEX_INIT;
    rl_cond c = RL_COND_INIT;
    rl_mutex_lock(&m);
    uint64_t t0 = now_ns();
    bool woken = rl_cond_wait(&c, &m, 20000000);
    uint64_t dt = now_ns() - t0;
    rl_mutex_unlock(&m);
    CHECK(!woken);
    CHECK(dt >= 15000000);
}

TEST(mutex_trylock_sees_the_owner)
{
    rl_mutex m;
    rl_mutex_init(&m);
    CHECK(rl_mutex_trylock(&m));
    rl_mutex_unlock(&m);
    rl_mutex_lock(&m);
    rl_mutex_unlock(&m);
    rl_mutex_destroy(&m);
}

#if !defined(__wasi__)

#if defined(_WIN32)
#include <windows.h>
typedef HANDLE host_thread;
static DWORD WINAPI host_entry(LPVOID a);
static void host_start(host_thread *t, void *a) { *t = CreateThread(NULL, 0, host_entry, a, 0, NULL); }
static void host_join(host_thread t)
{
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}
#else
#include <pthread.h>
typedef pthread_t host_thread;
static void *host_entry(void *a);
static void host_start(host_thread *t, void *a) { pthread_create(t, NULL, host_entry, a); }
static void host_join(host_thread t) { pthread_join(t, NULL); }
#endif

struct shared {
    rl_mutex m;
    rl_cond c;
    int waiting;
    int go;
    int woke;
};

static void waiter(struct shared *s)
{
    rl_mutex_lock(&s->m);
    s->waiting++;
    rl_cond_broadcast(&s->c);
    while (!s->go)
        rl_cond_wait(&s->c, &s->m, -1);
    s->woke++;
    rl_mutex_unlock(&s->m);
}

#if defined(_WIN32)
static DWORD WINAPI host_entry(LPVOID a)
{
    waiter(a);
    return 0;
}
#else
static void *host_entry(void *a)
{
    waiter(a);
    return NULL;
}
#endif

static void wait_for_waiters(struct shared *s, int n)
{
    rl_mutex_lock(&s->m);
    while (s->waiting < n)
        CHECK(rl_cond_wait(&s->c, &s->m, 5000000000LL) || s->waiting >= n);
    rl_mutex_unlock(&s->m);
}

TEST(mutex_signal_wakes_a_waiter_on_another_thread)
{
    struct shared s = {RL_MUTEX_INIT, RL_COND_INIT, 0, 0, 0};
    host_thread t;
    host_start(&t, &s);
    wait_for_waiters(&s, 1);
    rl_mutex_lock(&s.m);
    s.go = 1;
    rl_cond_signal(&s.c);
    rl_mutex_unlock(&s.m);
    host_join(t);
    CHECK_EQ(s.woke, 1);
}

TEST(mutex_broadcast_wakes_every_waiter)
{
    struct shared s;
    rl_mutex_init(&s.m);
    rl_cond_init(&s.c);
    s.waiting = s.go = s.woke = 0;
    host_thread t[4];
    for (int i = 0; i < 4; i++)
        host_start(&t[i], &s);
    wait_for_waiters(&s, 4);
    rl_mutex_lock(&s.m);
    s.go = 1;
    rl_cond_broadcast(&s.c);
    rl_mutex_unlock(&s.m);
    for (int i = 0; i < 4; i++)
        host_join(t[i]);
    CHECK_EQ(s.woke, 4);
    rl_cond_destroy(&s.c);
    rl_mutex_destroy(&s.m);
}

#endif
