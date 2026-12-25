/**
 * @file sync.c
 * @brief The lock and park layer under monitors, waits, sleeps and the collector's handshake. It is a stopgap built
 * on C11 atomics, rl_host_yield and rl_sleep_ns: a lock spins, then yields, then sleeps in short steps; a park sleeps
 * in steps of at most a millisecond until its permit is set or its deadline passes. Stage 2b-3 replaces these bodies
 * with runtime/core's mutex and condition variable; every caller goes through the five functions here.
 */
#include "jobj_int.h"

#include "core.h"

/** @brief Longest sleep of one step of a park or a contended lock. */
#define JOBJ_PARK_STEP_NS 1000000u

void jobj_lock_take(jobj_lock *l)
{
    for (uint32_t spin = 0;; spin++) {
        uint32_t want = 0;
        if (__atomic_compare_exchange_n(&l->v, &want, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return;
        if (spin < 64)
            rl_host_yield();
        else
            rl_sleep_ns(50000u);
    }
}

void jobj_lock_give(jobj_lock *l) { __atomic_store_n(&l->v, 0u, __ATOMIC_RELEASE); }

void jobj_park(rl_j_env *e, uint64_t deadline_ns)
{
    uint32_t *permit = &e->priv->permit;
    for (uint32_t spin = 0;; spin++) {
        if (__atomic_exchange_n(permit, 0u, __ATOMIC_ACQUIRE))
            return;
        uint64_t now = rl_clock_ns();
        if (deadline_ns && now >= deadline_ns)
            return;
        if (spin < 16) {
            rl_host_yield();
            continue;
        }
        uint64_t step = JOBJ_PARK_STEP_NS;
        if (deadline_ns && deadline_ns - now < step)
            step = deadline_ns - now;
        rl_sleep_ns(step);
    }
}

void jobj_unpark(rl_j_env *e) { __atomic_store_n(&e->priv->permit, 1u, __ATOMIC_RELEASE); }

void jobj_unpark_all(void)
{
    jobj_lock_take(&jobj_g.env_lock);
    for (uint32_t i = 0; i < jobj_g.env_count; i++)
        jobj_unpark(jobj_g.envs[i]);
    jobj_lock_give(&jobj_g.env_lock);
}
