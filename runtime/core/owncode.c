#include "owncode.h"

#include <pthread.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
/** @brief Ranges are immutable once the release-store of g_count makes them visible to fault handlers. */
static struct own_code_range {
    uintptr_t lo, hi;
} g_ranges[128];
static uint32_t g_count;

bool rl_own_code_add(uintptr_t lo, uintptr_t hi)
{
    if (lo >= hi)
        return false;
    pthread_mutex_lock(&g_lock);
    uint32_t n = __atomic_load_n(&g_count, __ATOMIC_RELAXED);
    bool added = n < sizeof g_ranges / sizeof g_ranges[0];
    if (added) {
        g_ranges[n] = (struct own_code_range){lo, hi};
        __atomic_store_n(&g_count, n + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_lock);
    return added;
}

bool rl_own_code_contains(uintptr_t pc)
{
    uint32_t n = __atomic_load_n(&g_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++)
        if (pc >= g_ranges[i].lo && pc < g_ranges[i].hi)
            return true;
    return false;
}
