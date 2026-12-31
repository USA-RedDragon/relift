/** @file ps_draw_submit_impl.h
 * @brief Included by hle.c. g_submit excludes queue startup and protects the
 * sole fixture ticket. Acquire it before the PM4 ledger and then the versions
 * lock. Drop all three between calls. No HLE session is a fixture. */
#include "pm4.h"
#include "ps_draw_submit.h"
#include "vkdev.h"

static rl_ps_submit *ps_active;

#ifdef RL_ORBIS_TEST_LIVE_OWNER
#include "ps_external.h"

static bool ps_reads_armed;
static rl_ps_external ps_origin;
#endif

static const char *ps_queue_veto(void)
{
    if (rl_orbis_queue_cancelled())
        return "PS submit cancelled";
    unsigned work = atomic_load(&worker_outstanding);
    if (work >= ACB_CREDIT)
        return "PS submit ACB";
    if (work)
        return "PS submit DCB";
    if (atomic_load(&queue_generation))
        return "PS submit live";
    return NULL;
}

static void ps_submit_unlock(void)
{
    rl_ps_versions_unlock();
    rl_orbis_pm4_idle_unlock();
}

static const char *ps_submit_lock(const rl_ps_submit *s, bool *changed)
{
    const char *why = ps_queue_veto();
    if (why)
        return why;
    if (rl_vkdev_lost())
        return "PS submit device lost";
    why = rl_orbis_pm4_idle_lock(changed);
    if (why)
        return why;
    if (!rl_ps_versions_lock()) {
        rl_orbis_pm4_idle_unlock();
        return rl_vkdev_lost() ? "PS submit device lost" : "PS retry writers";
    }
    if (atomic_load(s->cancelled))
        why = "PS submit cancelled";
    else if (atomic_load(s->pending))
        why = "PS submit outstanding";
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    else if (ps_reads_armed)
        why = rl_ps_seal_changed(ps_origin, rl_ps_external_snapshot_locked());
#endif
    if (why)
        ps_submit_unlock();
    return why;
}

static const char *ps_submit_close(rl_ps_submit *s, const char *why)
{
    ps_active = NULL;
    s->action = why ? RL_PS_STOP : RL_PS_COMMITTED;
    return why;
}

static bool ps_same_ranges(const rl_ps_draw_owner *owner, const rl_ps_draw_range *ranges, unsigned count)
{
    if (!ranges || count != owner->count)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        rl_ps_draw_range before = owner->ranges[i].range;
        if (before.addr != ranges[i].addr || before.bytes != ranges[i].bytes || before.target != ranges[i].target)
            return false;
    }
    return true;
}

const char *rl_ps_submit_begin(rl_ps_submit *s, rl_ps_ownership mode, const rl_ps_draw_range *ranges,
                               unsigned count, const atomic_uint *pending, const atomic_bool *cancelled)
{
    if (!s)
        return "PS submit isolation";
    const char *why = ps_queue_veto();
    if (why && !s->pending)
        return why;
    pthread_mutex_lock(&g_submit);
    if (mode != RL_PS_ISOLATED_FIXTURE || !pending || !cancelled) {
        why = "PS submit isolation";
        if (ps_active == s)
            ps_submit_close(s, why);
    } else if (ps_active && ps_active != s) {
        why = "PS submit busy";
    } else if (ps_active ? s->action != RL_PS_RESTART : s->pending != NULL) {
        why = "PS submit state";
    } else if (ps_active && (s->pending != pending || s->cancelled != cancelled || !ps_same_ranges(&s->owner, ranges, count))) {
        why = ps_submit_close(s, "PS submit changed command");
    } else {
        s->pending = pending;
        s->cancelled = cancelled;
        why = ps_submit_lock(s, NULL);
        if (!why) {
            why = rl_ps_draw_own_locked(&s->owner, ranges, count);
            ps_submit_unlock();
        }
        if (!why) {
            ps_active = s;
            s->action = RL_PS_REPEAT;
        } else if (ps_active) {
            ps_submit_close(s, why);
        } else {
            s->pending = NULL;
            s->cancelled = NULL;
        }
    }
    pthread_mutex_unlock(&g_submit);
    return why;
}

static const char *ps_submit_step(rl_ps_submit *s, rl_ps_action next, rl_ps_publish_locked sink, void *arg)
{
    if (!s || ps_active != s)
        return "PS submit state";
    if (next == RL_PS_STOP)
        return ps_submit_close(s, "PS submit aborted");
    bool commit = next == RL_PS_COMMITTED;
    if (commit ? !sink || s->action != RL_PS_COMPLETE :
                 s->action != RL_PS_REPEAT || (next != RL_PS_COMPLETE && next != RL_PS_REPEAT))
        return ps_submit_close(s, "PS submit state");
    bool changed = false;
    const char *why = ps_submit_lock(s, &changed);
    if (why)
        return ps_submit_close(s, why);
    why = rl_ps_draw_owned_locked(&s->owner);
    if (!why && !changed && commit)
        why = sink(arg, &s->owner, s->cancelled);
    bool stale = why && (!strcmp(why, "PS owner version changed") || !strcmp(why, "PS owner mapping changed"));
    if (stale || (!why && changed)) {
        if (s->restarted) {
            why = stale ? "PS retry version changed" : "PS retry PM4 changed";
        } else {
            s->restarted = true;
            next = RL_PS_RESTART;
            why = NULL;
        }
    }
    if (!why && (next == RL_PS_RESTART || next == RL_PS_REPEAT)) {
        if (s->repeats >= RL_PS_REPEATS)
            why = "PS retry limit 32";
        else
            ++s->repeats;
    }
    ps_submit_unlock();
    if (why || next == RL_PS_COMMITTED)
        return ps_submit_close(s, why);
    s->action = next;
    return NULL;
}

const char *rl_ps_submit_recheck(rl_ps_submit *s, rl_ps_action result)
{
    pthread_mutex_lock(&g_submit);
    const char *why = ps_submit_step(s, result, NULL, NULL);
    pthread_mutex_unlock(&g_submit);
    return why;
}

const char *rl_ps_submit_publish(rl_ps_submit *s, rl_ps_publish_locked sink, void *arg)
{
    pthread_mutex_lock(&g_submit);
    const char *why = ps_submit_step(s, RL_PS_COMMITTED, sink, arg);
    pthread_mutex_unlock(&g_submit);
    return why;
}

#ifdef RL_ORBIS_TEST_LIVE_OWNER
const char *rl_ps_seal_changed(rl_ps_external before, rl_ps_external now)
{
    if (now.reads == UINT64_MAX || now.pins == UINT64_MAX)
        return "PS seal exhausted";
    if (before.pins != now.pins)
        return "PS seal pin";
    if (before.reads != now.reads)
        return "PS seal read";
    return NULL;
}

const char *rl_ps_seal_reads(void)
{
    const char *why = ps_queue_veto();
    if (why)
        return why;
    pthread_mutex_lock(&g_submit);
    why = ps_queue_veto();
    if (!why) {
        if (ps_reads_armed)
            why = "PS seal armed";
        else if (ps_active)
            why = "PS seal busy";
        else if (!rl_ps_versions_lock())
            why = "PS retry writers";
        else {
            ps_origin = rl_ps_external_snapshot_locked();
            why = rl_ps_seal_changed(ps_origin, ps_origin);
            ps_reads_armed = !why;
            rl_ps_versions_unlock();
        }
    }
    pthread_mutex_unlock(&g_submit);
    return why;
}
#endif
