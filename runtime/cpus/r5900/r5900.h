/**
 * @file r5900.h
 * @brief The R5900 CPU layer's host-side interface (the PlayStation 2's EE
 * core): the descriptor the core allocates contexts from, the run loop with
 * redirects, nested calls of guest code (kernel handlers) and the general
 * registers. Lifted code uses only relift/r5900/abi.h.
 *
 * Not tied to a machine: the guest layer (guests/ps2) owns the bus, the
 * exceptions and the kernel.
 */
#ifndef RELIFT_R5900_H
#define RELIFT_R5900_H

#include <relift/r5900/abi.h>

#include "core.h"

#include <stdbool.h>

/** @brief The R5900 descriptor for rl_core_init (context layout, word code granule, little-endian data). */
RL_RUNTIME_API const rl_cpu_desc *rl_r5900_cpu(void);

/** @brief The low 64 bits of general register n. */
static inline uint64_t rl_r5900_gpr(const rl_ctx *c, unsigned n) { return (uint64_t)c->r[n & 31u]; }
/** @brief Sets the low 64 bits of general register n, keeping bits 127..64 (r0 stays 0). */
static inline void rl_r5900_set_gpr(rl_ctx *c, unsigned n, uint64_t v)
{
    if ((n & 31u) == 0)
        return;
    c->r[n & 31u] = (c->r[n & 31u] & ~(rl_u128)UINT64_MAX) | v;
}

/**
 * @brief The guest thread entry: runs the function at pc, following
 * redirects; every restart begins with no open host frame. Returns RL_OK or
 * RL_PENDING.
 */
RL_RUNTIME_API int rl_r5900_run(rl_ctx *c, uint8_t *mem, uint64_t pc);
/** @brief Ends the run with a redirect to pc. Returns RL_PENDING. */
RL_RUNTIME_API int rl_r5900_redirect(rl_ctx *c, uint64_t pc);
/**
 * @brief Runs the guest function at pc on the host stack as a call that
 * returns to ret (a lifted function returns the address it returns to):
 * the caller has set the argument registers and ra = ret. Returns RL_OK
 * when it returned there, else RL_PENDING with the pending record set (a
 * return elsewhere is a redirect there).
 */
RL_RUNTIME_API uint64_t rl_r5900_call_guest(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t ret);

/** @brief Counters for tests and --stats. */
typedef struct rl_r5900_stats {
    /** @brief Returns through the frame stack. */
    uint64_t returns;
    /** @brief Dispatch misses. */
    uint64_t misses;
    /** @brief Restarts of the run loop after a redirect. */
    uint64_t redirects;
} rl_r5900_stats;
/** @brief The counters. */
RL_RUNTIME_API rl_r5900_stats *rl_r5900_get_stats(void);

#endif
