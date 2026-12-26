#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"

#define NP_SIGNED_OUT UINT32_C(0x80550006)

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
