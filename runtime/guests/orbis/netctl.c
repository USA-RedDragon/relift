#include "orbis_int.h"
#include "hle_handlers.h"

#define NETCTL_CALLBACKS_FULL UINT32_C(0x80412103)
#define NETCTL_CALLBACK_MISSING UINT32_C(0x80412104)
#define NETCTL_CALLBACK_ID UINT32_C(0x80412105)
#define NETCTL_PARAMETER UINT32_C(0x80412107)
#define NETCTL_NOT_CONNECTED UINT32_C(0x80412108)
#define NETCTL_EVENT_UNAVAILABLE UINT32_C(0x8041210f)

enum { NETCTL_DISCONNECTED = 0, NETCTL_CALLBACK_COUNT = 8 };

static pthread_mutex_t g_netctl_lock = PTHREAD_MUTEX_INITIALIZER;
static struct netctl_callback {
    uint64_t callback, argument;
} g_callbacks[NETCTL_CALLBACK_COUNT];

void rl_orbis_netctl_reset(void)
{
    pthread_mutex_lock(&g_netctl_lock);
    memset(g_callbacks, 0, sizeof g_callbacks);
    pthread_mutex_unlock(&g_netctl_lock);
}

uint64_t h_sceNetCtlCheckCallback(rl_orbis_call *k)
{
    (void)k;
    return 0;
}

uint64_t h_sceNetCtlGetResult(rl_orbis_call *k)
{
    const uint32_t event = (uint32_t)k->a[0];
    if (event == 1 && !k->a[1])
        return NETCTL_PARAMETER;
    if ((event == 2 || event == 3) && k->a[1] &&
        rl_orbis_guest_accessible(k->a[1], sizeof(uint32_t), RL_VM_W))
        return NETCTL_EVENT_UNAVAILABLE;
    rl_orbis_stop_import_args(k->a, "orbis-netctl", "sceNetCtlGetResult", "event result is not modeled");
}

uint64_t h_sceNetCtlGetInfo(rl_orbis_call *k)
{
    const uint32_t code = (uint32_t)k->a[0];
    if (code < 1 || code > 21)
        rl_orbis_stop("orbis-netctl", "sceNetCtlGetInfo: unknown info code=%u", code);
    return k->a[1] ? NETCTL_NOT_CONNECTED : NETCTL_PARAMETER;
}

uint64_t h_sceNetCtlGetState(rl_orbis_call *k)
{
    if (!k->a[0])
        return NETCTL_PARAMETER;
    const uint32_t state = NETCTL_DISCONNECTED;
    if (!rl_orbis_guest_accessible(k->a[0], sizeof state, RL_VM_W) || !rl_orbis_write(k->a[0], &state, sizeof state))
        rl_orbis_stop("orbis-netctl", "sceNetCtlGetState: unwritable state output");
    return 0;
}

uint64_t h_sceNetCtlRegisterCallback(rl_orbis_call *k)
{
    if (!k->a[0] || !k->a[2])
        return NETCTL_PARAMETER;
    if (!rl_orbis_guest_accessible(k->a[2], sizeof(uint32_t), RL_VM_W))
        rl_orbis_stop("orbis-netctl", "sceNetCtlRegisterCallback: unwritable callback ID output");
    pthread_mutex_lock(&g_netctl_lock);
    uint32_t slot = NETCTL_CALLBACK_COUNT;
    bool duplicate = false;
    for (uint32_t i = 0; i < NETCTL_CALLBACK_COUNT; i++) {
        if (!g_callbacks[i].callback && slot == NETCTL_CALLBACK_COUNT)
            slot = i;
        duplicate |= g_callbacks[i].callback == k->a[0] && g_callbacks[i].argument == k->a[1];
    }
    if (slot == NETCTL_CALLBACK_COUNT) {
        pthread_mutex_unlock(&g_netctl_lock);
        return NETCTL_CALLBACKS_FULL;
    }
    if (duplicate) {
        pthread_mutex_unlock(&g_netctl_lock);
        rl_orbis_stop("orbis-netctl", "sceNetCtlRegisterCallback: duplicate callback behavior is not verified");
    }
    const bool written = rl_orbis_write(k->a[2], &slot, sizeof slot);
    if (written)
        g_callbacks[slot] = (struct netctl_callback){ k->a[0], k->a[1] };
    pthread_mutex_unlock(&g_netctl_lock);
    if (!written)
        rl_orbis_stop("orbis-netctl", "sceNetCtlRegisterCallback: unwritable callback ID output");
    return 0;
}

uint64_t h_sceNetCtlUnregisterCallback(rl_orbis_call *k)
{
    const uint32_t slot = (uint32_t)k->a[0];
    if (slot >= NETCTL_CALLBACK_COUNT)
        return NETCTL_CALLBACK_ID;
    pthread_mutex_lock(&g_netctl_lock);
    const bool found = g_callbacks[slot].callback != 0;
    g_callbacks[slot] = (struct netctl_callback){ 0 };
    pthread_mutex_unlock(&g_netctl_lock);
    return found ? 0 : NETCTL_CALLBACK_MISSING;
}
