/** @file libc_cxx.c
 * @brief Guest C++ termination registrations (Itanium C++ ABI section 3.3.5).
 * Behavioral reference: FreeBSD libc, cf678cafceedbc4029c506edec5c6f793ea26655.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdlib.h>

typedef struct finalizer {
    struct finalizer *older;
    uint64_t fn, object, dso;
} finalizer;

static pthread_mutex_t g_finalizer_lock = PTHREAD_MUTEX_INITIALIZER;
static finalizer *g_recent;

void rl_orbis_cxx_reset(void)
{
    pthread_mutex_lock(&g_finalizer_lock);
    finalizer *entries = g_recent;
    g_recent = NULL;
    pthread_mutex_unlock(&g_finalizer_lock);
    while (entries) {
        finalizer *next = entries->older;
        free(entries);
        entries = next;
    }
}

uint64_t h___cxa_atexit(rl_orbis_call *k)
{
    uint64_t fn = k->a[0];
    if (!fn || !rl_orbis_guest_accessible(fn, 1, RL_VM_X))
        rl_orbis_stop_import_args(k->a, "orbis-libc-cxx", "__cxa_atexit", "guest callback is not executable");
    finalizer *entry = malloc(sizeof *entry);
    if (!entry)
        return UINT32_MAX;
    pthread_mutex_lock(&g_finalizer_lock);
    *entry = (finalizer){ g_recent, fn, k->a[1], k->a[2] };
    g_recent = entry;
    pthread_mutex_unlock(&g_finalizer_lock);
    return 0;
}

static finalizer *take_recent(uint64_t dso)
{
    pthread_mutex_lock(&g_finalizer_lock);
    finalizer **p = &g_recent;
    while (*p && dso && (*p)->dso != dso)
        p = &(*p)->older;
    finalizer *entry = *p;
    if (entry)
        *p = entry->older;
    pthread_mutex_unlock(&g_finalizer_lock);
    return entry;
}

uint64_t h___cxa_finalize(rl_orbis_call *k)
{
    for (;;) {
        finalizer *entry = take_recent(k->a[0]);
        if (!entry)
            return 0;
        uint64_t fn = entry->fn, object = entry->object;
        free(entry);
        (void)rl_orbis_call_guest(k->c, fn, object, 0, 0);
        if (rl_orbis_pending(k->c)) {
            k->leave = true;
            return 0;
        }
    }
}
