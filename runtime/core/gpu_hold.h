/**
 * @file gpu_hold.h
 * @brief The GPU clock hold on a desktop (the gpu.clock_hold setting): on Linux with an AMD GPU, the renderer asks
 * the amdgpu driver for a stable power state, as profilers do, so the GPU clock stays up while the game runs
 * instead of dropping in the gaps between frames. The driver gives the state back when the process ends, a crash
 * too, and a level someone chose by hand (power_dpm_force_performance_level not auto) is left alone unless the
 * setting names a state.
 *
 * The rules (rl_gpu_hold_choose) read nothing and call nothing, so they are tested alone; rl_gpu_hold_start looks
 * the device up and makes the request. Private to the core.
 */
#ifndef RELIFT_CORE_GPU_HOLD_H
#define RELIFT_CORE_GPU_HOLD_H

#include "vkdev.h"

#include <stdbool.h>

/** @brief The setting: auto, off, peak or standard. */
#define RL_GPU_HOLD_KEY "gpu.clock_hold"

/** @brief amdgpu's stable power states (AMDGPU_CTX_STABLE_PSTATE_*). */
typedef enum rl_gpu_hold_state {
    /** @brief The driver's own clocks. */
    RL_GPU_HOLD_NONE = 0,
    /** @brief A fixed middle clock. */
    RL_GPU_HOLD_STANDARD = 1,
    /** @brief The profile's peak clock. */
    RL_GPU_HOLD_PEAK = 4
} rl_gpu_hold_state;

/** @brief What the rules need to know. */
typedef struct rl_gpu_hold_facts {
    /** @brief The GPU's vendor is AMD (0x1002). */
    bool amd;
    /** @brief A handheld's own APU, or an integrated GPU with the handheld flag the game launcher sets. */
    bool handheld;
    /** @brief The device's power_dpm_force_performance_level with its newline cut; NULL: not read. */
    const char *level;
    /** @brief The setting's value: auto, off, peak or standard. */
    const char *setting;
} rl_gpu_hold_facts;

/**
 * @brief The state to hold and why. off and non-AMD: none. peak or standard: that state on any AMD GPU, whatever
 * its level (asked by name). auto: the peak on a handheld's APU while its level is auto (as measured there), else
 * none.
 */
rl_gpu_hold_state rl_gpu_hold_choose(const rl_gpu_hold_facts *f, const char **why);

/** @brief The state's name, for the log. */
const char *rl_gpu_hold_name(rl_gpu_hold_state s);

/** @brief Whether the device's name is a handheld's own APU (the handheld console's LCD or OLED model). */
bool rl_gpu_hold_handheld_apu(const char *device_name);

/** @brief Whether a stable power state is held now. */
bool rl_gpu_hold_active(void);

/** @brief After the device exists: reads the facts, makes the request when the rules say so, and logs it. Linux only; elsewhere nothing. */
void rl_gpu_hold_start(const rlvk_dev *d);

#endif
