#include "orbis_int.h"
#include "hle_handlers.h"

#define RL_ORBIS_SYSTEM_SERVICE_NO_EVENT UINT32_C(0x80a10004)
#define RL_ORBIS_SYSTEM_SERVICE_INVALID_PARAM UINT32_C(0x80a10003)

uint64_t h_sceSystemServiceParamGetInt(rl_orbis_call *k)
{
    const uint32_t selector = (uint32_t)k->a[0];
    if ((selector == 1 && !k->a[1]) ||
        ((selector == 1000 || selector == 1001 || selector == INT32_MAX) &&
         k->a[1] && rl_orbis_guest_accessible(k->a[1], sizeof(int32_t), RL_VM_W)))
        return RL_ORBIS_SYSTEM_SERVICE_INVALID_PARAM;
    rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceParamGetInt", "selector result is not modeled");
}

uint64_t h_sceSystemServiceGetHdrToneMapLuminance(rl_orbis_call *k)
{
    for (size_t i = 0; i < 6; ++i)
        if (k->a[i])
            rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceGetHdrToneMapLuminance",
                                      "HDR display luminance is not modeled");
    return RL_ORBIS_SYSTEM_SERVICE_INVALID_PARAM;
}

uint64_t h_sceSystemServiceGetNoticeScreenSkipFlag(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceGetNoticeScreenSkipFlag",
                              "notice screen policy is not modeled");
}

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
