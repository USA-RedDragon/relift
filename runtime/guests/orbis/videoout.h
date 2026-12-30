#ifndef RELIFT_ORBIS_VIDEOOUT_H
#define RELIFT_ORBIS_VIDEOOUT_H

#include <stdint.h>
#include <stdbool.h>

bool rl_orbis_videoout_primary_open(uint64_t handle);
const char *rl_orbis_videoout_wait_buffer(uint32_t index);
uint32_t rl_orbis_videoout_flip_sequence(uint64_t handle, uint32_t index);
bool rl_orbis_videoout_flip_active(void);

void rl_orbis_videoout_title(const char *title);
/** @brief Enqueues a validated primary-port flip after execution reaches its AGC packet. */
uint32_t rl_orbis_videoout_command_flip(uint32_t index, uint64_t marker);

/** @brief Releases the process's VideoOut state on exit. */
void rl_orbis_videoout_reset(void);

#endif
