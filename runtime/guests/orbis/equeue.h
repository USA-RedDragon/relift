#ifndef RELIFT_ORBIS_EQUEUE_H
#define RELIFT_ORBIS_EQUEUE_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Adds or updates a producer registration; returns a guest BSD errno or zero. */
int rl_orbis_equeue_register(uint64_t queue, int16_t filter, uint64_t ident, uint64_t userdata);
/** @brief Adds a producer registration with explicitly delivered guest event flags. */
int rl_orbis_equeue_register_flags(uint64_t queue, int16_t filter, uint64_t ident, uint16_t flags, uint64_t userdata);
/** @brief Removes a registration and any pending event; returns a guest BSD errno or zero. */
int rl_orbis_equeue_unregister(uint64_t queue, int16_t filter, uint64_t ident);
/** @brief Queues the latest payload for a registration; false if the queue or registration is gone. */
bool rl_orbis_equeue_trigger(uint64_t queue, int16_t filter, uint64_t ident, uint32_t fflags, int64_t data);

/** @brief Closes every event queue at guest teardown. */
void rl_orbis_equeue_reset(void);
bool rl_orbis_agc_eop_event(void);

#endif
