#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdatomic.h>

static atomic_bool initialized;

void rl_orbis_playgo_reset(void)
{
    atomic_store(&initialized, false);
}

uint64_t h_scePlayGoInitialize(rl_orbis_call *k)
{
    const char *api = "scePlayGoInitialize";
    const uint64_t record = k->a[0];
    uint64_t fields[2];
    if (atomic_load(&initialized))
        rl_orbis_stop_import_args(k->a, "orbis-playgo", api, "repeated initialization");
    if (!record)
        return UINT32_C(0x80B2000A);
    if (!rl_orbis_guest_accessible(record, sizeof fields, RL_VM_R) || !rl_orbis_read(record, fields, sizeof fields))
        rl_orbis_stop_import_args(k->a, "orbis-playgo", api, "unreadable initialization record");
    const uint64_t work = fields[0];
    const uint32_t size = (uint32_t)fields[1];
    if (work && fields[1] == UINT64_C(0x200000) && rl_orbis_local_control(api)) {
        static atomic_bool warned;
        if (!atomic_exchange(&warned, true))
            rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred 0x80b2000e for local installation; no streaming or initialization", api);
        return UINT32_C(0x80b2000e);
    }
    if (!work)
        return UINT32_C(0x80B2000A);
    if (size < 0x200000)
        return UINT32_C(0x80B2000B);
    if (fields[1] >> 32)
        rl_orbis_stop_import_args(k->a, "orbis-playgo", api, "nonzero reserved field");
    if ((work <= record ? record - work < size : work - record < sizeof fields) ||
        !rl_orbis_guest_accessible(work, size, RL_VM_R | RL_VM_W))
        rl_orbis_stop_import_args(k->a, "orbis-playgo", api, "unsupported workspace");
    if (atomic_exchange(&initialized, true))
        rl_orbis_stop_import_args(k->a, "orbis-playgo", api, "repeated initialization");
    return 0;
}
