/**
 * @file rlsfx.h
 * @brief Screen shaders (gpus/screenfx, librarelift_screenfx.a): a shader preset in the slang preset format (.slangp)
 * loaded on the caller's Vulkan device and recorded into the caller's command buffer. The library compiles the
 * preset's passes inside the process (no JIT, no library loaded at run time) and keeps the frame history and feedback
 * images the preset asks for. Every call returns errors as text; none unwinds into C. One thread uses a chain at a
 * time.
 */
#ifndef RLSFX_H
#define RLSFX_H

#include <stddef.h>
#include <stdint.h>

/** @brief The ABI version; rlsfx_abi() must return it. */
#define RLSFX_ABI 1u

/** @brief The caller's Vulkan objects; handles as 64-bit values. */
typedef struct rlsfx_vulkan {
    uint64_t instance;
    uint64_t physical_device;
    uint64_t device;
    /** @brief A graphics queue of the device; preset loading submits the texture uploads to it and waits. */
    uint64_t queue;
    /** @brief The instance's PFN_vkGetInstanceProcAddr. */
    void *get_instance_proc_addr;
} rlsfx_vulkan;

/** @brief An image of the device: VkImage, VkFormat and size. */
typedef struct rlsfx_image {
    uint64_t image;
    uint32_t format;
    uint32_t width, height;
} rlsfx_image;

/** @brief A loaded preset. */
typedef struct rlsfx rlsfx;

/** @brief The library's ABI version (RLSFX_ABI). */
uint32_t rlsfx_abi(void);

/** @brief The number of relift's own looks. */
uint32_t rlsfx_look_count(void);
/** @brief The name of look i (a static string), or NULL. */
const char *rlsfx_look_name(uint32_t i);
/** @brief The player-facing label of look i (static storage), or NULL. */
const char *rlsfx_look_label(uint32_t i);
/** @brief Writes look name's files under folder dir and its preset's path into out (n bytes): 1, else 0 and the
 * reason in out. */
int rlsfx_look_write(const char *dir, const char *name, char *out, size_t n);

/** @brief Loads preset (a .slangp path) on vk's device; NULL with the reason in why (n bytes) when it cannot. */
rlsfx *rlsfx_new(const rlsfx_vulkan *vk, const char *preset, char *why, size_t n);
/** @brief The number of passes of c (0 for NULL). */
uint32_t rlsfx_passes(const rlsfx *c);
/**
 * @brief Records c into cmd (a VkCommandBuffer being recorded) from input (SHADER_READ_ONLY_OPTIMAL, sampled usage)
 * to all of output (COLOR_ATTACHMENT_OPTIMAL, colour attachment usage; it stays in that layout). frame counts the
 * frames shown. 1, else 0 and the reason in why. The objects recorded stay in use for 3 frames.
 */
int rlsfx_frame(rlsfx *c, uint64_t cmd, const rlsfx_image *input, const rlsfx_image *output, uint64_t frame,
                char *why, size_t n);
/** @brief Frees c (NULL is fine) once the GPU has finished every command buffer that recorded it. */
void rlsfx_free(rlsfx *c);

#endif
