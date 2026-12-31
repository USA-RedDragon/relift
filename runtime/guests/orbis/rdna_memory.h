/** @file rdna_memory.h
 * @brief One synchronous geometry memory attempt. No launch or creation authority. */
#ifndef RL_ORBIS_RDNA_MEMORY_H
#define RL_ORBIS_RDNA_MEMORY_H

#include "pm4.h"
#include <stdatomic.h>

enum { RL_RDNA_INPUTS = 64 };

typedef struct {
    const uint32_t *data;
    size_t bytes;
} rl_rdna_program;

typedef struct {
    uint64_t addr;
    size_t bytes;
} rl_rdna_span;

typedef struct {
    const rl_orbis_pm4 *pm4;
    rl_rdna_program es, ps;
    unsigned count;
    rl_rdna_span inputs[RL_RDNA_INPUTS];
    const atomic_bool *cancelled;
    rl_orbis_color color;
} rl_rdna_request;

typedef struct {
    unsigned count;
    struct {
        const uint8_t *data;
        size_t bytes;
    } inputs[RL_RDNA_INPUTS];
    const uint8_t *seed;
    uint8_t *pixels;
    size_t bytes;
} rl_rdna_private;

/** @brief Synchronous, audited private backend only. Borrow the copies for this
 * call, never touch guest memory or wait for guest progress. NULL attests both
 * phases completed with clean fences and status and all pixels are ready.
 * Return a refusal on any uncertainty. Retire private jobs after draw returns. */
typedef const char *rl_rdna_private_fn(void *context, const rl_rdna_private *job);

/** @brief Once per eligible prepared packet, not once per retry. Zero refuses. */
uint64_t rl_rdna_memory_issue(void);

/** @brief Consume even on failure. Pass NULL request to abandon. Enter without
 * VM or Vulkan locks. Borrow immutable host data, single-owner gfx10 register
 * file, unique AOT originals with trusted full lengths, complete authorized
 * reads and a single tight color. Cancellation must be sticky through return.
 * No history/replay, debug observers, external backing borrowers or live GPU
 * backend authorized here. NULL means one irrevocable commit; do not retry. */
const char *rl_rdna_memory_draw(uint64_t ticket, const rl_rdna_request *request,
                                rl_rdna_private_fn *execute, void *context);

#endif
