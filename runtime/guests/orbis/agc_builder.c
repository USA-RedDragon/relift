#include "hle_handlers.h"
#include "orbis_int.h"

/** @brief Appends the observed GFX10 NUM_INSTANCES packet to an initialized DCB.
 * obSCEne de5efc40 report-20261013-172400.log:23422-23426 records two
 * dwords written and an eight-byte advance of the upward cursor.
 */
uint64_t h_sceAgcDcbSetNumInstances(rl_orbis_call *k)
{
    uint64_t dcb = k->a[0], limits[4];
    uint32_t words[2] = { 0xc0002f00u, (uint32_t)k->a[1] };
    if (!dcb || !rl_orbis_guest_accessible(dcb, sizeof limits, RL_VM_R) || !rl_orbis_read(dcb, limits, sizeof limits))
        rl_orbis_stop("orbis-agc", "sceAgcDcbSetNumInstances: unreadable command buffer builder");
    uint64_t at = limits[2];
    if (!limits[0] || (at & 3) || at < limits[0] || limits[1] < limits[3] || at > limits[3] || limits[3] - at < sizeof words)
        rl_orbis_stop("orbis-agc", "sceAgcDcbSetNumInstances: invalid builder cursor or overflow callback required");
    uint64_t next = at + sizeof words;
    if (!rl_orbis_guest_accessible(at, sizeof words, RL_VM_W) || !rl_orbis_guest_accessible(dcb + 16, sizeof next, RL_VM_W) ||
        !rl_orbis_write(at, words, sizeof words) || !rl_orbis_write(dcb + 16, &next, sizeof next))
        rl_orbis_stop("orbis-agc", "sceAgcDcbSetNumInstances: command buffer write is unavailable");
    return at;
}
