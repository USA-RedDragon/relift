/**
 * @file framegen.h
 * @brief What a guest GPU layer gives frame generation (`video.frame_generation`, core framegen.c) besides an upscaler
 * call: a motion field made from the scene's depth and a camera the layer found itself (relift/camfind.h).
 */
#ifndef RELIFT_FRAMEGEN_H
#define RELIFT_FRAMEGEN_H

#include <relift/post.h>
#include <relift/upscale.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Whether anything wants motion this frame (frame generation on). */
RL_RUNTIME_API bool rl_fg_wanted(void);

/**
 * @brief Records a motion field made from depth and a camera (in: depth, camera_motion with its reproject and clip
 * conventions, in, out_rect and out) into cmd on device d; true when a field was recorded.
 */
RL_RUNTIME_API bool rl_fg_capture_camera(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in);

/** @brief The newest field's number, 0 for none (a frame whose upscaler call made one need not make another). */
RL_RUNTIME_API uint64_t rl_fg_latest(void);

#ifdef __cplusplus
}
#endif

#endif
