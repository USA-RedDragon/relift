/**
 * @file drawpair.h
 * @brief Which draw of the frame before each of this frame's draws is (generic, any guest GPU layer), for per-object
 * motion: a draw drawn again with changed inputs is drawn a second time with the frame before's inputs, and the
 * difference is its own motion. A draw is named by its model (vertex and index buffers, index count, base vertex,
 * program) and its place (three floats the layer picks, such as its model transform's translation). Copies of one
 * model are paired by place: nearest pairs first, never further apart than the reach, except that pairing by draw order
 * (the n-th copy with the frame before's n-th) is kept when it is as good. A draw with no pair keeps the camera's
 * motion. Pure CPU, one thread.
 */
#ifndef RELIFT_DRAWPAIR_H
#define RELIFT_DRAWPAIR_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A draw's model: what stays the same when the game draws the same thing again. */
typedef struct rl_drawkey {
    uint64_t vbuf, ibuf, program;
    uint32_t count;
    int32_t base_vertex;
} rl_drawkey;

/** @brief No pair in the frame before (a new draw: it keeps the camera's motion). */
#define RL_DRAWPAIR_NONE UINT32_MAX

/** @brief Most copies of one model paired by place; more are paired by draw order alone (within the reach). */
#define RL_DRAWPAIR_MAX_PLACED 64u

typedef struct rl_drawpair rl_drawpair;

/** @brief A table whose pairs are never further apart than reach (in the units of the places). */
RL_RUNTIME_API rl_drawpair *rl_drawpair_new(float reach);
RL_RUNTIME_API void rl_drawpair_free(rl_drawpair *t);

/** @brief Starts a frame: the frame being added becomes the frame before. */
RL_RUNTIME_API void rl_drawpair_begin(rl_drawpair *t);

/** @brief Adds this frame's next draw; returns its index in the frame (0, 1, ...), or RL_DRAWPAIR_NONE when full. */
RL_RUNTIME_API uint32_t rl_drawpair_add(rl_drawpair *t, const rl_drawkey *k, const float place[3]);

/**
 * @brief Pairs this frame's draws with the frame before's: before[i] is the index of draw i's pair in the frame before,
 * or RL_DRAWPAIR_NONE. before holds rl_drawpair_count(t) entries. Returns the draws paired.
 */
RL_RUNTIME_API uint32_t rl_drawpair_pair(rl_drawpair *t, uint32_t *before);

/** @brief Draws added in this frame. */
RL_RUNTIME_API uint32_t rl_drawpair_count(const rl_drawpair *t);

#ifdef __cplusplus
}
#endif

#endif
