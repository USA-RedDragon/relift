/**
 * @file auto_tune.h
 * @brief Auto render resolution: steps the render resolution (video.render_resolution) toward what this PC holds at
 * its frame rate cap, from windows of measured play. Off unless `video.auto_resolution` is on.
 *
 * Each window is a stretch of presents with its GPU time a frame, its batches a frame and its frame rate. Only
 * windows of play count (kAutoPlayBatches or more a frame: menus and loading screens draw fewer). After
 * RL_AUTO_WINDOWS of them their middle values decide:
 * - frames missed (under 95% of the cap) and the GPU over 90% of the cap's frame time: one size smaller. A PC that
 *   holds its cap keeps its picture however busy the GPU is.
 * - frames missed with the GPU under 90% of the cap's frame time and idle for a quarter of the frame shown or more:
 *   the CPU holds it, a smaller picture would not help: done for this run.
 * - the cap held and the GPU under 50% of its frame time: one size larger, never after a step down.
 * - else done.
 * At most RL_AUTO_MAX_STEPS changes in all; a step down is never followed by a step up (no seesaw).
 */
#ifndef RELIFT_AUTO_TUNE_H
#define RELIFT_AUTO_TUNE_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Windows of play gathered before a verdict. */
#define RL_AUTO_WINDOWS 8
/** @brief Most size changes in a run. */
#define RL_AUTO_MAX_STEPS 2
/** @brief Batches a frame from which a window counts as play. */
#define RL_AUTO_PLAY_BATCHES 150

/** @brief What a window said. */
typedef enum rl_auto_verdict {
    /** @brief Still gathering, or not a window of play. */
    RL_AUTO_WAIT = 0,
    /** @brief Nothing to change; done. */
    RL_AUTO_KEEP = 1,
    /** @brief The CPU holds the frame rate; done, nothing changed. */
    RL_AUTO_CPU_BOUND = 2,
    /** @brief One size smaller. */
    RL_AUTO_LIGHTER = 3,
    /** @brief One size larger. */
    RL_AUTO_HEAVIER = 4
} rl_auto_verdict;

/** @brief The tuner's state. */
typedef struct rl_auto_tune {
    /** @brief GPU ms and frame rates of the windows gathered. */
    float gpu_ms[RL_AUTO_WINDOWS], fps[RL_AUTO_WINDOWS];
    /** @brief Windows gathered since the last change. */
    int n;
    /** @brief Changes made. */
    int steps;
    /** @brief A step down was made. */
    bool went_down;
    /** @brief The tuning is over. */
    bool done;
    /** @brief The middle values the last verdict was made on. */
    float gpu_mid, fps_mid;
} rl_auto_tune;

/** @brief The median of n values (sorts v). */
RL_RUNTIME_API float rl_auto_middle(float *v, int n);

/**
 * @brief One window: RL_AUTO_WAIT while gathering, else the verdict. cap_fps is the cap the game runs to; can_lighter
 * and can_heavier say whether the size list has a step that way.
 */
RL_RUNTIME_API rl_auto_verdict rl_auto_tune_step(rl_auto_tune *t, float gpu_ms, float batches, float fps, float cap_fps,
                                                 bool can_lighter, bool can_heavier);

/**
 * @brief A guest's window of play: with `video.auto_resolution` on, runs the tuner against `video.frame_cap` and the
 * guest's sizes (rl_render_sizes), moves `video.render_resolution` one size on a verdict and logs it. Returns the
 * verdict (RL_AUTO_WAIT when off).
 */
RL_RUNTIME_API rl_auto_verdict rl_auto_tune_window(float gpu_ms, float batches, float fps);

/** @brief Forgets the state (tests). */
RL_RUNTIME_API void rl_auto_tune_reset(void);

#ifdef __cplusplus
}
#endif

#endif
