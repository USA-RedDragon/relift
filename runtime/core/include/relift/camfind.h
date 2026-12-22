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
RL_RUNTIME_API double rl_camfind_score_sparse(const float *cur, const float *prev, uint32_t flags,
                                              const float *cur_depth, const float *prev_depth, float tol);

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

/**
 * @brief Whether m (as stored, flags' layout) is the same kind of camera as ref, the matrix the camera was found
 * with: both finite perspectives (rl_camfind_perspective) whose view part is rigid (the two image rows, taken apart
 * from the depth direction, are orthogonal) and whose projection has the same shape: aspect ratio, image centre and
 * depth row (near, far, reversed or not) within RL_CAMFIND_KIND_TOL. The focal length may change: a zoom is the same
 * camera (Scarlet's battle intro narrows it 2.7 times and eases back). A found camera holds while the bank slot the
 * scene's draws read carries this kind; anything else written there (a model or UI matrix, another projection, a
 * transposed layout) is a cut and the search runs again. Judged from the matrix only, never from depth scores, which
 * objects moving on their own pull down while the camera is right.
 */
RL_RUNTIME_API bool rl_camfind_same_kind(const float m[16], const float ref[16], uint32_t flags);

/**
 * @brief NULL when m is the same kind of camera as ref (rl_camfind_same_kind), else the first thing that differs:
 * "not a finite perspective", "not a rigid view", "aspect", "image centre" or "depth row". For the log line that says why
 * a found camera was dropped.
 */
/**
 * @brief Whether m's projection fits an image of w by h pixels: the x focal length over the y focal length (the rows'
 * lengths apart from the depth direction, rl_camfind_row_major's layout by flags) is not 1 (within 5%) unless the scene itself is square. A
 * world-to-view matrix (unit axes, no focal scaling) gives 1 and is no camera of a wide scene. False for a matrix that is no perspective.
 */
/**
 * @brief Whether a best candidate scoring best against a still camera's still may be voted for: it at least halves
 * what a still camera misses and holds for over 85% of samples, or over 60% and 25 points above still, or (a moving
 * scene's grass, characters and water pull a right camera's score down: Scarlet's field scores 0.45 to 0.75) over 45%
 * and 35 points above still.
 */
RL_RUNTIME_API bool rl_camfind_accepts(double best, double still);

RL_RUNTIME_API bool rl_camfind_fits_image(const float m[16], uint32_t flags, uint32_t w, uint32_t h);

RL_RUNTIME_API const char *rl_camfind_kind_why(const float m[16], const float ref[16], uint32_t flags);
/** @brief Physical clip distances and vertical field of view (radians) from a row-major rigid view-projection.
 * Reject infinite or inconsistent depth ranges without changing the outputs. */
RL_RUNTIME_API bool rl_camfind_projection(const float m[16], bool minus_one, bool inverted, float *near_plane,
                                          float *far_plane, float *fov);
#define RL_CAMFIND_KIND_TOL 1e-3

#ifdef __cplusplus
}
#endif

#endif
