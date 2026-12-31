/** @file live_owner_impl.h
 * @brief Included by hle.c only for isolated queue tests. The dequeue or
 * direct caller opens under g_submit. Only the latter retains that lock. */
#include "live_owner.h"

static uint64_t live_descriptors, live_serial;
static _Thread_local struct live_scope {
    const rl_orbis_pm4 *pm4;
    const atomic_bool *cancel;
    uint64_t generation, ticket, stamp, draw;
    bool walking, queued, compute, earlier_compute;
} live;

static void live_open_locked(bool queued, bool compute, uint64_t ticket)
{
    live = (struct live_scope){ .walking = true, .queued = queued, .compute = compute,
        .earlier_compute = atomic_load(&worker_outstanding) >= ACB_CREDIT,
        .generation = atomic_load(&accepting_generation), .ticket = ticket, .stamp = live_descriptors };
}

rl_live_result rl_ps_live_entry(void)
{
    return live.walking ? RL_LIVE_NESTED : RL_LIVE_OK;
}

static rl_live_result live_check(const rl_orbis_pm4 *p)
{
    if (!live.walking || !live.pm4)
        return RL_LIVE_OUTSIDE;
    if (live.compute)
        return RL_LIVE_COMPUTE;
    if (live.pm4 != p)
        return RL_LIVE_FOREIGN;
    return RL_LIVE_OK;
}

static rl_live_result live_check_locked(const atomic_bool *cancel)
{
    if (atomic_load(&queue_cancel) || atomic_load(cancel))
        return RL_LIVE_CANCELLED;
    if (rl_vkdev_lost())
        return RL_LIVE_LOST;
    if (!live.generation || live.generation != atomic_load(&accepting_generation) ||
        live.generation != atomic_load(&queue_generation) || live.queued != atomic_load(&worker_mode))
        return RL_LIVE_STALE;
    const agc_queue *q = &queues[0];
    if (live.queued && (!live.ticket || live.ticket != q->active || live.ticket != q->retired + 1 ||
                        !pthread_equal(pthread_self(), q->thread)))
        return RL_LIVE_STALE;
    unsigned work = atomic_load(&worker_outstanding);
    if (live.earlier_compute || work >= ACB_CREDIT)
        return RL_LIVE_ACB;
    if (work != (live.queued ? 1u : 0u))
        return RL_LIVE_DCB;
    if (live.stamp != live_descriptors)
        return RL_LIVE_CHANGED;
    if (live.stamp == UINT64_MAX)
        return RL_LIVE_EXHAUSTED;
    return RL_LIVE_OK;
}

rl_live_result rl_ps_live_begin(const rl_orbis_pm4 *p, const atomic_bool *cancel, rl_live_token *out)
{
    rl_live_result result = live_check(p);
    if (result != RL_LIVE_OK)
        return result;
    if (!cancel || !out)
        return RL_LIVE_OUTSIDE;
    if (live.draw)
        return RL_LIVE_BUSY;
    if (live.queued)
        pthread_mutex_lock(&g_submit);
    result = live_check_locked(cancel);
    if (result == RL_LIVE_OK && live_serial == UINT64_MAX)
        result = RL_LIVE_EXHAUSTED;
    if (result == RL_LIVE_OK) {
        live.draw = ++live_serial;
        live.cancel = cancel;
        *out = (rl_live_token){ live.generation, live.ticket, live.draw };
    }
    if (live.queued)
        pthread_mutex_unlock(&g_submit);
    return result;
}

rl_live_result rl_ps_live_end(const rl_orbis_pm4 *p, rl_live_token token)
{
    rl_live_result result = live_check(p);
    if (result != RL_LIVE_OK)
        return result;
    if (!live.draw || token.serial != live.draw || token.generation != live.generation || token.ticket != live.ticket)
        return RL_LIVE_STALE;
    if (live.queued)
        pthread_mutex_lock(&g_submit);
    result = live_check_locked(live.cancel);
    live.draw = 0;
    live.cancel = NULL;
    if (live.queued)
        pthread_mutex_unlock(&g_submit);
    return result;
}
