/**
 * @file allegrex.h
 * @brief The Allegrex CPU layer's host-side interface (the PlayStation
 * Portable CPU): the descriptor the core allocates contexts from, the run
 * loop with redirects, nested calls of guest code (callbacks) and the
 * general registers. Lifted code uses only relift/allegrex/abi.h.
 *
 * Not tied to a machine: the guest layer (guests/psp) owns the bus, the
 * exceptions and the firmware's functions.
 */
#ifndef RELIFT_ALLEGREX_H
#define RELIFT_ALLEGREX_H

#include <relift/allegrex/abi.h>

#include "core.h"

#include <stdbool.h>

/** @brief The Allegrex descriptor for rl_core_init (context layout, word code granule, little-endian data). */
RL_RUNTIME_API const rl_cpu_desc *rl_allegrex_cpu(void);

/** @brief General register n. */
static inline uint32_t rl_allegrex_gpr(const rl_ctx *c, unsigned n) { return c->r[n & 31u]; }
/** @brief Sets general register n (r0 stays 0). */
static inline void rl_allegrex_set_gpr(rl_ctx *c, unsigned n, uint32_t v)
{
    if ((n & 31u) != 0)
        c->r[n & 31u] = v;
}

/**
 * @brief The guest thread entry: runs the function at pc, following
 * redirects; every restart begins with no open host frame. Returns RL_OK or
 * RL_PENDING.
 */
RL_RUNTIME_API int rl_allegrex_run(rl_ctx *c, uint8_t *mem, uint64_t pc);
/** @brief Ends the run with a redirect to pc. Returns RL_PENDING. */
RL_RUNTIME_API int rl_allegrex_redirect(rl_ctx *c, uint64_t pc);
/**
 * @brief Runs the guest function at pc on the host stack as a call that
 * returns to ret: the caller has set the argument registers and ra = ret.
 * Returns RL_OK when it returned there, else RL_PENDING with the pending
 * record set (a return elsewhere is a redirect there).
 */
RL_RUNTIME_API uint64_t rl_allegrex_call_guest(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t ret);

/** @brief Counters for tests and --stats. */
typedef struct rl_allegrex_stats {
    /** @brief Returns through the frame stack. */
    uint64_t returns;
    /** @brief Dispatch misses. */
    uint64_t misses;
    /** @brief Restarts of the run loop after a redirect. */
    uint64_t redirects;
} rl_allegrex_stats;
/** @brief The counters. */
RL_RUNTIME_API rl_allegrex_stats *rl_allegrex_get_stats(void);

#endif
