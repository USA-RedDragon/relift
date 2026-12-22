/**
 * @file framegen.h
 * @brief Frame generation (the `video.frame_generation` setting): frames the window presenter shows between two of
 * the game's own, made from the motion the game's frame handed relift's upscaler (place 1, upscale.h: its motion
 * vectors, or the camera's motion from depth). The game's own frames are shown unchanged; made frames are extra
 * presents on the game's own timeline. Private to the core.
 *
 * The capture side runs where the upscaler records (a guest layer's replay thread, on the core's device): one compute
 * pass writes a motion field per frame into a ring. The presenter's side makes the frames of a set from the frame
 * before, the new frame and the new frame's field (FidelityFX Frame Interpolation, ffxfi.h). Off, neither side
 * records anything.
 */
#ifndef RELIFT_CORE_FRAMEGEN_H
#define RELIFT_CORE_FRAMEGEN_H

#include <relift/framegen.h>
#include <relift/post.h>
#include <relift/upscale.h>

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/** @brief A copied display timeline entry; the platform callback owns its source. */
typedef struct { int64_t id, expected, deadline; } rl_fg_target;
/** @brief Only admit a transaction in the final refresh before its latch deadline. */
const rl_fg_target *rl_fg_target_for(const rl_fg_target *slots, size_t count, int64_t now, int64_t due);
/** @brief The successor of a layer's previous display time: the first refresh at or after `previous + period` whose latch
 * is still ahead, so the arrival phase inside a refresh cannot move a 30 Hz source between 3, 4 and 5 refreshes.
 * NULL while that latch is more than one refresh away (wait), or without a previous time. */
const rl_fg_target *rl_fg_target_after(const rl_fg_target *slots, size_t count, int64_t now, int64_t previous, int64_t period);

/** @brief Choices of `video.frame_generation`: off, auto, then 2x (index 2): the index is the count shown. */
enum { RL_FG_OFF, RL_FG_AUTO, RL_FG_CHOICES = 3 };

/** @brief Most frames a set can hold between two game frames (FidelityFX makes one: rl_fg_most). */
#define RL_FG_MADE_MAX 7u

/** @brief Game frames further apart than this (a load, a hitch) get no made frames. */
#define RL_FG_HITCH_NS 100000000ll

/** @brief Why the next FidelityFX dispatch has to seed its history from the previous picture. */
typedef enum rl_fg_break {
    RL_FG_CONTINUE, RL_FG_START, RL_FG_HITCH, RL_FG_NO_FIELD, RL_FG_SIZE, RL_FG_FAILED, RL_FG_SOURCE,
    RL_FG_MISSED, RL_FG_HUD, RL_FG_BREAKS
} rl_fg_break;

/** @brief A skip is not a reset: a run of skipped pairs leads to at most one re-seed. */
typedef struct rl_fg_history {
    uint64_t last;
    bool flow;
    rl_fg_break pending;
    uint32_t breaks[RL_FG_BREAKS];
} rl_fg_history;

/** @brief Classify the next pair and count one dispatch, not one per missing picture. */
rl_fg_break rl_fg_history_begin(rl_fg_history *h, uint64_t previous, bool flow);
/** @brief Record the last successful dispatch's input. */
void rl_fg_history_end(rl_fg_history *h, uint64_t current, bool flow);
/** @brief Keep the first cause of a gap until interpolation resumes. */
void rl_fg_history_skip(rl_fg_history *h, rl_fg_break why);
/** @brief Advance single-dispatch history; true when only the real frame should be presented. */
bool rl_fg_vendor_seed(rl_fg_history *h, uint64_t previous, uint64_t current, bool flow);

/** @brief video.frame_generation_method, independent of the cadence. */
enum { RL_FG_METHOD_AUTO, RL_FG_METHOD_FSR3, RL_FG_METHOD_DLSSG, RL_FG_METHOD_ADRENO, RL_FG_METHOD_FSR4 };

/**
 * @brief A camera in the form a vendor frame generator takes: the projection of the game's view-projection (clip y as
 * the game has it, depth 0 to 1, w the view depth), its inverse, and the move from this frame's clip space to the
 * frame before's and back.
 */
typedef struct rl_fg_camera {
    /** @brief Row major, clip = M * view position. */
    float view_to_clip[16], clip_to_view[16], clip_to_prev[16], prev_to_clip[16];
    float near_plane, far_plane, fov_y;
} rl_fg_camera;

/**
 * @brief Takes the projection out of vp (this frame's row major view-projection, jitter off; the view must be rigid)
 * and carries reproject (this clip space to the frame before's, rl_upscale_inputs.reproject) into depth 0 to 1
 * (depth_minus_one: the game's runs -1 to 1). False when vp is not a perspective or reproject is not invertible.
 */
bool rl_fg_camera_from(const float vp[16], const float reproject[16], bool depth_minus_one, rl_fg_camera *out);

/**
 * @brief What a vendor frame generator library gets per pair (reliftFgRecord). The first block is the FSR 4
 * generator's frame; a generator reads only the blocks it knows (appended, never moved).
 */
typedef struct rl_fg_vendor_frame {
    uint64_t cmd, color, depth, motion, output, id;
    uint32_t reset;
    float jitter_x, jitter_y, scale_x, scale_y, delta_ms, near_plane, far_plane, fov_y;
    /** @brief The real inputs: the game's depth as written (R32F), pixel-grid motion (RG16F), the frame before the
     * game's UI and the camera. */
    uint64_t real_depth, motion_uv, hudless;
    uint32_t flags;
    float view_to_clip[16], clip_to_view[16], clip_to_prev[16], prev_to_clip[16];
    /**
     * @brief For DLSS, color_format is the presentation slot's view format for color, hudless and output: RGBA
     * sRGB or UNORM even on a BGRA swapchain. These mutable images support the UNORM sibling view for storage.
     * A linear HUD-less scene can be encoded into an sRGB image and viewed as UNORM. FSR 4 always gets RGBA
     * UNORM color. motion_uv is in output pixels times mvec_scale (this frame's pixel + xy = where it was), at
     * the output size like real_depth.
     */
    int32_t color_format;
    uint32_t width, height;
    float mvec_scale_x, mvec_scale_y;
} rl_fg_vendor_frame;
enum { RL_FG_VF_DEPTH_INVERTED = 1, RL_FG_VF_CAMERA = 2, RL_FG_VF_HUDLESS = 4, RL_FG_VF_DEPTH = 8, RL_FG_VF_MOTION = 16 };

/** @brief FSR 3's presenter samples ten consecutive interpolation completion intervals, in ns. */
typedef struct rl_fg_pacer {
    int64_t last, history[10];
    unsigned next, count;
} rl_fg_pacer;

/** @brief Minimum spacing of both presents in a pair; zero until the window fills or on a hitch. */
int64_t rl_fg_interval(rl_fg_pacer *p, int64_t completed);

/** @brief Hint the source rate even before the OS switches to a compatible refresh mode. */
uint32_t rl_fg_source_hint(uint32_t hz, uint32_t shown, bool fixed);
/** @brief Earliest requested display time, allowing for rendering and composition. */
int64_t rl_fg_display_time(int64_t last, int64_t now, int64_t refresh, uint32_t hz);
/** @brief Refine a nominal refresh period from two completed display timestamps. */
int64_t rl_fg_observed_tick(int64_t nominal, int64_t previous, int64_t actual);
/** @brief Choose a display slot on a sampled Android timeline, or zero without a usable deadline. */
int64_t rl_fg_timeline_slot(int64_t last, int64_t now, int64_t refresh, uint32_t hz, int64_t display, int64_t deadline);
/** @brief Whether source timing avoids dropping pictures near a whole display divisor. */
bool rl_fg_near_divisor(int64_t frame, int64_t refresh, uint32_t shown);
/** @brief Next fixed-source slot, or zero for incompatible rates. Re-anchor after a missed period. */
int64_t rl_fg_source_slot(int64_t last, int64_t now, int64_t refresh, uint32_t hz);

/** @brief Host clock: variable refresh is ready-driven (0); fixed displays sample on vblanks. */
int64_t rl_fg_display_period(int64_t frame, int64_t refresh, uint32_t shown, bool variable);

/** @brief Evidence for variable refresh: a shown interval follows a non-vblank submission interval. */
bool rl_fg_tracks_ready(int64_t queued, int64_t shown, int64_t refresh);

/** @brief Fixed output period, or zero for an unknown rate or non-divisor input without interpolation. */
int64_t rl_fg_period(int64_t frame, int64_t refresh, uint32_t shown);

/** @brief Sample (now-gap, now] at a constant period, carrying the next sample across game frames.
 * Returns sample times on the source timeline and their fractional positions between the two inputs. */
uint32_t rl_fg_grid(int64_t *next, int64_t now, int64_t gap, int64_t period, int64_t *due, float *phase);

int64_t rl_fg_align(int64_t delay, int64_t due, int64_t flip, int64_t refresh, bool flips);

#define RL_FG_FIFO_WINDOW 9u

typedef struct rl_fg_fifo {
    int64_t gaps[RL_FG_FIFO_WINDOW], last, period, retry_at;
    unsigned cursor, count, slow, healthy;
    bool probing;
} rl_fg_fifo;

bool rl_fg_fifo_update(rl_fg_fifo *f, bool fifo, int64_t at, int64_t period);

/**
 * @brief How many frames a set shows for one game frame (its made frames plus the game's): the choice's count for
 * 2x; for auto, one for each refresh (refresh_ns, 0 for 60 Hz) the game frame (frame_ns, its smoothed time)
 * spans, rounded, at most 8; 1 (none made) for off, an unknown frame time or a game at or above the refresh.
 */
uint32_t rl_fg_shown(uint32_t choice, int64_t frame_ns, int64_t refresh_ns);

/** @brief Auto multiplier at the last measured frame rate, or zero before a frame. */
uint32_t rl_fg_auto_multiplier(void);

/**
 * @brief How much later than the game frame's own time a set is shown, so its first made frame is not due before the
 * game frame that it is made from came: frame_ns * made / shown.
 */
int64_t rl_fg_lead(int64_t frame_ns, uint32_t shown);

/**
 * @brief When each frame of a set of shown frames is due: frame k (the last one the game's) at its place between the
 * game frame before (last) and this one (now), (k + 1) / shown of the way, lead later.
 */
void rl_fg_dues(int64_t last, int64_t now, int64_t lead, uint32_t shown, int64_t *due);

/** @brief The smoothed game frame time: an eighth of the way to sample, samples clamped to 2 to 100 ms; 0 starts it. */
int64_t rl_fg_smooth(int64_t avg, int64_t sample);

/** @brief The most frames a set shows (its game frame included): 2, FidelityFX makes the frame half-way only. */
uint32_t rl_fg_most(void);

/** @brief rl_fg_make's field number for optical flow between the two frames, for frames with no field. */
#define RL_FG_FLOW UINT64_MAX

/** @brief Whether optical flow may stand in for a missing field (RELIFT_FG_FLOW=0 turns it off for an A/B). */
bool rl_fg_flow_allowed(void);
/**
 * @brief Whether a frame whose field is its scene alone (a still camera: no motion found) is a field for method,
 * made with zero motion, rather than left to optical flow (or skipped while the game gave motion lately).
 */
bool rl_fg_still_is_field(uint32_t method);
/** @brief A verified pre-UI scene without game or reconstructed vectors. */
bool rl_fg_scene_only(uint64_t number);

/** @brief A game frame for rl_fg_make: a VkImage in TRANSFER_SRC_OPTIMAL with SAMPLED usage, its format and size. */
typedef struct rl_fg_frame {
    uint64_t image;
    int32_t format;
    uint32_t width, height;
    uint64_t hud_field;
} rl_fg_frame;

/**
 * @brief Records into cmd (device's, the presenter's, after its fence) the made frames k = 0..made-1 at times
 * phase[k] (NULL: (k + 1) / (made + 1)) between prev and cur using cur's field. out[k] receives each image, of cur's
 * format and size, in TRANSFER_SRC_OPTIMAL; prev and cur end where they started. False when nothing was recorded (the
 * field is gone or for a camera cut, another device, sizes that do not match, no memory): show the game's frame alone.
 */
bool rl_fg_make(const rl_post_device *device, uint64_t cmd, uint64_t field, const rl_fg_frame *prev,
                const rl_fg_frame *cur, uint32_t made, const float *phase, uint64_t out[RL_FG_MADE_MAX]);

/**
 * @brief Notes a present for the stats line: made (true) or the game's, when it was due and when it was queued
 * (rl_clock_ns). Every 5 s logs presents a second, made and game frames, sets made and skipped, the interval between
 * presents (p50, p90, p99) and the share queued within 1 ms of due.
 */
void rl_fg_note_present(bool made, int64_t due, int64_t queued);

/** @brief Notes a game frame that got no made frames, and why (for the stats line). */
void rl_fg_note_skip(rl_fg_break why);

/**
 * @brief Makes frame generation's pipelines on d now, ahead of the first capture: building them there stalled the game
 * for that frame (about half a second on MoltenVK), so the first made frame was skipped as after a hitch.
 */
void rl_fg_prepare(const rl_post_device *d);

/** @brief Frees everything (the device must be idle); the next capture starts again. For tests and shutdown. */
void rl_fg_reset(void);

#endif
