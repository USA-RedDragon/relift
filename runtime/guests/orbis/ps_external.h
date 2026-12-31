#ifndef RELIFT_ORBIS_PS_EXTERNAL_H
#define RELIFT_ORBIS_PS_EXTERNAL_H

#ifdef RL_ORBIS_TEST_LIVE_OWNER
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t topology, map, pins, reads, writes, registrations, modes;
    bool video;
} rl_ps_external;

/** @brief Diagnostic only. Snapshot before first demand under rl_ps_versions_lock.
 * A sample is not a lease. Untracked observers always preclude live admission. */
rl_ps_external rl_ps_external_snapshot_locked(void);

/** @brief Always returns a refusal. Compare under a fresh versions lock.
 * Events are global, including the walk's own transfers. Reads count attempts
 * reaching locked GPU transfer or queue label checks, not successful copies. */
const char *rl_ps_external_refusal_locked(rl_ps_external before);

/** @brief Arm once before isolated submission, with no locks held. The first
 * successful arm is permanent, including across restarts and teardown. This
 * adds two vetoes to fixture checks, never authority for a live submit. */
const char *rl_ps_seal_reads(void);

/** @brief Compare managed read and pin history only. NULL is not a lease. */
const char *rl_ps_seal_changed(rl_ps_external before, rl_ps_external now);
#endif

#endif
