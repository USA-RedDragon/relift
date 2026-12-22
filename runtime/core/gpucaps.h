/**
 * @file gpucaps.h
 * @brief What the settings screen knows of the GPUs, whoever found them: the Vulkan device (vkdev.c) on a native
 * host, the browser's adapter (WebGPU or WebGL2) on a page. The menu asks here, so a row shows when its capability
 * is there and not by the name of the host.
 */
#ifndef RELIFT_GPUCAPS_H
#define RELIFT_GPUCAPS_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Records the name of a GPU the host can choose among (at most 8; the empty name and a repeat are ignored). */
void rl_gpu_caps_add(const char *name);
/** @brief Records whether the GPU in use shares memory with the CPU (integrated graphics). */
void rl_gpu_caps_set_integrated(bool integrated);
/** @brief Publishes the active device name, with process lifetime, or NULL when absent. */
void rl_gpu_caps_set_active(const char *name);
/** @brief The active device name, or the empty string when the host has not supplied one. */
const char *rl_gpu_active_name(void);
/** @brief Forgets what was recorded. */
void rl_gpu_caps_reset(void);
/**
 * @brief Copies the names of the GPUs the host can choose among (at most max) into out and returns how many there
 * are; 0 before any was found. The settings screen offers a Graphics card row only for 2 or more.
 */
uint32_t rl_gpu_names(char (*out)[128], uint32_t max);
/** @brief True when the GPU in use is integrated graphics. */
bool rl_gpu_integrated(void);

#endif
