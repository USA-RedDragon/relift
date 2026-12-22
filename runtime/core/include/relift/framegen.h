/**
 * @file framegen.h
 * @brief What a guest GPU layer gives frame generation (`video.frame_generation`, core framegen.c) besides an upscaler
 * call: a motion field made from the scene's depth and a camera the layer found itself (relift/camfind.h).
 */
#ifndef RELIFT_FRAMEGEN_H
#define RELIFT_FRAMEGEN_H

/** @brief The runtime includes the FidelityFX interpolation and optical flow backend. */
#define RL_HAS_FSR3_FG 1

#include <relift/post.h>
#include <relift/upscale.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__ANDROID__)
#define RL_HAS_ADRENO_FG 1
/** @brief Whether system GLES and the selected Vulkan driver support Snapdragon frame extrapolation. */
RL_RUNTIME_API bool rl_adreno_fg_available(char *why, size_t size);
#endif

/** @brief Whether anything wants motion this frame (frame generation on). */
RL_RUNTIME_API bool rl_fg_wanted(void);

/**
 * @brief Records a motion field made from depth and a camera (in: depth, camera_motion with its reproject and clip
 * conventions, in, out_rect and out) into cmd on device d; true when a field was recorded. A tentative camera
 * must pass the optical flow check before its motion is used.
 */
RL_RUNTIME_API bool rl_fg_capture_camera(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in,
                                         bool tentative);

/**
 * @brief Records the camera motion field of in (as rl_fg_capture_camera takes it) into cmd and gives in with that
 * field as its motion in *staged, for every consumer of the frame: frame generation (rl_fg_capture) and a scene
 * upscaler (sceneup.h), which then make no field of their own. True when the field was recorded; only while
 * rl_motion_wanted.
 */
RL_RUNTIME_API bool rl_motion_camera(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in,
                                     rl_upscale_inputs *staged);

/**
 * @brief Records the motion field of the upscaler call in (the inputs the upscaler took: motion vectors or the
 * camera's motion, depth) into cmd on device d, when frame generation is on and in has motion or depth. Called by the
 * upscaler stage after its own work, and by a guest layer with rl_motion_camera's staged inputs, on the thread that
 * records.
 */
RL_RUNTIME_API void rl_fg_capture(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in);

/**
 * @brief The captures recorded from now on belong to the batch of slot. A caller with several batches in flight names the
 * one it records; one with a single batch at a time never calls it (slot 0).
 */
RL_RUNTIME_API void rl_fg_slot(uint32_t slot);

/** @brief The GPU has finished the batch of slot: the capture sides no other unfinished batch holds are reset. */
RL_RUNTIME_API void rl_fg_capture_retire_slot(uint32_t slot);

/** @brief Camera motion passes recorded so far (rl_motion_camera), for logs and tests. */
RL_RUNTIME_API uint32_t rl_motion_passes(void);

/** @brief Snapshot a scene before a late UI draw. The source is in GENERAL layout; the token is valid until the next capture. */
RL_RUNTIME_API uint64_t rl_fg_scene_capture(const rl_post_device *d, uint64_t cmd, const rl_upscale_image *image,
                                            rl_upscale_rect rect);
/** @brief Get the token's RGBA16F layer (GENERAL). Clear to transparent, then accumulate premultiplied UI. */
RL_RUNTIME_API bool rl_fg_ui_target(uint64_t token, uint64_t cmd, rl_upscale_image *target);
/** @brief Attach the verified scene to this frame's field, or publish it alone for optical flow (number zero).
 * previous is the field at the last present: a larger scene can supersede a field within a single frame. */
RL_RUNTIME_API bool rl_fg_scene_attach(uint64_t token, uint64_t number, uint64_t previous);

/**
 * @brief Called right after the camera motion pass (cammotion.comp) wrote a frame's motion image, to draw objects' own
 * motion over it: cmd records, image and view are the RG16F motion image (VkImage, VkImageView, GENERAL layout, also a
 * colour target) of w by h render pixels, in the frame's inputs (depth, render rectangle, flags).
 */
typedef void (*rl_scenein_motion_hook)(void *user, uint64_t cmd, uint64_t image, uint64_t view, uint32_t w, uint32_t h,
                                       const rl_upscale_inputs *in);
/** @brief Sets the hook (NULL for none); one per process. */
RL_RUNTIME_API void rl_scenein_set_motion_hook(rl_scenein_motion_hook hook, void *user);

/** @brief The newest field's number, 0 for none (a frame whose upscaler call made one need not make another). */
RL_RUNTIME_API uint64_t rl_fg_latest(void);

#ifdef __cplusplus
}
#endif

#endif
