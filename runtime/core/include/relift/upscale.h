/**
 * @file upscale.h
 * @brief The upscaler stage: one implementation for the two places a picture is upscaled. Place 1 is inside the
 * game's frame, where the game asks its GPU driver for an upscaler (a GPU driver's DLSS calls): the stage
 * writes the game's output texture and the game's UI and post effects run after it. Place 2 is the window pipeline
 * ahead of anti-aliasing (post.h), for every guest, with only the picture to work from.
 *
 * A stage records compute work into the caller's command buffer on the caller's Vulkan device. Inputs are image
 * views in VK_IMAGE_LAYOUT_GENERAL that the stage samples; the output is a storage view it writes. The caller puts
 * the barriers before and after. Every choice but RL_UPSCALE_GAME changes the picture from the console's.
 */
#ifndef RELIFT_UPSCALE_H
#define RELIFT_UPSCALE_H

#define RL_HAS_SGSR2 1

#include <relift/abi_core.h>
#include <relift/post.h>
#include <relift/scene_upscale.h>

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Choices of the runtime's `picture.upscaler` setting, as rl_setting_enum returns them. RL_UPSCALE_AUTO is
 * resolved per place by rl_upscale_resolve; RL_UPSCALE_GAME runs the game's own upscaler; RL_UPSCALE_OFF copies the
 * picture at its own size where a stage must write an output, and adds no stage in the window.
 */
enum {
    RL_UPSCALE_AUTO,
    RL_UPSCALE_GAME,
    RL_UPSCALE_OFF,
    RL_UPSCALE_NEAREST,
    RL_UPSCALE_BILINEAR,
    RL_UPSCALE_SHARP_BILINEAR,
    RL_UPSCALE_LANCZOS,
    RL_UPSCALE_FSR1,
    RL_UPSCALE_FSR2,
    RL_UPSCALE_FSR3,
    RL_UPSCALE_TAA,
    RL_UPSCALE_DLSS,
    RL_UPSCALE_FSR4,
    RL_UPSCALE_XESS,
    RL_UPSCALE_NIS,
    RL_UPSCALE_SGSR,
    RL_UPSCALE_SGSR2,
    RL_UPSCALE_ASR,
    RL_UPSCALE_METALFX_SPATIAL,
    RL_UPSCALE_METALFX_TEMPORAL,
    RL_UPSCALE_SMAA_T2X,
    RL_UPSCALE_CHOICES
};

/**
 * @brief The texture LOD bias a temporal upscaler adds to the samplers a game biases below 0, for a render share
 * (the 3D's height over the console's, 1.0 = the console's size). The game draws at 3/4 of its output and biases
 * world samplers by -0.5 for that, so an upscaler drawing from another share adds log2(share / 0.75): DLSS one mip
 * step finer on top (NVIDIA's guide), FSR 2 and 3 only below 75% (0 at 75% and above). 0 for choices that are not
 * temporal, for TAA and for a share that is not positive.
 */
RL_RUNTIME_API float rl_upscale_lod_bias_share(uint32_t choice, float share);

/** @brief The temporal choice that runs where DLSS does not: one that runs on every GPU. */
#define RL_UPSCALE_FALLBACK_TEMPORAL RL_UPSCALE_FSR2

/** @brief How a stage reaches its pictures. */
enum {
    /** @brief Image views: a sampled input and a storage output (needs shaderStorageImageWriteWithoutFormat). */
    RL_UPSCALE_IMAGES,
    /** @brief VkBuffers of one RGBA8 word per pixel, red in the low byte, rows packed (the window pipeline's). */
    RL_UPSCALE_BUFFERS
};

/** @brief One picture of the stage: a VkImageView (or a VkBuffer for an RL_UPSCALE_BUFFERS stage) and its size. */
typedef struct rl_upscale_image {
    /** @brief The handle, 0 for none. */
    uint64_t handle;
    /** @brief The size of the whole image or buffer picture, in pixels. */
    uint32_t width, height;
    /**
     * @brief For a view: the VkImage it views (0 when the caller does not give it), the view's VkFormat, and the
     * level and layer it shows. Choices that hand pictures to a vendor library (DLSS) need them.
     */
    uint64_t image;
    int32_t format;
    uint32_t level, layer;
} rl_upscale_image;

/** @brief A rectangle of a picture, in pixels. */
typedef struct rl_upscale_rect {
    uint32_t x, y, width, height;
} rl_upscale_rect;

/**
 * @brief What a stage reads and writes. Place 1 fills it from the game's upscaler parameters; place 2 sets color, out
 * and the rectangles only, and a temporal choice uses its spatial sibling there (rl_upscale_spatial).
 */
typedef struct rl_upscale_inputs {
    /** @brief The rendered picture, at render size. */
    rl_upscale_image color;
    /** @brief Color holds linear values above 1 (an HDR target). */
    bool hdr;
    /** @brief Depth at render size, or none; inverted: 1 is near. */
    rl_upscale_image depth;
    /**
     * @brief For camera_motion: the part of depth that covers in, when the game resolved a scene drawn at another
     * size into color (its dynamic resolution); width 0 means in itself. The camera motion pass then also gives a
     * depth at in's size.
     */
    rl_upscale_rect depth_rect;
    /** Optional visible geometry: previous minus current NDC, fragment depth, validity, in depth coordinates. */
    rl_upscale_image geometry_motion;
    bool depth_inverted;
    /** @brief Motion vectors, or none; at display size instead of render size; with the jitter in them; their scale
     * to pixels (x, y). */
    rl_upscale_image motion;
    bool motion_display_size;
    bool motion_jittered;
    /** @brief The guest layer has already handed this field to frame generation and supplies its own pre-UI scene. */
    bool motion_captured;
    float motion_scale[2];
    /** @brief A 1x1 exposure image, or none; the pre-exposure the color was multiplied by (1 for none). */
    rl_upscale_image exposure;
    float pre_exposure;
    /** @brief The stage works the exposure out itself (no exposure image). */
    bool auto_exposure;
    /** @brief The projection's jitter this frame, in render pixels (x, y). */
    float jitter[2];
    /** @brief The history is not valid this frame (a camera cut). */
    bool reset;
    /** @brief The part of color read and the part of out written. */
    rl_upscale_rect in, out_rect;
    /** @brief Sharpening from 0 (none) to 1, for choices that sharpen. */
    float sharpness;
    /** @brief A mask of pixels whose history should count less (the game's reactive or bias mask), or none. */
    rl_upscale_image reactive;
    /** @brief The picture written, at display size. */
    rl_upscale_image out;
    /**
     * @brief For a game that writes no motion vectors: with depth and no motion image, a temporal choice makes the
     * camera's own from depth (each pixel's point taken back through the frame before's camera). Only what the
     * camera's move moves gets its motion: an object that moves by itself gets the motion of what is behind it.
     * With a motion image already supplied, this marks a camera-derived field: keep it, and let FSR 3 use
     * differences in luma to find pixels where the camera alone cannot explain the change.
     */
    bool camera_motion;
    /**
     * @brief This frame's clip space, jitter taken off, to the frame before's (row major: clip = M * position), for
     * camera_motion; ignored when reset is set.
     */
    float reproject[16];
    /**
     * @brief This frame's row major view-projection with its jitter taken off, when the layer knows it (the camera it
     * found); frame generation hands it, with reproject, to a vendor generator that wants the real camera.
     */
    bool has_view_proj;
    float view_proj[16];
    /** @brief The game's clip y points up the picture (OpenGL's and NVN's), for camera_motion. */
    bool clip_y_up;
    /** @brief The game's clip depth runs from -1 to 1 for the depth image's 0 to 1 (NVN's default), for camera_motion. */
    bool depth_minus_one;
    /**
     * @brief How color encodes the picture (RL_UPSCALE_TRANSFER_*). Linear is unchanged. SQRT is decoded after
     * upscaling; SRGB is decoded before upscaling and encoded again for the native UI attachment.
     */
    uint32_t color_transfer;
    /** @brief Positive physical clip distances in scene units and vertical field of view in radians; zero if unknown. */
    float camera_near, camera_far, camera_fov;
    /** @brief Source frame duration in milliseconds, zero if unknown. */
    float frame_ms;
    /** @brief Luma high-pass from the replaced pass, applied in linear colour after square-root decode. Zero: none. */
    float scene_detail;
    /** @brief Square output tile size in pixels for the high-pass stencil. Zero: clamp only at the image edges. */
    uint32_t scene_tile;
} rl_upscale_inputs;


/**
 * @brief The reprojection camera_motion takes: previous * inverse(current), both row major view-projections without
 * their jitter, into out (row major). False when either is not finite, current is singular, or the result does not
 * fit in floats; out is then the identity.
 */
RL_RUNTIME_API bool rl_upscale_reprojection(const float current[16], const float previous[16], float out[16]);

/**
 * @brief Takes a jitter out of the row major matrix m (a projection or view-projection): the content shift ndc (x
 * right and y down the picture, rl_jitter's ndc) comes off its first two rows, times its w row. clip_y_up: the
 * matrix's clip y points up the picture.
 */
RL_RUNTIME_API void rl_upscale_unjitter(float m[16], const float ndc[2], bool clip_y_up);

/**
 * @brief The frame before's view-projection for one object that moved (relift-made motion vectors): previous *
 * previous_model * inverse(model), in double, into out (row major 4x4); the models are row major 3x4 affine
 * (object to world). A program computing previous clip = out * model * position then gets previous * previous_model *
 * position, the object's own motion. False (out = previous) when model is not invertible or a value is not finite.
 */
RL_RUNTIME_API bool rl_upscale_object_previous(const float previous[16], const float previous_model[12],
                                              const float model[12], float out[16]);

/** @brief A stage started on one device for one choice. */
typedef struct rl_upscaler rl_upscaler;

#define RL_HAS_ASR 1

/** @brief The `picture.upscaler` value names, in choice order. */
RL_RUNTIME_API const char *rl_upscale_name(uint32_t choice);

/** @brief Whether this build has the named stage; device and game support are checked separately. */
RL_RUNTIME_API bool rl_upscale_built(uint32_t choice);

/**
 * @brief The choice that stands in for choice where only the picture is known (place 2): itself for a spatial one, no
 * stage (RL_UPSCALE_OFF) for auto and game.
 */
RL_RUNTIME_API uint32_t rl_upscale_spatial(uint32_t choice);

/** @brief Whether choice is temporal: it reads depth, motion vectors and the jitter, and keeps a history. */
RL_RUNTIME_API bool rl_upscale_temporal(uint32_t choice);

/**
 * @brief The choice auto runs in the frame on a GPU of VkPhysicalDeviceType device_type and PCI vendor vendor_id:
 * relift's TAA (with its sharpening) on anything but a discrete GPU, and on Arm, Qualcomm, Apple and Intel
 * integrated GPUs whatever type they report, since it costs a third of FSR 2; on a discrete GPU DLSS where
 * dlss_runs, else FSR 2. why gets a short reason for the log.
 */
RL_RUNTIME_API uint32_t rl_upscale_pick(int32_t device_type, uint32_t vendor_id, bool dlss_runs, const char **why);

/** @brief The choice u runs: what it was made for, or what it fell back to (auto's pick, DLSS's fallback). */
RL_RUNTIME_API uint32_t rl_upscaler_choice(const rl_upscaler *u);

#define RL_UPSCALE_VENDOR_STATUS 1
/** @brief Last successfully recorded in-frame choice, including fallback. AUTO until a frame is recorded. */
RL_RUNTIME_API uint32_t rl_upscale_effective(void);
/** @brief Probe result for XeSS and FSR 4 on the active Vulkan device. Other choices pass through.
 * On failure why receives a menu-ready reason. Does not load a library or create a device on the UI thread. */
RL_RUNTIME_API bool rl_upscale_available(uint32_t choice, char *why, size_t size);

/** @brief The settings notice for an unavailable explicit choice while its replacement is active, else NULL. */
RL_RUNTIME_API const char *rl_upscale_fallback_notice(uint32_t choice);


/**
 * @brief The device extensions the upscaler stage needs enabled on a device of PCI vendor vendor_id, for the
 * picture.upscaler setting as it is: the ones NVIDIA's NGX library asks for when the choice may be DLSS and the
 * driver's NGX library is installed, else none. *names stays valid while the runtime runs.
 */
RL_RUNTIME_API uint32_t rl_upscale_device_extensions(uint32_t vendor_id, const char *const **names);

/**
 * @brief The choice that runs for choice: in_frame for place 1, where game_ok says whether the game's own upscaler
 * can run on this device. RL_UPSCALE_AUTO is the game's own where it can run, else RL_UPSCALE_AUTO itself in the
 * frame (rl_upscaler_new picks for the device with rl_upscale_pick); in the window it is rl_upscale_spatial(choice).
 */
RL_RUNTIME_API uint32_t rl_upscale_resolve(uint32_t choice, bool in_frame, bool game_ok);

/** @brief The in-frame stage requested by a native AA option, or RL_UPSCALE_OFF for window AA. */
RL_RUNTIME_API uint32_t rl_upscale_native_aa(uint32_t aa);

/** @brief Stage most recently selected by Auto, or AUTO before its first selection. */
RL_RUNTIME_API uint32_t rl_upscale_auto_stage(void);

/** @brief Says a guest upscales inside its frame (place 1), so the window adds no upscaler stage of its own. */
RL_RUNTIME_API void rl_upscale_in_frame(void);
RL_RUNTIME_API void rl_upscale_set_in_frame(bool active);

/** @brief Adds or removes a live guest upscaler network without disengaging the window upscaler. */
RL_RUNTIME_API void rl_upscale_network_ref(bool added);

/** @brief Whether the guest can use an in-frame network, which may not have evaluated yet. */
RL_RUNTIME_API bool rl_upscale_has_network(void);

/** @brief Whether rl_upscale_in_frame was called. */
RL_RUNTIME_API bool rl_upscale_window_off(void);

/**
 * @brief Starts choice (a relift-written spatial choice) on device for pictures reached as kind (RL_UPSCALE_IMAGES or
 * RL_UPSCALE_BUFFERS); NULL when it cannot (the log says why). Any thread; one stage is used by one thread at a time.
 */
RL_RUNTIME_API rl_upscaler *rl_upscaler_new(const rl_post_device *device, uint32_t choice, uint32_t kind);

/**
 * @brief Records the stage into cmd (a VkCommandBuffer being recorded): reads in->color over in->in and writes every
 * pixel of in->out over in->out_rect. False when it recorded nothing: bad sizes, or every descriptor set is in use
 * (retire, after the GPU has finished what was recorded, and record again).
 */
RL_RUNTIME_API bool rl_upscaler_record(rl_upscaler *u, uint64_t cmd, const rl_upscale_inputs *in);

/** @brief Says the GPU has finished everything recorded so far, so the stage may reuse what those records held. */
RL_RUNTIME_API void rl_upscaler_retire(rl_upscaler *u);

/** @brief The batch slots a stage keeps descriptor pools for (rl_upscaler_slot). */
#define RL_UPSCALE_SLOTS 16u

/**
 * @brief The records that follow go into the batch of slot (below RL_UPSCALE_SLOTS), whose descriptor pools hold their sets. A caller
 * that keeps several batches in flight selects the slot it records and retires slots one by one (rl_upscaler_retire_slot);
 * a caller with one batch at a time never needs either.
 */
RL_RUNTIME_API void rl_upscaler_slot(rl_upscaler *u, uint32_t slot);

/**
 * @brief The GPU has finished the batch of slot: the stage reuses what that batch's records held and nothing else.
 * (Frame generation's captures are retired apart from it, by the caller that records them: framegen.h.)
 */
RL_RUNTIME_API void rl_upscaler_retire_slot(rl_upscaler *u, uint32_t slot);

/** @brief Frees the stage (the device must be idle for it); NULL does nothing. */
RL_RUNTIME_API void rl_upscaler_free(rl_upscaler *u);

/** @brief The input pixels per output pixel (step) and output pixels per input pixel (ratio) of in to out, x and y. */
RL_RUNTIME_API void rl_upscale_steps(const rl_upscale_rect *in, const rl_upscale_rect *out, float step[2],
                                     float ratio[2]);

/**
 * @brief The point of the input (src: x, y in the input's pixels) that the output rectangle's pixel x, y (its center)
 * samples: the mapping every relift-written choice uses, for tests.
 */
RL_RUNTIME_API void rl_upscale_map(const rl_upscale_rect *in, const rl_upscale_rect *out, uint32_t x, uint32_t y,
                                   float src[2]);

#endif
