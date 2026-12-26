#ifndef RELIFT_ORBIS_VIDEOOUT_H
#define RELIFT_ORBIS_VIDEOOUT_H

#include <stdint.h>

void rl_orbis_videoout_title(const char *title);
/** @brief Enqueues a validated primary-port flip after execution reaches its AGC packet. */
uint32_t rl_orbis_videoout_command_flip(uint32_t index, uint64_t marker);

/** @brief Releases the PS5 process's VideoOut state on exit. */
void rl_orbis_videoout_reset(void);

#endif
