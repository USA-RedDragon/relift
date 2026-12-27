/** @file sysmodule.c
 * @brief PS5's process-local module registration for the offline HTTP2 service.
 * Native lifecycle and error observations: obSCEne de5efc406319ade18df00654025494804405a7fb,
 * report-20261013-172400.log lines 1951-2006. No host module is loaded.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdatomic.h>

#define SYSMODULE_INVALID UINT32_C(0x805a1000)
#define SYSMODULE_UNLOADED UINT32_C(0x805a1001)
#define SYSMODULE_HTTP2 0x001b

static atomic_bool g_http2;

void rl_orbis_sysmodule_reset(void)
{
    atomic_store(&g_http2, false);
}

static bool invalid_module(uint16_t id)
{
    switch (id) {
    case 0x0008:
    case 0x000e:
    case 0x0015:
    case 0x0024:
    case 0x0080:
        return true;
    default:
        return false;
    }
}

uint64_t h_sceSysmoduleIsLoaded(rl_orbis_call *k)
{
    const uint16_t id = (uint16_t)k->a[0];
    if (id == SYSMODULE_HTTP2)
        return atomic_load(&g_http2) ? 0 : SYSMODULE_UNLOADED;
    if (id == 0 || id == 0x7fff || invalid_module(id))
        return SYSMODULE_INVALID;
    rl_orbis_stop_import_args(k->a, "orbis-sysmodule", "sceSysmoduleIsLoaded", "module status is not verified");
}

static uint64_t transition(rl_orbis_call *k, const char *api, bool load)
{
    const uint16_t id = (uint16_t)k->a[0];
    if (invalid_module(id))
        return SYSMODULE_INVALID;
    bool expected = !load;
    if (id == SYSMODULE_HTTP2 && atomic_compare_exchange_strong(&g_http2, &expected, load))
        return 0;
    rl_orbis_stop_import_args(k->a, "orbis-sysmodule", api, "module transition is not verified");
}

uint64_t h_sceSysmoduleLoadModule(rl_orbis_call *k)
{
    return transition(k, "sceSysmoduleLoadModule", true);
}

uint64_t h_sceSysmoduleUnloadModule(rl_orbis_call *k)
{
    return transition(k, "sceSysmoduleUnloadModule", false);
}
