#include "orbis_int.h"
#include "hle_handlers.h"

uint64_t h_sceNpUniversalDataSystemInitialize(rl_orbis_call *k)
{
    for (unsigned i = 0; i < 6; ++i)
        if (k->a[i])
            rl_orbis_stop_import_args(k->a, "orbis-np-uds", "sceNpUniversalDataSystemInitialize", "guest pool contract is not verified");
    return UINT32_C(0x80553118);
}

uint64_t h_sceNpUniversalDataSystemCreateContext(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-np-uds", "sceNpUniversalDataSystemCreateContext", "local UDS lifecycle is not implemented");
}

uint64_t h_sceNpUniversalDataSystemCreateHandle(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-np-uds", "sceNpUniversalDataSystemCreateHandle", "local UDS lifecycle is not implemented");
}
