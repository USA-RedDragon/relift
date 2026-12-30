#ifndef RELIFT_ORBIS_UNCHANGED_H
#define RELIFT_ORBIS_UNCHANGED_H

#include "fragment_projection.h"

/** @brief VM content observation only. Disabled until explicitly enabled.
 * Request before the first input read. Discard on any copy failure. Zero is
 * never current. A hit is linearized under the VM lock, not a pin, an image
 * identity, observer clearance or permission to omit an access.
 */
void rl_orbis_versions_enable(bool enable);
bool rl_orbis_versions_start(void);
bool rl_orbis_versions_allowed(void);
uint64_t rl_orbis_before_copy(uint64_t addr, size_t bytes);
bool rl_orbis_unchanged(uint64_t addr, size_t bytes, uint64_t version);

/** @brief Publish one normal draw delta even on a miss. Pass a private version
 * from before this producer's input, updated in place or cleared on a miss.
 * A nonzero result in *version covers this exact producer's write only;
 * abandon it on any later error. Never share the in/out variable across jobs.
 */
const char *rl_orbis_version_publish(uint64_t *version, uint64_t addr, const uint8_t *before,
                                     const uint8_t *after, size_t bytes);

/** @brief Internal operations below require the Orbis VM lock. */
void rl_versions_reset_locked(void);
void rl_versions_write_locked(uint64_t addr, size_t bytes);
uint64_t rl_versions_record_locked(uint64_t addr, size_t bytes, const rl_fragment_projection *pages);
bool rl_versions_match_locked(uint64_t addr, size_t bytes, uint64_t version);
const char *rl_versions_publish_locked(uint64_t *version, uint64_t addr, const uint8_t *before,
                                       const uint8_t *after, size_t bytes);

#endif
