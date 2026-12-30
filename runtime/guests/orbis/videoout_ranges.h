#ifndef RELIFT_ORBIS_VIDEOOUT_RANGES_H
#define RELIFT_ORBIS_VIDEOOUT_RANGES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { RL_VIDEO_BUFFERS = 16, RL_VIDEO_FLIPS = 16 };

typedef struct {
    uint64_t addr;
    size_t bytes;
} rl_video_range;

/** @brief VideoOut holds port_lock while publishing checked ranges and flip transitions.
 * Lock order: subscription_lock, port_lock, Orbis VM. No guest pointers are retained.
 * The single clock retains its queue head until presentation returns, even headless.
 * Cancellation drops the queue and registrations, never the active clock reference.
 */
bool rl_orbis_video_register(uint64_t generation, unsigned first, unsigned count, const rl_video_range *ranges);
bool rl_orbis_video_enqueue(uint64_t generation, unsigned slot, unsigned index);
bool rl_orbis_video_begin(uint64_t generation, unsigned slot, unsigned index);
bool rl_orbis_video_end(uint64_t generation, unsigned slot);
bool rl_orbis_video_cancel(uint64_t generation);

/** @brief Caller holds only the VM lock. Unknown ranges count as observed. */
bool rl_orbis_video_observed_locked(uint64_t addr, uint64_t bytes);

#endif
