#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"

#define NP_SIGNED_OUT UINT32_C(0x80550006)

/** @brief PS5 local user's int32_t state, obSCEne (MIT OR Apache-2.0),
 * de5efc406319ade18df00654025494804405a7fb, wave2_checks.inc:5605,5645-5673;
 * report-20261018-gt14-census.log:2715-2718,2756-2758. The report does not label
 * PSN sign-in state, but separately measures the signed-out account ID refusal.
 * Relift exposes the measured local-user value for its signed-out console.
 */
uint64_t h_sceNpGetState(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID)
        rl_orbis_stop_import_args(k->a, "orbis-np", "sceNpGetState", "unknown local user");
    const int32_t state = 1;
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof state, RL_VM_W) ||
        !rl_orbis_write(k->a[1], &state, sizeof state))
        rl_orbis_stop_import_args(k->a, "orbis-np", "sceNpGetState", "unwritable state output");
    return 0;
}

uint64_t h_sceNpGetAccountCountryA(rl_orbis_call *k)
{
    for (size_t i = 0; i < 6; ++i)
        if (k->a[i])
            rl_orbis_stop_import_args(k->a, "orbis-np", "sceNpGetAccountCountryA", "country lookup ABI is not modeled");
    return UINT32_C(0x80550003);
}

uint64_t h_sceNpCheckCallback(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-np", "sceNpCheckCallback", "NP callback dispatch is not modeled");
}

uint64_t h_sceNpGetAccountIdA(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID)
        rl_orbis_stop("orbis-np", "sceNpGetAccountIdA: unknown local user");
    const uint64_t account = 0;
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof account, RL_VM_W) ||
        !rl_orbis_write(k->a[1], &account, sizeof account))
        rl_orbis_stop("orbis-np", "sceNpGetAccountIdA: unwritable account output");
    return NP_SIGNED_OUT;
}
