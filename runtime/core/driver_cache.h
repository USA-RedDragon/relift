/**
 * @file driver_cache.h
 * @brief The host GPU driver's own shader disk cache.
 *
 * Set the driver's environment before opening SDL or Vulkan. NVIDIA uses the executable name even with a private
 * path; supply a stable app name as well. The drivers validate their own entries against the GPU and driver build.
 */
#ifndef RELIFT_DRIVER_CACHE_H
#define RELIFT_DRIVER_CACHE_H

#include <stdbool.h>
#include <stddef.h>

/** @brief The size limit given to the driver, in bytes (8 GiB). */
#define RL_DRIVER_CACHE_SIZE (8ULL << 30)
/** @brief Total across managed game folders, including room for the current game. */
#define RL_DRIVER_CACHE_TOTAL (24ULL << 30)

/** @brief Configure unset variables under <base>/game-<game>. Returns their count or -1 if already loaded. */
int rl_driver_cache_apply(const char *base, const char *game);

/** @brief Use the registered game identity once per process, before opening the first Vulkan loader. */
void rl_driver_cache_setup(void);
/** @brief The settings game id only if supplied by the guest, never the argv[0] fallback. */
const char *rl_driver_cache_game(void);
/** @brief Names (substrings of mapped library paths) of the driver libraries that make the variables too late; NULL
 * restores the NVIDIA defaults (tests). rl_driver_cache_apply returns -1 and sets nothing when one is mapped. */
void rl_driver_cache_set_driver_libs(const char *const *names);
/** @brief Lets rl_driver_cache_setup run again (tests). */
void rl_driver_cache_rearm(void);

#endif
