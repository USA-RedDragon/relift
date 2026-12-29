#include "orbis_int.h"
#include "hle_handlers.h"

uint64_t h_sceContentSearchInit(rl_orbis_call *k)
{
    const char *name = "sceContentSearchInit";
    if (!rl_orbis_local_control(name))
        rl_orbis_stop_import_args(k->a, "orbis-content-search", name, "requires RELIFT_ORBIS_ASSUME=sceContentSearchInit");
    uint8_t record[64];
    const uint64_t addr = k->a[0];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof record, RL_VM_R) || !rl_orbis_read(addr, record, sizeof record))
        rl_orbis_stop_import_args(k->a, "orbis-content-search", name, "unverified ContentSearch record");
    for (size_t i = 0; i < sizeof record; ++i)
        if (record[i] != 0xc7)
            rl_orbis_stop_import_args(k->a, "orbis-content-search", name, "unverified ContentSearch record");
    return UINT32_C(0x809d1003);
}
