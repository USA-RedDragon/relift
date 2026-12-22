/**
 * @file post.h
 * @brief Player picture options applied to a frame before the window shows
 * it: anti-aliasing passes and the colour vision correction on the guest's picture, run on the host's Vulkan
 * device by the core picture pipeline. Every option changes the picture
 * from the console's and is off by default; with every option off and no
 * upscaler stage, rl_post_apply returns the frame it was given, untouched,
 * and the pipeline never starts.
 */
#ifndef RELIFT_POST_H
#define RELIFT_POST_H

#define RL_HAS_SMAA_T2X 1

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Choices of the runtime's `picture.aa` setting, as rl_setting_enum returns them. */
enum {
    RL_POST_AA_OFF,
    RL_POST_AA_FXAA,
    RL_POST_AA_SMAA,
    RL_POST_AA_CMAA2,
    RL_POST_AA_TAA,
    RL_POST_AA_DLAA,
    RL_POST_AA_FSR2,
    RL_POST_AA_FSR3,
    RL_POST_AA_MSAA2X,
    RL_POST_AA_MSAA4X,
    RL_POST_AA_MSAA8X,
    RL_POST_AA_SMAA_T2X,
    RL_POST_AA_SSAA15,
    RL_POST_AA_SSAA2,
    RL_POST_AA_SSAA4
};

/** @brief Publishes whether the current renderer supports geometry supersampling. */
RL_RUNTIME_API void rl_post_ssaa_support(bool supported);
/** @brief Whether geometry supersampling is available on this renderer. */
RL_RUNTIME_API bool rl_post_ssaa_supported(void);
/** @brief Twice the selected raster ratio, or zero if unavailable or not selected. */
RL_RUNTIME_API uint32_t rl_post_ssaa_scale(void);

/** @brief Supported render-target sample counts, ORed together by the current renderer (zero on teardown). */
RL_RUNTIME_API void rl_post_msaa_samples(uint32_t mask);
/** @brief Whether the current renderer supports this forced sample count. */
RL_RUNTIME_API bool rl_post_msaa_supported(uint32_t count);

/** @brief Choices of picture.sharpening, independent of TAA's RCAS strength. */
enum { RL_POST_SHARPEN_OFF, RL_POST_SHARPEN_CAS, RL_POST_SHARPEN_RCAS };

/** @brief Choices of `picture.colour_vision`: the deficiency the picture is recoloured for. */
enum { RL_POST_CV_OFF, RL_POST_CV_PROTAN, RL_POST_CV_DEUTAN, RL_POST_CV_TRITAN };

/** @brief Choices of `picture.aa_quality` (SMAA's presets). */
enum { RL_POST_QUALITY_LOW, RL_POST_QUALITY_MEDIUM, RL_POST_QUALITY_HIGH, RL_POST_QUALITY_ULTRA };

/** @brief Choices of `picture.filter`: how windows scale the picture. */
enum { RL_POST_FILTER_DEFAULT, RL_POST_FILTER_INTEGER, RL_POST_FILTER_NEAREST, RL_POST_FILTER_SHARP_BILINEAR };

/** @brief How a window samples the picture it scales (rl_post_sampling). */
enum { RL_POST_SAMPLE_NEAREST, RL_POST_SAMPLE_LINEAR, RL_POST_SAMPLE_SHARP };

/**
 * @brief Whether a window scales pictures by whole multiples only, after picture.filter, for a window whose own way
 * is fit (rl_window_set_fit) or whole multiples (not fit).
 */
RL_RUNTIME_API bool rl_post_integer(bool fit);
RL_RUNTIME_API void rl_post_set_pixel_art(bool pixel_art);

/**
 * @brief How a window samples a src_w by src_h picture drawn at dst_w by dst_h, after picture.filter: nearest at
 * whole multiples whatever the setting; else nearest for nearest and integer, sharp bilinear (bilinear from a
 * whole-multiple nearest prescale) for sharp_bilinear, and for default sharp bilinear above 2x and plain
 * bilinear up to 2x.
 */
RL_RUNTIME_API int rl_post_sampling(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h);

/** @brief The pipeline's Vulkan objects, for a stage that records into it; handles are the API's, as 64-bit values. */
typedef struct rl_post_device {
    /** @brief VkInstance. */
    uint64_t instance;
    /** @brief VkPhysicalDevice. */
    uint64_t physical_device;
    /** @brief VkDevice. */
    uint64_t device;
    /** @brief VkQueue the pipeline submits to (a compute queue). */
    uint64_t queue;
    /** @brief Its queue family. */
    uint32_t queue_family;
    /** @brief Arm ASR shader and extended storage-image features are enabled. */
    bool asr_supported;
    /** @brief The device's PFN_vkGetDeviceProcAddr. */
    void *get_device_proc_addr;
} rl_post_device;

/**
 * @brief The upscaler stage: the first stage of the pipeline, ahead of anti-aliasing (an upscaler, or a resolve at
 * ratio 1). Pictures are VkBuffers (storage and transfer use) of one RGBA8 word per pixel, red in the low byte, rows
 * packed, row 0 at the top; the pipeline puts the barriers before and after record. Calls come on the presenting
 * thread, one at a time.
 */
typedef struct rl_post_stage {
    /** @brief A short name for the log. */
    const char *name;
    /** @brief Once, on the pipeline's device, before the first plan; false turns the stage off for the run. */
    bool (*start)(void *user, const rl_post_device *device);
    /** @brief The output size for a width by height picture; false skips the stage for this frame. */
    bool (*plan)(void *user, uint32_t width, uint32_t height, uint32_t *out_width, uint32_t *out_height);
    /** @brief Records the stage into cmd (a VkCommandBuffer being recorded): reads in, writes every pixel of out. */
    void (*record)(void *user, uint64_t cmd, uint64_t in, uint64_t out, uint32_t width, uint32_t height,
                   uint32_t out_width, uint32_t out_height);
} rl_post_stage;

/** @brief Sets the upscaler stage (NULL for none); stage and user must outlive the run. Any thread. */
RL_RUNTIME_API void rl_post_set_upscaler(const rl_post_stage *stage, void *user);

/** @brief How rl_post_sides shows the picture's sides. */
enum { RL_SIDES_OFF, RL_SIDES_BLUR, RL_SIDES_BLACK };

/**
 * @brief The picture's sides, for a game that shows what matters in the middle of a wider picture (a menu drawn at a
 * narrower shape): the shares x0 of the picture's width at its left and right are shown out of focus
 * (RL_SIDES_BLUR: the picture there blurred) or black (RL_SIDES_BLACK) by the window presenter, from its next frame
 * until changed. x0 is at most 0.5; 0 or RL_SIDES_OFF shows the whole picture as it is. A game or mod may call it
 * every frame; any thread.
 */
RL_RUNTIME_API void rl_post_sides(float x0, int style);

/** @brief The sides last asked for: their style, and their share of the width in *x0 (0 when off). */
RL_RUNTIME_API int rl_post_sides_now(float *x0);

/** @brief How many pixels of a width-wide picture each side covers at share x0 (at most half the width). */
RL_RUNTIME_API uint32_t rl_post_sides_width(float x0, uint32_t width);

/**
 * @brief The sides asked for (rl_post_sides), made on the CPU in a w by h picture of 4-byte pixels, rows stride bytes
 * apart, RGBA (or BGRA): the same steps as the presenter's, for pictures that do not go through it (window shots of a
 * headless run).
 */
RL_RUNTIME_API void rl_post_sides_apply(uint8_t *px, uint32_t w, uint32_t h, size_t stride, bool bgra);

/**
 * @brief The frame the window should show for width by height RGB888 pixels (rows packed), and its size: rgb itself at
 * width by height with every picture option off and no upscaler (or when the pipeline cannot run), else a buffer owned
 * by the pipeline, valid until the next call.
 */
RL_RUNTIME_API const uint8_t *rl_post_apply(const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t *out_width,
                                            uint32_t *out_height);

#endif
