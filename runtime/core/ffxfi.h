/**
 * @file ffxfi.h
 * @brief AMD FidelityFX Frame Interpolation with FidelityFX Optical Flow (FSR 3.1.4, MIT; provenance in
 * runtime/third_party/ffxfi), ported to the runtime's Vulkan calls (ffx.h). Private to the core.
 *
 * Per game frame: rl_ffxfi_prepare with that frame's depth and motion vectors (at the upscaler call), then
 * rl_ffxfi_dispatch with that frame's final colour, which makes the frame half-way between the colour of the
 * previous dispatch and this one. Every image is in the general layout.
 */
#ifndef RELIFT_CORE_FFXFI_H
#define RELIFT_CORE_FFXFI_H

#include <relift/post.h>
#include <relift/upscale.h>

#include <stdbool.h>
#include <stdint.h>

typedef struct rl_ffxfi rl_ffxfi;

/** @brief One game frame's depth and motion, as the upscaler call gives them. */
typedef struct rl_ffxfi_prepare_in {
    /** @brief Depth and motion vector views (render size); motion points to where a pixel was the frame before. */
    rl_upscale_image depth, motion;
    /** @brief The render size (the part of depth and motion drawn this frame). */
    uint32_t render_w, render_h;
    /** @brief The display size the frames are made at. */
    uint32_t display_w, display_h;
    /** @brief Motion vector scale (to pixels of the motion's own size), and its flags. */
    float motion_scale[2];
    bool motion_display_size, motion_jittered, depth_inverted;
    /** @brief The projection's jitter in render pixels. */
    float jitter[2];
} rl_ffxfi_prepare_in;

/** @brief The colour of one game frame and where the made frame goes. */
typedef struct rl_ffxfi_frame_in {
    /** @brief The final frame (display size, sampled; image and format filled). */
    rl_upscale_image color;
    /** @brief The same frame before its HUD was drawn, or a zero handle when the game has none. */
    rl_upscale_image hudless;
    /** @brief The HUD-less image was encoded from linear into an sRGB byte image. */
    bool hudless_encoded;
    /** @brief Optional premultiplied linear UI view, composited over the interpolated scene. */
    uint64_t ui;
    uint64_t alternate_ui;
    rl_upscale_image alternate_out;
    /**
     * @brief The frame before (its HUD-less one when hudless is given), or a zero handle: then the colour of the
     * previous dispatch, kept in a copy.
     */
    rl_upscale_image previous;
    /** @brief The part of the display the game's frame covers (letterbox excluded); zero size for all of it. */
    uint32_t rect_x, rect_y, rect_w, rect_h;
    /** @brief The made frame's storage view (display size). */
    rl_upscale_image out;
    /** @brief The camera (near and far plane distances, vertical field of view in radians). */
    float camera_near, camera_far, fov_y;
    /** @brief Milliseconds since the previous game frame. */
    float frame_ms;
    /** @brief Whether this frame starts over (a cut): nothing is interpolated into it. */
    bool reset;
    /** @brief Whether the game's motion is absent (a zero field): the flow's colour is trusted over it everywhere. */
    bool optical_flow_only;
    /**
     * @brief Whether the motion handed to rl_ffxfi_prepare is an estimate (relift's camera before it is trusted): after
     * optical flow, each pixel keeps the estimate or takes the flow's vector, whichever lands on the colour closer to
     * this frame's. If the frame error exceeds the flow's or a fixed bound, only flow vectors are used.
     * Needs optical flow; ignored for a reset dispatch.
     */
    bool gate_camera;
} rl_ffxfi_frame_in;

/** @brief A new interpolator on d, or NULL (logged) when the device lacks what its passes need. */
rl_ffxfi *rl_ffxfi_new(const rl_post_device *d);

/** @brief Records the frame's preparation (dilated depth and motion, previous depth) into cmd. */
bool rl_ffxfi_prepare(rl_ffxfi *f, uint64_t cmd, const rl_ffxfi_prepare_in *in);

/**
 * @brief Records optical flow on in's colour and the frame between the previous dispatch's colour and in's into
 * in->out. False when nothing was recorded (no preparation for this frame's size, or out of descriptor sets).
 */
bool rl_ffxfi_dispatch(rl_ffxfi *f, uint64_t cmd, const rl_ffxfi_frame_in *in);

/**
 * @brief Whether f runs optical flow: its search needs 32 or 64 wide subgroups with arithmetic. Without it frames are
 * made from the game's motion alone (the flow field stays zero).
 */
bool rl_ffxfi_has_optical_flow(const rl_ffxfi *f);

/** @brief Frees the descriptor sets of recorded frames once their command buffers finished. */
void rl_ffxfi_retire(rl_ffxfi *f);

/** @brief Frees f. */
void rl_ffxfi_free(rl_ffxfi *f);

#endif
