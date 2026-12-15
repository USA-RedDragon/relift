/**
 * @file hwprofile.h
 * @brief The hardware profile: what this computer has (GPU, its memory, CPU, RAM) and the default runtime settings
 * relift picks from it for every game.
 *
 * Every fact comes from a query of the hardware (Vulkan's device properties, memory heaps and extensions; the OS's
 * CPU and memory counts), never from a list of GPU, phone or computer models and never from the host OS alone: an
 * Android device is not taken to be a phone, nor a desktop to be fast. A fact that cannot be read is unknown (0 or
 * false) and the rules treat it as the lowest case.
 *
 * The chosen values go into the settings' profile layer (relift/settings.h rl_settings_profile): below the player's
 * and the game's own values, above the built-in defaults, so any row the player sets stays theirs. The profile is
 * kept in the relift user folder (profile.json, shared by every game on the computer) with a fingerprint of the
 * facts it was made for; it is made again only when that fingerprint changes (another GPU, its memory, the screen,
 * the DLSS file added or removed).
 */
#ifndef RELIFT_HWPROFILE_H
#define RELIFT_HWPROFILE_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief PCI vendor ids of the GPU makers the rules tell apart. */
enum { RL_HW_NVIDIA = 0x10de, RL_HW_AMD = 0x1002, RL_HW_INTEL = 0x8086, RL_HW_QUALCOMM = 0x5143 };

/** @brief The measured facts. */
typedef struct rl_hw {
    /** @brief The GPU relift renders on: PCI vendor and device id, name, driver version as the driver prints it. */
    uint32_t vendor_id, device_id;
    char gpu[128], driver[64];
    /** @brief The GPU shares the system's memory (Vulkan says integrated, CPU or virtual), rather than its own. */
    bool shared_memory;
    /** @brief The GPU's memory in MB: its largest device-local heap (on shared memory, what that heap allows). */
    uint32_t vram_mb;
    /** @brief The GPU has matrix units for 16-bit floats (VK_KHR_cooperative_matrix). */
    bool matrix;
    /** @brief Mesh shaders (VK_EXT_mesh_shader). */
    bool mesh;
    /** @brief An AMD GPU advertising VK_EXT_shader_float8. Not required for INT8 FSR 4 models. */
    bool fp8_matrix;
    /** @brief NVIDIA DLSS can run: an NVIDIA GPU with matrix units, the driver's NGX core and NVIDIA's DLSS file. */
    bool dlss_ready;
    /** @brief The user's AMD Vulkan loader lists an FSR 4 provider for this device and driver. */
    bool fsr4_ready;
    /** @brief The native XeSS library's Vulkan requirements were enabled on this device. */
    bool xess_ready;
    /** @brief System memory in MB, logical CPUs, physical cores and the cores of the fastest class (0: unknown). */
    uint32_t ram_mb, threads, cores, big_cores;
    char cpu[128];
    /** @brief The display's size and refresh rate (0: unknown). */
    uint32_t screen_w, screen_h, refresh_hz;
} rl_hw;

/** @brief Choices of the `picture.upscale_quality` setting: the render share a temporal upscaler draws at. */
enum {
    /** @brief The game's own render size. */
    RL_UPSCALE_QUALITY_GAME,
    RL_UPSCALE_QUALITY_NATIVE,
    RL_UPSCALE_QUALITY_QUALITY,
    RL_UPSCALE_QUALITY_BALANCED,
    RL_UPSCALE_QUALITY_PERFORMANCE,
    RL_UPSCALE_QUALITY_ULTRA_PERFORMANCE,
    RL_UPSCALE_QUALITIES
};

/** @brief The runtime recognizes the J transformer hint. */
#define RL_HAS_DLSS_J 1

/** @brief Choices of the `picture.dlss_model` setting. AUTO follows library version, quality and GPU memory. */
enum { RL_DLSS_MODEL_AUTO, RL_DLSS_MODEL_K, RL_DLSS_MODEL_M, RL_DLSS_MODEL_L, RL_DLSS_MODEL_DEFAULT, RL_DLSS_MODEL_E,
       RL_DLSS_MODEL_F, RL_DLSS_MODEL_J, RL_DLSS_MODEL_TRANSFORMER, RL_DLSS_MODEL_CNN, RL_DLSS_MODELS };

/** @brief What the rules chose, with the reason for the log and the settings page. */
typedef struct rl_hw_choice {
    /** @brief The memory tier, 1 (least) to 5. */
    int tier;
    /** @brief `picture.upscaler` (RL_UPSCALE_*, relift/upscale.h), `picture.upscale_quality`, `picture.dlss_model`. */
    uint32_t upscaler, quality, dlss_model;
    /** @brief `picture.upscale_scale`: the window factor for guests drawn smaller than the screen. */
    int upscale_scale;
    /** @brief `gpu.math`: true picks the host GPU's own float math (native), false the console's results (exact). */
    bool native_math;
    char why[512];
} rl_hw_choice;

/** @brief The memory tier of h: 1 to 5 by GPU memory; 1 on shared memory; at most 2 under 12 GB of RAM. */
RL_RUNTIME_API int rl_hw_tier(const rl_hw *h);

/** @brief The defaults for h (pure: the same facts give the same choice). */
RL_RUNTIME_API void rl_hw_choose(const rl_hw *h, rl_hw_choice *out);

/** @brief The fingerprint of the facts the choice depends on: it is made again when this changes. */
RL_RUNTIME_API uint64_t rl_hw_fingerprint(const rl_hw *h);

/** @brief The render share (output pixels across per render pixel's inverse, 0 < share <= 1) of a quality; 0: the game's own. */
RL_RUNTIME_API float rl_upscale_quality_share(uint32_t quality);

/** @brief The current render share for a game's mod. Game quality returns 0 (game size), except a selected
 * DLSS, FSR 4 or XeSS stage needs a smaller input and uses Quality instead. */
RL_RUNTIME_API float rl_upscale_share(void);

/** @brief The facts measured this run, into *out; false before the GPU is known. */
RL_RUNTIME_API bool rl_hwprofile_get(rl_hw *out);

/** @brief One line describing h ("NVIDIA GeForce RTX 3090, 24576 MB own memory, ..."), for logs. */
RL_RUNTIME_API void rl_hw_describe(const rl_hw *h, char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
