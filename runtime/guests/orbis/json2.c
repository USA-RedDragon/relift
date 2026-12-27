#include "orbis_int.h"
#include "hle_handlers.h"

/** @brief PS5 complete Initializer constructor writes one zero byte.
 * obSCEne (MIT OR Apache-2.0), de5efc406319ade18df00654025494804405a7fb,
 * platform.h:1680-1682, layout.c:3382-3400 and report-20261013-172400.log:13418-13421.
 * The native signature is void; no guest return value is required.
 */
uint64_t h__ZN3sce4Json11InitializerC1Ev(rl_orbis_call *k)
{
    const uint8_t state = 0;
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof state, RL_VM_W) ||
        !rl_orbis_write(k->a[0], &state, sizeof state))
        rl_orbis_stop_import_args(k->a, "orbis-json2", "_ZN3sce4Json11InitializerC1Ev", "unwritable initializer object");
    return 0;
}
