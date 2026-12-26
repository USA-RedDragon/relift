#ifndef RELIFT_ORBIS_VIDEOOUT_H
#define RELIFT_ORBIS_VIDEOOUT_H

void rl_orbis_videoout_title(const char *title);

/** @brief Releases the PS5 process's VideoOut state on exit. */
void rl_orbis_videoout_reset(void);

#endif
