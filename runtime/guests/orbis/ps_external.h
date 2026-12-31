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
 * Events are global, including the walk's own transfers. */
const char *rl_ps_external_refusal_locked(rl_ps_external before);
#endif

#endif
