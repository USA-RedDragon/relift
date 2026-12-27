#include "orbis_int.h"
#include "hle_handlers.h"
#include "app_content_runner.h"

#include <stdatomic.h>

static atomic_bool initialized;
static pthread_mutex_t params_lock = PTHREAD_MUTEX_INITIALIZER;
static struct app_params {
    int32_t values[4];
    unsigned present;
} app_params;

bool rl_orbis_app_content_set_params(const rl_orbis_app_param *params, size_t count)
{
    struct app_params next = {0};
    if ((count && !params) || count > sizeof next.values / sizeof next.values[0])
        return false;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t index = params[i].selector - 1;
        if (index >= sizeof next.values / sizeof next.values[0] || (next.present & (1u << index)))
            return false;
        next.values[index] = params[i].value;
        next.present |= 1u << index;
    }
    pthread_mutex_lock(&params_lock);
    app_params = next;
    pthread_mutex_unlock(&params_lock);
    return true;
}

bool rl_orbis_app_content_ready(void)
{
    return atomic_load(&initialized);
}

void rl_orbis_app_content_reset(void)
{
    atomic_store(&initialized, false);
    (void)rl_orbis_app_content_set_params(NULL, 0);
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
        atomic_store(&initialized, false);
        rl_orbis_stop_import_args(k->a, "orbis-app-content", api, "unwritable boot attribute");
    }
    return 0;
}

/** @brief INFERRED: PS5 selectors 1 through 4 use the userDefinedParamN keys
 * based on Kyty's PS4 USER_DEFINED_PARAM_N mapping (MIT, 4733b7e1c91b10554a52007903d74dc76c39a230,
 * LibAppContent.cpp:70-96); the PS5 mapping is not a native measurement.
 */
uint64_t h_sceAppContentAppParamGetInt(rl_orbis_call *k)
{
    const char *api = "sceAppContentAppParamGetInt";
    const uint32_t index = (uint32_t)k->a[0] - 1;
    if (index >= sizeof app_params.values / sizeof app_params.values[0])
        rl_orbis_stop_import_args(k->a, "orbis-app-content", api, "unsupported PS5 metadata selector");
    pthread_mutex_lock(&params_lock);
    const bool present = (app_params.present & (1u << index)) != 0;
    const int32_t value = app_params.values[index];
    pthread_mutex_unlock(&params_lock);
    if (!present)
        rl_orbis_stop_import_args(k->a, "orbis-app-content", api, "PS5 metadata selector not supplied by the package");
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof value, RL_VM_W) ||
        !rl_orbis_write(k->a[1], &value, sizeof value))
        rl_orbis_stop_import_args(k->a, "orbis-app-content", api, "unwritable metadata output");
    return 0;
}
