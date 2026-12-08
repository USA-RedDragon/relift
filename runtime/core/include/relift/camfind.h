/**
 * @file camfind.h
 * @brief Finding a game's scene camera without a mod (generic, any guest GPU layer): which 4x4 in the constants the
 * scene's draws read is the view-projection, checked by reprojecting depth into the frame before. A guest layer feeds
 * the candidates it sees and a small grid of depth samples per frame; the core keeps the choice. Pure CPU; the layer
 * reads the depth samples back a frame late.
 */
#ifndef RELIFT_CAMFIND_H
#define RELIFT_CAMFIND_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The depth sample grid's size: samples at the centres of a W x H grid over the scene target. */
#define RL_CAMFIND_W 64u
#define RL_CAMFIND_H 36u

/** @brief Clip conventions a candidate is read with (bits). */
enum {
    /** @brief Clip y points up the picture (NVN's and OpenGL's default). */
    RL_CAMFIND_Y_UP = 1u << 0,
    /** @brief Clip depth runs from -1 to 1 for the depth image's 0 to 1. */
    RL_CAMFIND_DEPTH_MINUS_ONE = 1u << 1,
    /** @brief The 16 floats are column major (clip = M^T * position as stored). */
    RL_CAMFIND_COLUMN_MAJOR = 1u << 2,
};

/**
 * @brief Whether m (16 floats as stored) read with layout flags is a perspective transform: finite, not singular, and
 * its w row not (0, 0, 0, 1).
 */
RL_RUNTIME_API bool rl_camfind_perspective(const float m[16], uint32_t flags);

/** @brief m as a row major matrix (clip = M * position) under flags' layout bit. */
RL_RUNTIME_API void rl_camfind_row_major(const float m[16], uint32_t flags, float out[16]);

/**
 * @brief How well cur and prev (the candidate's 16 floats this frame and the frame before, as stored) take this
 * frame's depth samples (cur_depth, W x H, depth image values) to the frame before's (prev_depth): the share of the
 * samples that land in the picture and whose reprojected depth matches the frame before's, read bilinearly between its
 * samples, within tol (in depth units),
 * from 0 to 1; with no candidate (cur NULL: the identity) the share for a camera that did not move. -1 when fewer than
 * a quarter of the samples land in the picture or a matrix is not invertible.
 */
RL_RUNTIME_API double rl_camfind_score(const float *cur, const float *prev, uint32_t flags, const float *cur_depth,
                                       const float *prev_depth, float tol);

/**
 * @brief As rl_camfind_score, but a sample holds when its reprojected depth lies within the range of the frame
 * before's four samples around where it lands (widened by tol), not only near their bilinear blend. A camera that
 * moves a fraction of a sample spacing lands every sample between the frame before's, where the blend misses a
 * curved or stepped surface by far more than tol (Pokemon Scarlet's full-speed pan: 0.47-0.55 bilinear against 0.92-0.94
 * within range). Weaker at telling a camera from others, so it only judges whether a camera already found still holds.
 */
/**
 * @brief Whether a found camera still holds, from its rl_camfind_hold_score (held) and a still camera's (still): over
 * RL_CAMFIND_HOLD_MIN, and either the picture barely moved (still at least RL_CAMFIND_HOLD_STILL: a nearly still frame
 * is no evidence against it) or it beats a still camera by RL_CAMFIND_HOLD_MARGIN. A camera the game stopped updating
 * (a cut to another camera) scores what a still camera does, so a moving picture drops it.
 */
#define RL_CAMFIND_HOLD_MIN 0.88
#define RL_CAMFIND_HOLD_STILL 0.95
#define RL_CAMFIND_HOLD_MARGIN 0.03
RL_RUNTIME_API bool rl_camfind_holds(double held, double still);

RL_RUNTIME_API double rl_camfind_hold_score(const float *cur, const float *prev, uint32_t flags, const float *cur_depth,
                                            const float *prev_depth, float tol);

#ifdef __cplusplus
}
#endif

#endif
