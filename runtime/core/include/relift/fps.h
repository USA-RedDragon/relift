/**
 * @file fps.h
 * @brief The frame counter every game can show (settings `overlay.fps`, `overlay.fps_corner`,
 * `overlay.fps_resolution`): a card in a corner of the window with the rate, the frame time and its slowest 1%, the
 * last four seconds of frame times with the cap's line and, where a guest layer reports them, the parts of the frame
 * and the resolution lines (the size the 3D is drawn at, what upscales it and the size it gives). The runtime
 * measures the frames; a guest layer only adds what it alone knows (rl_fps_render, rl_fps_part). A host that has the
 * window's overlay draws the card (rl_fps_pixels).
 */
#ifndef RELIFT_FPS_H
#define RELIFT_FPS_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The frame times kept: four seconds at 60 frames per second. */
#define RL_FPS_HISTORY 240
/** @brief The frames the rate and the slowest 1% are taken over. */
#define RL_FPS_WINDOW 60
/** @brief The parts of a frame a guest layer can report. */
#define RL_FPS_PARTS 6

/** @brief What the frame times of a window say. */
typedef struct rl_fps_summary {
    /** @brief Frames counted (at most RL_FPS_WINDOW). */
    uint32_t frames;
    /** @brief The rate over them: their count over their total time. */
    float fps;
    /** @brief The frame time's median and the slowest 1% (the 99th percentile), in milliseconds. */
    float median_ms, slowest_ms;
} rl_fps_summary;

/**
 * @brief The summary of the last n frame times (milliseconds, oldest first; n at most RL_FPS_WINDOW). The median is the
 * element n/2 of the sorted times, the slowest 1% the element n*99/100. All 0 for no frames.
 */
RL_RUNTIME_API void rl_fps_summarize(const float *ms, uint32_t n, rl_fps_summary *out);

/** @brief The guest presented a frame at now_ns (the guest's clock): the frame time since the one before it is kept. */
RL_RUNTIME_API void rl_fps_frame(uint64_t now_ns);

/** @brief The summary of the frames kept so far. */
RL_RUNTIME_API void rl_fps_get(rl_fps_summary *out);

/**
 * @brief The resolution lines: the 3D is drawn at in_w by in_h, upscaler (a name such as "FSR 2", or NULL for none:
 * the picture is only scaled to the window) makes it out_w by out_h. Cheap, any thread; a layer calls it at each
 * frame it draws. The lines lapse after one second without a call.
 */
RL_RUNTIME_API void rl_fps_render(uint32_t in_w, uint32_t in_h, const char *upscaler, uint32_t out_w, uint32_t out_h);

/**
 * @brief One part of the frame's time, shown from the graph level (slot 0 to RL_FPS_PARTS - 1, in the order given):
 * its name, milliseconds and color (0xRRGGBB). A part lapses after one second without a call; a NULL name drops it.
 */
RL_RUNTIME_API void rl_fps_part(uint32_t slot, const char *name, float ms, uint32_t rgb);

#ifdef __cplusplus
}
#endif

#endif
