/**
 * @file slotpool.h
 * @brief Which batch slot holds a stage's descriptor pool and the records made from it. A stage records into the slot
 * its caller is recording; the GPU finishes slots one at a time, so a reap may reset only that slot's pool. Resetting
 * a pool a still unfinished batch uses is a Vulkan violation (VUID-vkResetDescriptorPool-descriptorPool-00313) and
 * leaves that batch's sets undefined. Pure bookkeeping: the stage creates, resets and destroys the Vulkan objects.
 * Private to the core.
 */
#ifndef RELIFT_CORE_SLOTPOOL_H
#define RELIFT_CORE_SLOTPOOL_H

#include <relift/upscale.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief The most batch slots a stage keeps pools for; a larger slot number wraps. */
#define RL_SLOT_POOLS RL_UPSCALE_SLOTS
/** @brief The most entries a slot ring holds. */
#define RL_SLOT_RING_MAX 16u

/**
 * @brief A stage's pools, one per slot. The stage keeps the current slot's pool and use count in its own fields (the
 * ones it always had); the others are stored here.
 */
typedef struct rl_slot_pools {
    uint64_t pool[RL_SLOT_POOLS];
    uint32_t used[RL_SLOT_POOLS];
    uint32_t cur;
} rl_slot_pools;

/**
 * @brief Makes slot the one *pool and *used describe: stores their values under the previous slot and loads slot's.
 * *pool is 0 for a slot that has none yet; the stage then creates it.
 */
void rl_slot_pools_select(rl_slot_pools *s, uint32_t slot, uint64_t *pool, uint32_t *used);

/** @brief True when no slot holds records: the stored slots' use counts and live_used (the current slot's) are all 0. */
bool rl_slot_pools_idle(const rl_slot_pools *s, uint32_t live_used);

/**
 * @brief The batch of slot has finished: returns its pool, which the stage resets (0 if it has none), and zeroes its
 * use. *idle is true when no slot holds records any more, so the stage may drop what every record shared.
 */
uint64_t rl_slot_pools_reap(rl_slot_pools *s, uint32_t slot, uint64_t *pool, uint32_t *used, bool *idle);

/** @brief The next pool to destroy (the live *pool first), 0 when none is left; clears each as it hands it back. */
uint64_t rl_slot_pools_drain(rl_slot_pools *s, uint64_t *pool);

/** @brief Entries (a pool and what hangs on it) a set of slots records into, free when no slot holds them. */
typedef struct rl_slot_ring {
    uint32_t held[RL_SLOT_RING_MAX];
} rl_slot_ring;

/** @brief The first entry of n from prefer on (wrapping) that no slot holds; -1 when every entry is held. */
int32_t rl_slot_ring_pick(const rl_slot_ring *r, uint32_t n, uint32_t prefer);

/** @brief Slot records into entry i, so a reap of other slots leaves it alone. */
void rl_slot_ring_hold(rl_slot_ring *r, uint32_t i, uint32_t slot);

/** @brief The batch of slot has finished: returns a bit mask of the entries of n that no slot holds now because of it. */
uint32_t rl_slot_ring_release(rl_slot_ring *r, uint32_t n, uint32_t slot);

#endif
