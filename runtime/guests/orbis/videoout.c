#include "hle_handlers.h"
#include "orbis_int.h"
#include "videoout.h"

#include <inttypes.h>

static pthread_mutex_t port_lock = PTHREAD_MUTEX_INITIALIZER;
static bool port_open;

enum { PRIMARY_HANDLE = 1, SYSTEM_USER = 0xff };

void rl_orbis_videoout_reset(void)
{
    pthread_mutex_lock(&port_lock);
    port_open = false;
    pthread_mutex_unlock(&port_lock);
}

uint64_t h_sceVideoOutOpen(rl_orbis_call *k)
{
    uint32_t user = (uint32_t)k->a[0], bus = (uint32_t)k->a[1], index = (uint32_t)k->a[2];
    if (user != SYSTEM_USER || bus != 0 || index != 0 || k->a[3] != 0)
        rl_orbis_stop("orbis-videoout", "sceVideoOutOpen: unsupported user %#x, bus %#x, index %u or parameter %#" PRIx64,
                      user, bus, index, k->a[3]);
    pthread_mutex_lock(&port_lock);
    if (port_open) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutOpen: primary bus is already open");
    }
    port_open = true;
    pthread_mutex_unlock(&port_lock);
    return PRIMARY_HANDLE;
}

uint64_t h_sceVideoOutClose(rl_orbis_call *k)
{
    uint32_t handle = (uint32_t)k->a[0];
    pthread_mutex_lock(&port_lock);
    if (!port_open || handle != PRIMARY_HANDLE) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutClose: invalid handle %#x", handle);
    }
    port_open = false;
    pthread_mutex_unlock(&port_lock);
    return 0;
}
