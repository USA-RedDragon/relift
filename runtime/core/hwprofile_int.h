/**
 * @file hwprofile_int.h
 * @brief The hardware profile's inside (relift/hwprofile.h): the GPU facts as the core's device gives them, and the
 * entry points the core calls.
 */
#ifndef RELIFT_CORE_HWPROFILE_INT_H
#define RELIFT_CORE_HWPROFILE_INT_H

#include <relift/hwprofile.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief What the Vulkan device reports, plus whether NVIDIA's DLSS file and the NGX core are there. */
typedef struct rl_hw_gpu_in {
    uint32_t vendor_id, device_id, driver_version;
    /** @brief The logical device for which the runtime negotiated the upscalers. */
    uint64_t device;
    /** @brief VkPhysicalDeviceType. */
    int32_t device_type;
    const char *name;
    uint32_t heap_count;
    uint64_t heap_size[16];
    /** @brief VkMemoryHeapFlags: bit 0 is device-local. */
    uint32_t heap_flags[16];
    const char *const *exts;
    uint32_t ext_count;
    bool dlss_installed, fsr4_provider, xess_ready;
} rl_hw_gpu_in;

/** @brief Fills h's CPU and memory facts from the OS. */
void rl_hw_cpu(rl_hw *h);

/** @brief Fills h's GPU facts from g. */
void rl_hw_gpu_facts(rl_hw *h, const rl_hw_gpu_in *g);

/** @brief Chooses for h, puts the choice into the settings' profile layer and the profile file, and logs it. */
void rl_hwprofile_apply(const rl_hw *h);

/** @brief Measures the CPU and memory, takes g's GPU facts and applies the profile (the core's device is up). */
void rl_hwprofile_device(const rl_hw_gpu_in *g);

/** @brief rl_dlss_installed for the device hook. */
bool rl_hw_dlss_installed(char *why, size_t size);

#endif
