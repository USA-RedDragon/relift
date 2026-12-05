/**
 * @file frame.h
 * @brief The guest's frames as the player sees them: the guest layer marks each frame it presents, and anyone (a
 * mod's hook, an overlay) reads the time the last one took, lock-free.
 */
#ifndef RELIFT_FRAME_H
#define RELIFT_FRAME_H

#include <relift/abi_core.h>

#include <stdbool.h>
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
/** @brief GPU programs watched at most (rl_frame_watch_program). */
#define RL_FRAME_WATCHES 16
/**
 * @brief Watches the GPU program whose key starts with prefix (lowercase hex, 8 to 64 characters, as the shader
 * table names programs): from now on rl_frame_program_seen says when it last ran, so a mod can tell what a frame
 * drew (a game's scene pass: the world was drawn, no menu or movie covers it). Cheap when already watched: call it
 * from a hook every frame. False when the prefix is not hex or RL_FRAME_WATCHES are taken.
 */
RL_RUNTIME_API bool rl_frame_watch_program(const char *prefix);
/** @brief The frame (rl_frame_count) in which a watched program whose key starts with prefix last ran; 0 if never. */
RL_RUNTIME_API uint64_t rl_frame_program_seen(const char *prefix);
/** @brief A GPU program with this key ran a draw or dispatch now. Called by the guest layer; cheap with no watches. */
RL_RUNTIME_API void rl_frame_program_ran(const char *key);
/** @brief The guest's clock in seconds (rl_guest_clock_ns): monotonic, from an arbitrary start. Lock-free. */
RL_RUNTIME_API double rl_time_seconds(void);
/**
 * @brief The input script's frame now (rl_ports_script_frame): the guest's own clock less the frames the blocking
 * shader warm-up held, the number a script step names. A run logs it with a game event, so a driver can append steps
 * at that event plus fixed frames and two runs act at the same guest frame. 0 before the guest layer counted one.
 */
RL_RUNTIME_API uint64_t rl_script_frame(void);

#ifdef __cplusplus
}
#endif

#endif
