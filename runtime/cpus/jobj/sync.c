/**
 * @file sync.c
 * @brief The lock and park layer under monitors, waits, sleeps and the collector's handshake, on runtime/core's mutex
 * and condition variable (relift/mutex.h). A jobj_lock of zero bytes is unlocked: its mutex and condition variable are
 * set up on first use under one static mutex, so jobj_g and monitor records need no initializer. A park waits on the
 * environment's own condition variable until its permit is set or the Java clock reaches the deadline; in
 * deterministic mode it hands the processor to the scheduler instead (sched.c).
 */
#include "jobj_int.h"

#include "core.h"

static rl_mutex ready_lock = RL_MUTEX_INIT;

static void ready(jobj_lock *l)
{
    if (__atomic_load_n(&l->ready, __ATOMIC_ACQUIRE))
        return;
    rl_mutex_lock(&ready_lock);
    if (!__atomic_load_n(&l->ready, __ATOMIC_RELAXED)) {
        rl_mutex_init(&l->m);
        rl_cond_init(&l->c);
        __atomic_store_n(&l->ready, 1u, __ATOMIC_RELEASE);
    }
    rl_mutex_unlock(&ready_lock);
}

void jobj_lock_take(jobj_lock *l)
{
    ready(l);
    rl_mutex_lock(&l->m);
}

void jobj_lock_give(jobj_lock *l) { rl_mutex_unlock(&l->m); }

bool jobj_lock_wait(jobj_lock *l, int64_t timeout_ns) { return rl_cond_wait(&l->c, &l->m, timeout_ns); }

void jobj_lock_wake(jobj_lock *l)
{
    ready(l);
    rl_cond_broadcast(&l->c);
}

void jobj_park(rl_j_env *e, uint64_t deadline_ns)
{
    if (jobj_g.det) {
        jobj_det_park(e, deadline_ns);
        return;
    }
    jobj_lock *l = &e->priv->park;
    jobj_lock_take(l);
    while (!e->priv->permit) {
        int64_t wait = -1;
        if (deadline_ns) {
            uint64_t now = rl_clock_ns();
            if (now >= deadline_ns)
                break;
            uint64_t left = deadline_ns - now;
            wait = left > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)left;
        }
        jobj_lock_wait(l, wait);
    }
    e->priv->permit = 0;
    jobj_lock_give(l);
}

void jobj_unpark(rl_j_env *e)
{
    if (jobj_g.det) {
        jobj_det_unpark(e);
        return;
    }
    jobj_lock *l = &e->priv->park;
    jobj_lock_take(l);
    e->priv->permit = 1;
    rl_cond_signal(&l->c);
    jobj_lock_give(l);
}

void jobj_unpark_all(void)
{
    jobj_lock_take(&jobj_g.env_lock);
    for (uint32_t i = 0; i < jobj_g.env_count; i++)
        jobj_unpark(jobj_g.envs[i]);
    jobj_lock_give(&jobj_g.env_lock);
}

bool jobj_lock_try(jobj_lock *l)
{
    ready(l);
    return rl_mutex_trylock(&l->m);
}
