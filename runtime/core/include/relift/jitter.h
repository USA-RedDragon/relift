/**
 * @file jitter.h
 * @brief The temporal upscaler's camera jitter, for games that do not jitter their own projection.
 *
 * A temporal upscaler (FSR 2, FSR 3, DLSS, relift's TAA) resolves detail finer than a render pixel from frames whose
 * camera moved by a different fraction of a pixel each time. A game that calls an upscaler moves its camera so itself;
 * a game with no temporal upscaler of its own does not, and its mod adds the move: before the game hands its scene's
 * projection to the GPU, the mod asks rl_jitter_now for this frame's offset and shifts the projection by it. The stage
 * that upscales the game's picture says, each frame it runs, that it takes the jitter (rl_jitter_offer), so without a
 * temporal upscaler the mod gets none and the picture stays the console's.
 *
 * The offsets normally use the Halton (2, 3) sequence over rl_jitter_phases frames. SMAA T2x instead requests
 * the two diagonal quarter-pixel offsets from SMAA.hlsl (Y down in the input image).
 * Units: render pixels, x to the right of the picture and y down it, each in [-0.5, 0.5): the picture's content moves by
 * that much, which is what rl_upscale_inputs::jitter says to the upscaler.
 */
#ifndef RELIFT_JITTER_H
#define RELIFT_JITTER_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One frame's jitter. */
typedef struct rl_jitter {
    /** @brief The offset in render pixels, x right and y down. */
    float pixels[2];
    /**
     * @brief The same in normalized device coordinates (2 across the picture), x right and y down: a clip space with
     * y up (OpenGL's, NVN's default) moves by (ndc[0], -ndc[1]) times w.
     */
    float ndc[2];
    /** @brief The render size the offset is for. */
    uint32_t width, height;
    /** @brief The sequence's length. */
    uint32_t phases;
} rl_jitter;

/** @brief The radical inverse of index in base: the index-th value of the Halton sequence, in [0, 1). */
RL_RUNTIME_API float rl_jitter_halton(uint32_t index, uint32_t base);

/**
 * @brief The offset of frame frame in a sequence of phases frames, in pixels, each in [-0.5, 0.5): Halton (2, 3) from
 * its second value (the first, 0, would start every round on the pixel's corner).
 */
RL_RUNTIME_API void rl_jitter_pixels(uint64_t frame, uint32_t phases, float out[2]);

/**
 * @brief How many frames the sequence takes for a render size rw x rh upscaled to ow x oh: 8 times the output pixels
 * per render pixel, so each output pixel gets about 8 samples; 8 at least (no upscale), 64 at most.
 */
RL_RUNTIME_API uint32_t rl_jitter_phases(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh);

/**
 * @brief Says a temporal upscaler takes the game's jittered picture: render size rw x rh, output ow x oh. The stage
 * calls it on every frame it upscales; rl_jitter_now answers for 30 guest frames after the last call.
 */
RL_RUNTIME_API void rl_jitter_offer(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh);

/** @brief Takes the offer back at once (the stage stopped, or the player chose an upscaler that is not temporal). */
RL_RUNTIME_API void rl_jitter_withdraw(void);

/**
 * @brief This frame's jitter (the frame the guest presents next, rl_frame_count): true and *out filled while a
 * temporal upscaler takes the game's picture; false and *out zero otherwise. Every call in one frame gets the same
 * offset. Lock-free: a mod's hook may call it for every view it draws.
 */
RL_RUNTIME_API bool rl_jitter_now(rl_jitter *out);

#ifdef __cplusplus
}
#endif

#endif
