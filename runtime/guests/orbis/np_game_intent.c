#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdatomic.h>

static atomic_bool initialized;

void rl_orbis_game_intent_reset(void)
{
    atomic_store(&initialized, false);
}

/** @brief PS5 first initialization: obSCEne (MIT OR Apache-2.0),
 * de5efc406319ade18df00654025494804405a7fb, os.c:3432-3435,3467-3480,
 * report-20261013-172400.log:9396-9401. The size-only record is unchanged.
 * Relift policy initializes just a process-local offline service, without intent delivery.
 */
uint64_t h_sceNpGameIntentInitialize(rl_orbis_call *k)
{
    const char *api = "sceNpGameIntentInitialize";
    if (!k->a[0] && !atomic_load(&initialized))
        return UINT32_C(0x80553804);
    const uint64_t supported[5] = { 0x28 };
    uint64_t record[5];
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof record, RL_VM_R) ||
        !rl_orbis_read(k->a[0], record, sizeof record) || memcmp(record, supported, sizeof record))
        rl_orbis_stop_import_args(k->a, "orbis-np", api, "game intent options are not verified");
    if (atomic_exchange(&initialized, true))
        rl_orbis_stop_import_args(k->a, "orbis-np", api, "repeated game intent initialization is not verified");
    return 0;
}
