#include "orbis_int.h"
#include "hle_handlers.h"
#include <stdatomic.h>

struct startup_service {
    atomic_bool active, warned_init, warned_term;
};

static struct startup_service deleting, exporting, searching, streaming, sharing;

void rl_orbis_startup_services_reset(void)
{
    atomic_store(&deleting.active, false);
    atomic_store(&exporting.active, false);
    atomic_store(&searching.active, false);
    atomic_store(&streaming.active, false);
    atomic_store(&sharing.active, false);
}

static void startup_require(rl_orbis_call *k, const char *api)
{
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-startup-service", api, "local lifecycle requires an exact RELIFT_ORBIS_ASSUME entry");
}

static uint64_t startup_transition(rl_orbis_call *k, const char *api, struct startup_service *service, bool init)
{
    bool previous = !init;
    if (!atomic_compare_exchange_strong(&service->active, &previous, init))
        rl_orbis_stop_import_args(k->a, "orbis-startup-service", api, "unverified lifecycle sequence");
    if (!atomic_exchange(init ? &service->warned_init : &service->warned_term, true))
        rl_log(RL_LOG_WARN, "orbis-startup-service", "%s: assuming offline lifecycle only", api);
    return 0;
}

static uint64_t startup_end(rl_orbis_call *k, const char *api, struct startup_service *service)
{
    startup_require(k, api);
    return startup_transition(k, api, service, false);
}

static bool startup_record(uint64_t address, size_t size)
{
    return address && !(address & 7) && rl_orbis_guest_accessible(address, size, RL_VM_R);
}

static bool measured_content_delete_init(uint64_t addr, uint64_t *result)
{
    uint64_t param[4] = { 0 };
    if (addr && (!rl_orbis_guest_accessible(addr, sizeof param, RL_VM_R) ||
                 !rl_orbis_read(addr, param, sizeof param)))
        return false;
    if (!param[0] && !param[1] && !param[2] && !param[3] && !atomic_load(&deleting.active)) {
        *result = UINT32_C(0x809d5001);
        return true;
    }
    if (param[0] != 4 || param[1] != 0x4000 || param[2] != 0x1c || !param[3] ||
        !rl_orbis_guest_accessible(param[3], 0x4000, RL_VM_RW))
        return false;
    *result = atomic_exchange(&deleting.active, true) ? UINT32_C(0x809d5003) : 0;
    return true;
}

uint64_t h_sceContentDeleteInitialize(rl_orbis_call *k)
{
    const char *api = "sceContentDeleteInitialize";
    uint64_t result;
    if (measured_content_delete_init(k->a[0], &result))
        return result;
    startup_require(k, api);
    if (!startup_record(k->a[0], 48) || rl_orbis_ld64(k->a[0] + 8) != 0x4000)
        rl_orbis_stop_import_args(k->a, "orbis-startup-service", api, "unverified ContentDelete record");
    return startup_transition(k, api, &deleting, true);
}

uint64_t h_sceContentDeleteTerminate(rl_orbis_call *k)
{
    return startup_end(k, "sceContentDeleteTerminate", &deleting);
}

uint64_t h_sceContentExportInit2(rl_orbis_call *k)
{
    const char *api = "sceContentExportInit2";
    startup_require(k, api);
    const uint64_t addr = k->a[0];
    if (!startup_record(addr, 48) || rl_orbis_ld64(addr + 32) || rl_orbis_ld64(addr + 40))
        rl_orbis_stop_import_args(k->a, "orbis-startup-service", api, "unverified ContentExport record");
    const uint64_t alloc = rl_orbis_ld64(addr), release = rl_orbis_ld64(addr + 8);
    if (!alloc || !release || !rl_orbis_guest_accessible(alloc, 1, RL_VM_X) ||
        !rl_orbis_guest_accessible(release, 1, RL_VM_X))
        rl_orbis_stop_import_args(k->a, "orbis-startup-service", api, "ContentExport callback addresses are not executable");
    return startup_transition(k, api, &exporting, true);
}

uint64_t h_sceContentExportTerm(rl_orbis_call *k)
{
    return startup_end(k, "sceContentExportTerm", &exporting);
}

uint64_t h_sceContentSearchInit(rl_orbis_call *k)
{
    const char *name = "sceContentSearchInit";
    if (!rl_orbis_local_control(name))
        rl_orbis_stop_import_args(k->a, "orbis-content-search", name, "requires RELIFT_ORBIS_ASSUME=sceContentSearchInit");
    uint8_t record[64];
    const uint64_t addr = k->a[0];
    if (addr && rl_orbis_guest_accessible(addr, sizeof record, RL_VM_R) && rl_orbis_read(addr, record, sizeof record)) {
        size_t i = 0;
        while (i < sizeof record && record[i] == 0xc7)
            ++i;
        if (i == sizeof record)
            return UINT32_C(0x809d1003);
    }
    if (!startup_record(addr, 8))
        rl_orbis_stop_import_args(k->a, "orbis-content-search", name, "unverified ContentSearch record");
    const uint64_t size = rl_orbis_ld64(addr);
    if (!size || (size & 0x3fff))
        rl_orbis_stop_import_args(k->a, "orbis-content-search", name, "unverified ContentSearch record");
    return startup_transition(k, name, &searching, true);
}

uint64_t h_sceContentSearchTerm(rl_orbis_call *k)
{
    return startup_end(k, "sceContentSearchTerm", &searching);
}

uint64_t h_sceGameLiveStreamingInitialize(rl_orbis_call *k)
{
    const char *api = "sceGameLiveStreamingInitialize";
    startup_require(k, api);
    if (k->a[0] != 0x4000)
        rl_orbis_stop_import_args(k->a, "orbis-startup-service", api, "unverified GameLiveStreaming size");
    return startup_transition(k, api, &streaming, true);
}

uint64_t h_sceGameLiveStreamingTerminate(rl_orbis_call *k)
{
    return startup_end(k, "sceGameLiveStreamingTerminate", &streaming);
}

uint64_t h_sceSharePlayInitialize(rl_orbis_call *k)
{
    const char *api = "sceSharePlayInitialize";
    startup_require(k, api);
    const uint64_t addr = k->a[0], size = k->a[1];
    if (addr ? size < 0x1800 || size > SIZE_MAX || !rl_orbis_guest_accessible(addr, (size_t)size, RL_VM_RW) : size != 0)
        rl_orbis_stop_import_args(k->a, "orbis-startup-service", api, "unverified SharePlay buffer");
    return startup_transition(k, api, &sharing, true);
}

uint64_t h_sceSharePlayTerminate(rl_orbis_call *k)
{
    return startup_end(k, "sceSharePlayTerminate", &sharing);
}
