/**
 * @file frame.h
 * @brief The guest's frames as the player sees them: the guest layer marks each frame it presents, and anyone (a
 * mod's hook, an overlay) reads the time the last one took, lock-free.
 */
#ifndef RELIFT_FRAME_H
#define RELIFT_FRAME_H

#include <relift/abi_core.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The guest presented a frame now: the time since the frame before it becomes rl_frame_seconds. Called by the
 * guest layer, once per frame the guest hands to the display, from any thread.
 */
RL_RUNTIME_API void rl_frame_presented(void);
/**
 * @brief The time between the last two frames the guest presented, in seconds, measured on the guest's clock (the
 * fixed-step clock of a test run, else the host's monotonic clock). Before the second frame: one period of the frame
 * cap (video.frame_cap, read at the first call), 1/60 by default. Lock-free after the first call.
 */
RL_RUNTIME_API float rl_frame_seconds(void);
/** @brief Frames the guest presented so far. Lock-free. */
RL_RUNTIME_API uint64_t rl_frame_count(void);
/** @brief Forgets every frame and the frame cap read, as at start (a guest layer's reset). */
RL_RUNTIME_API void rl_frame_reset(void);
/**
 * @brief The size of the picture the guest presents (its frame before the window scales it), told by the guest layer
 * with each present. Any thread.
 */
RL_RUNTIME_API void rl_frame_set_picture(uint32_t width, uint32_t height);
/** @brief The size of the picture the guest presented last (rl_frame_set_picture); 0 by 0 before any. Lock-free. */
RL_RUNTIME_API void rl_frame_picture(uint32_t *width, uint32_t *height);
/** @brief The guest's clock in seconds (rl_guest_clock_ns): monotonic, from an arbitrary start. Lock-free. */
RL_RUNTIME_API double rl_time_seconds(void);

#ifdef __cplusplus
}
#endif

#endif
