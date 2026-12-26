#include "hle_handlers.h"

enum { RETAIL_REGISTRATION_REFUSED = 0x8a6c9018u };

/** @brief Retail PS5 refuses registration without touching the owner record.
 * obSCEne de5efc40 report-20261013-172400.log:23429-23437.
 */
uint64_t h_sceAgcDriverRegisterOwner(rl_orbis_call *k)
{
    (void)k;
    return RETAIL_REGISTRATION_REFUSED;
}

/** @brief Uses the observed retail registration refusal, not a devkit registry. */
uint64_t h_sceAgcDriverRegisterResource(rl_orbis_call *k)
{
    (void)k;
    return RETAIL_REGISTRATION_REFUSED;
}
