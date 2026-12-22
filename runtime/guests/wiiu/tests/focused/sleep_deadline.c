#include "../../threads.c"
#include <assert.h>

static uint64_t clock_ns, deadline;

int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ts->tv_sec = (time_t)(clock_ns / 1000000000u);
    ts->tv_nsec = (long)(clock_ns % 1000000000u);
    return 0;
}

int __wrap_pthread_cond_timedwait(pthread_cond_t *cv, pthread_mutex_t *lock, const struct timespec *ts)
{
    assert(cv == &g_cv && lock == &g_lock);
    deadline = (uint64_t)ts->tv_sec * 1000000000u + ts->tv_nsec;
    clock_ns = deadline;
    return 0;
}

static uint64_t sleep_until(uint64_t now, uint64_t ticks)
{
    rl_ctx c = { 0 };
    c.r[3] = ticks >> 32;
    c.r[4] = (uint32_t)ticks;
    clock_ns = now;
    deadline = 0;
    os_sleep_ticks(&c, NULL);
    return deadline;
}

int main(void)
{
    cv_init();
    t_cur = &g_thr[0];
    t_cur->affinity = 1;
    assert(sleep_until(11, RL_WIIU_TICK_HZ) == 1000000011);
    assert(sleep_until(11, 1ull << 55) > 1000000011);
    assert(sleep_until(11, UINT64_MAX) == UINT64_MAX);
    assert(sleep_until(UINT64_MAX - 1, RL_WIIU_TICK_HZ) == UINT64_MAX);
    return 0;
}
