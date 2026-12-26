#include "orbis_int.h"
#include "hle_handlers.h"

#define RL_ORBIS_SYSTEM_SERVICE_NO_EVENT UINT32_C(0x80a10004)

uint64_t h_sceSystemServiceReceiveEvent(rl_orbis_call *k)
{
    (void)k;
    return RL_ORBIS_SYSTEM_SERVICE_NO_EVENT;
}

uint64_t h_sceSystemServiceGetStatus(rl_orbis_call *k)
{
    const uint8_t foreground[136] = { 0 };
    const uint64_t addr = k->a[0];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof foreground, RL_VM_W) ||
        !rl_orbis_write(addr, foreground, sizeof foreground))
        rl_orbis_stop("orbis-system-service", "sceSystemServiceGetStatus: unwritable status output");
    return 0;
}
