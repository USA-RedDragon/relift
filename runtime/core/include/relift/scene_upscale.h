/**
 * @file scene_upscale.h
 * @brief A game's own upscale replaced by relift's upscaler stage (relift/upscale.h), for a game that does not call an
 * upscaler relift can take over (place 1) but upscales its scene with a pass of its own: a mod describes the pass and
 * where the scene's camera is, and the guest layer runs the player's `picture.upscaler` choice in its place, with the
 * camera jitter of relift/jitter.h, depth, and the camera's motion vectors.
 *
 * The description is the game-specific half; everything else (the stages, the jitter sequence, the motion pass) is the
 * runtime's, the same for every game. A mod asks for it from a hook it runs every frame (rl_scene_upscale_ask); the ask
 * lapses 30 guest frames after the last one, so a mod setting that stops asking gives the game its own pass back.
 */
#ifndef RELIFT_SCENE_UPSCALE_H
#define RELIFT_SCENE_UPSCALE_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The color transfers of rl_upscale_inputs::color_transfer (relift/upscale.h) and rl_scene_upscale. */
enum {
    /** @brief color is the picture itself. */
    RL_UPSCALE_TRANSFER_LINEAR,
    /** @brief color is the square root of the picture (a perceptual encoding some games give their own upscale). */
    RL_UPSCALE_TRANSFER_SQRT,
    /** @brief Raw sRGB bytes via UNORM views: linearize before upscaling and encode again before UI blending. */
    RL_UPSCALE_TRANSFER_SRGB,
    RL_UPSCALE_TRANSFERS
};

/** @brief Where a game's scene draws keep their camera: a uniform bank of one program stage, and offsets in it. */
typedef struct rl_scene_camera {
    /** @brief The program stage (0 vertex) and the uniform bank (constant buffer slot) that hold the camera. */
    uint32_t stage, bank;
    /** @brief Byte offset of the view-projection (row major 4x4 floats, clip = M * position). */
    uint32_t view_projection;
    /**
     * @brief Byte offset of the projection (row major 4x4 floats) the view-projection was made from: its w row must be
     * (0, 0, -1, 0) for a draw to count as the scene's, and its third column holds the jitter the mod added (the game's
     * own projection is centred, P[0][2] = P[1][2] = 0).
     */
    uint32_t projection;
    /** @brief Byte offset of the render target's size as two floats (width, height): a draw counts only when it matches. */
    uint32_t target_size;
} rl_scene_camera;

/** @brief The game's upscale pass and what the stage needs to replace it. */
typedef struct rl_scene_upscale {
    /**
     * @brief The pass: the start of its compute program's key (lowercase hex, at least 8 characters), or several
     * separated by commas (a game with one pass per render share), or "*": by its shape, any compute dispatch that
     * samples one texture of the scene camera's target size and writes one larger image (a game with a network per
     * render share, whatever their keys).
     */
    char program[128];
    /** @brief Which of the pass's bound textures is the picture it upscales, and which bound image it writes, in bind order. */
    uint32_t color_texture, out_image;
    /** @brief How the picture is encoded (RL_UPSCALE_TRANSFER_*, relift/upscale.h). */
    uint32_t color_transfer;
    /** @brief The camera of the scene's draws (the largest target in the frame drawn with it wins). */
    rl_scene_camera camera;
    /** @brief The game's clip space: y points up the picture; depth runs from -1 to 1. */
    bool clip_y_up, depth_minus_one;
    /**
     * @brief The share of each side the game draws its scene at for its own pass, whose samplers it biased for that
     * share (0.75 for 3/4); 0: unknown, and relift adds no texture LOD bias (rl_upscale_lod_bias).
     */
    float game_share;
    /**
     * @brief Optional linear luma stencil fused into a square-root upscale pass. Only the program with this
     * 16-digit key prefix applies it. The coefficient is a float at detail_offset bytes in compute push slot 0;
     * detail_tile is the side of the output tile the neighbours are clamped to (zero for the whole picture).
     */
    char detail_program[17];
    uint32_t detail_offset, detail_tile;
} rl_scene_upscale;

/**
 * @brief The texture LOD bias a temporal upscaler adds to the samplers a game already biases below 0, for upscaler
 * choice drawing at share of each side where the game drew at game_share: DLSS log2(share / game_share) - 1 (its
 * guide: the output's detail and one mip finer, which it resolves over frames; 1 is native); FSR 2, FSR 3 and TAA
 * log2(share / game_share) below game_share, else 0; 0 for every other choice or an unknown share. Pure.
 */
RL_RUNTIME_API float rl_upscale_lod_bias_for(uint32_t choice, float share, float game_share);

/**
 * @brief The bias rl_upscale_lod_bias_for gives now: the scene upscale asked for (with its game_share), a temporal
 * upscaler taking it (relift/jitter.h), `picture.upscaler` and `picture.upscale_quality` (its share, else the game's).
 */
RL_RUNTIME_API float rl_upscale_lod_bias(void);

/**
 * @brief Asks the guest layer to replace the pass d describes, from this frame on (copied). Cheap when d is the one
 * asked for last: a mod may call it from a hook every frame. Lock-free.
 */
RL_RUNTIME_API void rl_scene_upscale_ask(const rl_scene_upscale *d);

/** @brief The description asked for within the last 30 guest frames, into *out; false when none. Lock-free. */
RL_RUNTIME_API bool rl_scene_upscale_asked(rl_scene_upscale *out);

/** @brief Forgets the ask at once (a guest layer's reset, tests). */
RL_RUNTIME_API void rl_scene_upscale_drop(void);

#ifdef __cplusplus
}
#endif

#endif
