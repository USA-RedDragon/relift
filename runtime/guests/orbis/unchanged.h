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

/** @brief Match the previous exact read-only observation at LOAD, or issue a
 * fresh token before a copy. Zero is never a hit. No VM lock on entry. */
uint64_t rl_orbis_texture_version(uint64_t addr, size_t bytes, uint64_t previous);
bool rl_orbis_unchanged(uint64_t addr, size_t bytes, uint64_t version);

/** @brief Publish one normal draw delta even on a miss. Pass a private version
 * from before this producer's input, updated in place or cleared on a miss.
 * A nonzero result in *version covers this exact producer's write only;
 * abandon it on any later error. Never share the in/out variable across jobs.
 */
const char *rl_orbis_version_publish(uint64_t *version, uint64_t addr, const uint8_t *before,
                                     const uint8_t *after, size_t bytes);

/** @brief Isolated PS inputs only. Enter without the VM lock and with stable
 * capture/debug settings. On success hold through observation and exact copy,
 * then unlock on this thread. Match under a fresh lock before using the copy.
 * No pin, writer exclusion across unlock, or authority to publish.
 */
bool rl_ps_versions_lock(void);
void rl_ps_versions_unlock(void);
uint64_t rl_ps_read_record_locked(uint64_t addr, size_t bytes);
bool rl_ps_read_match_locked(uint64_t addr, size_t bytes, uint64_t version);

/** @brief Internal operations below require the Orbis VM lock. */
void rl_versions_reset_locked(void);
void rl_versions_write_locked(uint64_t addr, size_t bytes);
uint64_t rl_versions_record_locked(uint64_t addr, size_t bytes, const rl_orbis_direct_run *inverse, size_t n);
bool rl_versions_match_locked(uint64_t addr, size_t bytes, uint64_t version);
const char *rl_versions_publish_locked(uint64_t *version, uint64_t addr, const uint8_t *before,
                                       const uint8_t *after, size_t bytes);

#endif
