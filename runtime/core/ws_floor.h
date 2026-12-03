/**
 * @file ws_floor.h
 * @brief The game's memory kept in RAM: a soft working-set minimum, Windows
 * only.
 *
 * When a PC runs short of memory Windows trims every process's working set
 * to its minimum, a few hundred KB unless the process asks for more. A game
 * with many GB of private memory then faults every touch back in, and its
 * job threads and the submit's copies slow. The core asks for a minimum at
 * start: a quarter of the RAM, at most 4096 MB, never over half the RAM.
 * The minimum is soft (QUOTA_LIMITS_HARDWS_MIN_DISABLE), so Windows still
 * trims below it when memory is critically short, and the maximum stays
 * soft too. RELIFT_WS_FLOOR_MB=<MB> sets another minimum (at most half the
 * RAM); 0, off, no or false keeps Windows' own. Every other host does
 * nothing.
 */
#ifndef RELIFT_WS_FLOOR_H
#define RELIFT_WS_FLOOR_H

#include <stdint.h>

/**
 * @brief The minimum in MB for a PC with ram_mb of RAM and the value of
 * RELIFT_WS_FLOOR_MB (NULL or empty: not set); 0 means none.
 */
uint64_t rl_ws_floor_mb(uint64_t ram_mb, const char *env);

/**
 * @brief Applies the minimum to this process and logs the outcome. Windows
 * only; elsewhere it does nothing. Returns 1 when set, 0 when none was
 * asked for or the host has none, -1 when Windows refused.
 */
int rl_ws_floor_start(void);

#endif
