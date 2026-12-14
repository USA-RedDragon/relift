/**
 * @file driver_cache.h
 * @brief The host GPU driver's own shader disk cache.
 *
 * NVIDIA's Linux driver keeps the compiled pipelines of a process in one folder per executable name, shared by every
 * process of that name and capped at 1 GB by default; past the cap it drops entries, and a game with thousands of
 * pipelines compiles them again at each start. The driver reads __GL_SHADER_DISK_CACHE_PATH, __GL_SHADER_DISK_CACHE_SIZE
 * and __GL_SHADER_DISK_CACHE_SKIP_CLEANUP when its library loads, so they are set for the process before the Vulkan
 * loader is opened. relift's own VkPipelineCache file does not replace this: the driver's disk cache holds the
 * compiled code.
 *
 * A variable the user already set is left alone, which is how to override each one. Linux only (not Android); no
 * other host has the variables.
 */
#ifndef RELIFT_DRIVER_CACHE_H
#define RELIFT_DRIVER_CACHE_H

#include <stdbool.h>
#include <stddef.h>

/** @brief The size limit given to the driver, in bytes (32 GiB). */
#define RL_DRIVER_CACHE_SIZE 34359738368ULL

/**
 * @brief Records the shader table stamp that names the driver cache folder (NULL for none); a game's build registers it
 * with rl_nvn_set_table_stamp before main. A stamp that has no letters or digits is taken as none.
 */
void rl_driver_cache_set_stamp(const char *stamp);

/**
 * @brief Sets the three driver variables in this process, each only when it is unset, with the folder
 * <base>/nvidia-<stamp> (nvidia-shared without a stamp) made first. Does nothing when base is NULL.
 * Logs once what it did. Returns how many variables it set.
 */
int rl_driver_cache_apply(const char *base, const char *stamp);

/**
 * @brief rl_driver_cache_apply with the game's cache folder (<user folder>/driver-cache) and the recorded stamp; runs once per process, before the first Vulkan loader is opened.
 */
void rl_driver_cache_setup(void);
/** @brief Names (substrings of mapped library paths) of the driver libraries that make the variables too late; NULL
 * restores the NVIDIA defaults (tests). rl_driver_cache_apply returns -1 and sets nothing when one is mapped. */
void rl_driver_cache_set_driver_libs(const char *const *names);
/** @brief Lets rl_driver_cache_setup run again (tests). */
void rl_driver_cache_rearm(void);

#endif
