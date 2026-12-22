#ifndef RELIFT_WS_FLOOR_H
#define RELIFT_WS_FLOOR_H

#include <stdint.h>

uint64_t rl_ws_floor_mb(uint64_t ram_mb, const char *env);

/**
 * @brief Applies the minimum to this process and logs the outcome. Windows
 * only; elsewhere it does nothing. Returns 1 when set, 0 when none was
 * asked for or the host has none, -1 when Windows refused.
 */
int rl_ws_floor_start(void);

#endif
