#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdatomic.h>

static atomic_bool initialized;

bool rl_orbis_app_content_ready(void)
{
    return atomic_load(&initialized);
}

void rl_orbis_app_content_reset(void)
{
    atomic_store(&initialized, false);
}

/** @brief Two-pointer layout and success return from Kyty (MIT),
 * 4733b7e1c91b10554a52007903d74dc76c39a230, LibAppContent.cpp:19-29,43-52,101-105.
 * Kyty registers the shared AppContent library, not a separate Gen5 variant.
 * obSCEne's PS5 output probe did not bind the export (Oct. 13 report:12016-12020).
 * Relift uses attribute zero for an ordinary launch without add-ons or trial.
 */
uint64_t h_sceAppContentInitialize(rl_orbis_call *k)
{
    const char *api = "sceAppContentInitialize";
    enum { INIT_SIZE = 32, BOOT_SIZE = 40, BOOT_ATTR_OFFSET = 4 };
    const uint64_t init = k->a[0], boot = k->a[1];
    const bool overlap = init <= boot ? boot - init < INIT_SIZE : init - boot < BOOT_SIZE;
    uint8_t input[INIT_SIZE];
    const uint8_t zero[INIT_SIZE] = { 0 };
    if (!init || !boot || overlap ||
        !rl_orbis_guest_accessible(init, INIT_SIZE, RL_VM_R) ||
        !rl_orbis_guest_accessible(boot, BOOT_SIZE, RL_VM_W) ||
        !rl_orbis_read(init, input, sizeof input) || memcmp(input, zero, sizeof input))
        rl_orbis_stop_import_args(k->a, "orbis-app-content", api, "unsupported PS5 initialization record");
    if (atomic_exchange(&initialized, true))
        rl_orbis_stop_import_args(k->a, "orbis-app-content", api, "already initialized; repeat result is not verified");
    const uint32_t attr = 0;
    if (!rl_orbis_write(boot + BOOT_ATTR_OFFSET, &attr, sizeof attr)) {
        rl_orbis_app_content_reset();
        rl_orbis_stop_import_args(k->a, "orbis-app-content", api, "unwritable boot attribute");
    }
    return 0;
}

uint64_t h_sceAppContentAppParamGetInt(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-app-content", "sceAppContentAppParamGetInt", "PS5 metadata selector mapping is not verified");
}
