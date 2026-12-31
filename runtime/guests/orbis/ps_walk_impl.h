/** @file ps_walk_impl.h
 * @brief Included by pm4.c. A process selects ordinary or isolated once,
 * before its first command fetch. An ordinary walk can never be retroactively
 * counted. A tracked walk takes one credit for the complete synchronous tree,
 * including indirect buffers, dispatch and draw completion, transfers and
 * observers. Never enter a walk under a VM lock. No callback runs under the
 * ledger lock. Lost credits and counter saturation fail permanently closed. */
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>

enum { WALK_UNSET, WALK_ORDINARY, WALK_ISOLATED };
static atomic_uint walk_mode;
static pthread_mutex_t walk_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned walk_count;
static bool walk_changed;

static bool isolated_walk(unsigned requested)
{
    unsigned mode = atomic_load_explicit(&walk_mode, memory_order_relaxed);
    if (mode == WALK_UNSET && atomic_compare_exchange_strong(&walk_mode, &mode, requested))
        mode = requested;
    return mode == WALK_ISOLATED;
}

static bool walk_enter(void)
{
    if (!isolated_walk(WALK_ORDINARY))
        return false;
    pthread_mutex_lock(&walk_lock);
    if (walk_count != UINT_MAX)
        ++walk_count;
    walk_changed = true;
    pthread_mutex_unlock(&walk_lock);
    return true;
}

static void walk_leave(void)
{
    pthread_mutex_lock(&walk_lock);
    if (walk_count != UINT_MAX)
        --walk_count;
    pthread_mutex_unlock(&walk_lock);
}

const char *rl_orbis_pm4_idle_lock(bool *changed)
{
    if (!isolated_walk(WALK_ISOLATED))
        return "PS submit untracked PM4";
    pthread_mutex_lock(&walk_lock);
    if (walk_count) {
        pthread_mutex_unlock(&walk_lock);
        return "PS submit PM4";
    }
    if (changed)
        *changed = walk_changed;
    else
        walk_changed = false;
    return NULL;
}

void rl_orbis_pm4_idle_unlock(void)
{
    pthread_mutex_unlock(&walk_lock);
}
