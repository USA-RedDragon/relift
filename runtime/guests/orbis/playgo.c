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

static uint64_t assumed_error(rl_orbis_call *k, const char *api, uint32_t error, atomic_bool *warned)
{
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_named_import(api, k->a);
    if (!atomic_exchange(warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred PlayGo errors only; no handle or streaming", api);
    return error;
}

uint64_t h_scePlayGoTerminate(rl_orbis_call *k)
{
    static atomic_bool warned;
    if (atomic_exchange(&initialized, false))
        return 0;
    return assumed_error(k, "scePlayGoTerminate", UINT32_C(0x80b20005), &warned);
}

uint64_t h_scePlayGoOpen(rl_orbis_call *k)
{
    static atomic_bool warned;
    const char *api = "scePlayGoOpen";
    if (!k->a[0])
        return UINT32_C(0x80b2000a);
    if (k->a[1])
        return UINT32_C(0x80b20004);
    if (!rl_orbis_guest_accessible(k->a[0], sizeof(uint32_t), RL_VM_W))
        rl_orbis_stop_named_import(api, k->a);
    return assumed_error(k, api, atomic_load(&initialized) ? UINT32_C(0x80b2000e) : UINT32_C(0x80b20005), &warned);
}

static uint64_t no_handle(rl_orbis_call *k, const char *api, atomic_bool *warned)
{
    return assumed_error(k, api, atomic_load(&initialized) ? UINT32_C(0x80b20009) : UINT32_C(0x80b20005), warned);
}

uint64_t h_scePlayGoClose(rl_orbis_call *k)
{
    static atomic_bool warned;
    return no_handle(k, "scePlayGoClose", &warned);
}

uint64_t h_scePlayGoGetChunkId(rl_orbis_call *k)
{
    static atomic_bool warned;
    return no_handle(k, "scePlayGoGetChunkId", &warned);
}

uint64_t h_scePlayGoGetProgress(rl_orbis_call *k)
{
    static atomic_bool warned;
    return no_handle(k, "scePlayGoGetProgress", &warned);
}

uint64_t h_scePlayGoGetToDoList(rl_orbis_call *k)
{
    static atomic_bool warned;
    return no_handle(k, "scePlayGoGetToDoList", &warned);
}

uint64_t h_scePlayGoSetInstallSpeed(rl_orbis_call *k)
{
    static atomic_bool warned;
    return no_handle(k, "scePlayGoSetInstallSpeed", &warned);
}

uint64_t h_scePlayGoSetToDoList(rl_orbis_call *k)
{
    static atomic_bool warned;
    return no_handle(k, "scePlayGoSetToDoList", &warned);
}
