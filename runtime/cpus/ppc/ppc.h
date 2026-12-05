/**
 * @file ppc.h
 * @brief The PowerPC CPU layer's host-side interface (Xenon, Gekko,
 * Broadway): the descriptor the core allocates contexts from, the host entry
 * into lifted code, and the hooks a guest layer installs. Lifted code uses
 * only relift/ppc/abi.h.
 *
 * Not tied to a machine or an OS: the Linux guest (user programs, `sc` as a
 * system call) and the GameCube and Wii guest (bare metal, `sc` as the
 * system call exception, the time base from the bus clock) both link it and
 * differ only in the hooks they install.
 */
#ifndef RELIFT_PPC_H
#define RELIFT_PPC_H

#include "core.h"

#include <relift/ppc/abi.h>

#include <stdbool.h>

/** @brief The PowerPC descriptor for rl_core_init (context layout, word code granule, big-endian data). */
RL_RUNTIME_API const rl_cpu_desc *rl_ppc_cpu(void);

/**
 * @brief The guest layer's handler of traps and guard slow paths, with the
 * context stored: code is RL_PPC_TRAP_SC (c->pc after the `sc`),
 * RL_PPC_TRAP_PROGRAM or RL_PPC_TRAP_FP_UNKNOWN (c->pc at the instruction,
 * whose word is insn; 0 for `sc`). RL_OK goes on after the instruction,
 * RL_PENDING passes up with the pending record set.
 */
typedef int rl_ppc_trap_hook(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn);
/** @brief Installs the trap hook (NULL: every trap stops the guest). */
RL_RUNTIME_API void rl_ppc_set_trap_hook(rl_ppc_trap_hook *hook);

/**
 * @brief The guest layer's look at a dispatch miss before the core's: a
 * function with the lifted signature that takes the transfer to target (in
 * c->pc), or NULL for the core's missed-code path.
 */
typedef rl_fn rl_ppc_miss_hook(rl_ctx *c, uint64_t target);
/** @brief Installs the miss hook (NULL: none). */
RL_RUNTIME_API void rl_ppc_set_miss_hook(rl_ppc_miss_hook *hook);

/** @brief The guest layer's time base: what mftb reads (the bus clock on the consoles). */
typedef uint64_t rl_ppc_timebase_hook(rl_ctx *c);
/** @brief Installs the time base hook (NULL: rl_guest_clock_ns scaled to the rate rl_ppc_set_timebase_hz sets). */
RL_RUNTIME_API void rl_ppc_set_timebase_hook(rl_ppc_timebase_hook *hook);
/** @brief Sets the ticks per second of the default time base (512000000 until set: the rate Linux reports on a 64-bit PowerPC). */
RL_RUNTIME_API void rl_ppc_set_timebase_hz(uint64_t hz);

/** @brief Installs the function a preemption check calls so the guest layer can deliver signals or interrupts there. */
RL_RUNTIME_API void rl_ppc_set_safepoint_hook(int (*hook)(rl_ctx *c, uint8_t *mem));

/**
 * @brief The guest layer's handler of the supervisor operations on
 * run-time state (enum rl_ppc_sup_op in relift/ppc/abi.h): the decrementer,
 * time base writes, WPAR, the locked-cache DMA and instruction cache
 * invalidation. Gives the value of a read (0 for the others).
 */
typedef uint64_t rl_ppc_sup_hook(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a);
/** @brief Installs the supervisor hook (NULL: a supervisor operation stops the guest with a report). */
RL_RUNTIME_API void rl_ppc_set_sup_hook(rl_ppc_sup_hook *hook);

/** @brief Sets whether the build was emitted in trampoline mode (every return through dispatch). */
RL_RUNTIME_API void rl_ppc_set_trampoline(int on);
/** @brief Whether the build returns through dispatch. */
RL_RUNTIME_API bool rl_ppc_trampoline(void);

/** @brief Counters for tests and --stats. */
typedef struct rl_ppc_stats {
    /** @brief Dispatch misses that reached the core. */
    uint64_t misses;
    /** @brief Calls whose callee went on elsewhere than the return address. */
    uint64_t elsewhere;
    /** @brief Traps and guard slow paths taken. */
    uint64_t traps;
} rl_ppc_stats;

/** @brief The counters. */
RL_RUNTIME_API rl_ppc_stats *rl_ppc_get_stats(void);

/** @brief The condition register as its 32-bit architectural value (CR0 in the top nibble). */
RL_RUNTIME_API uint32_t rl_ppc_cr(const rl_ctx *c);
/** @brief Sets the condition register's bits from its 32-bit value. */
RL_RUNTIME_API void rl_ppc_set_cr(rl_ctx *c, uint32_t cr);
/** @brief XER as its architectural value: SO, OV, CA and the byte count. */
RL_RUNTIME_API uint32_t rl_ppc_xer(const rl_ctx *c);
/** @brief Sets SO, OV, CA and the byte count from an XER value. */
RL_RUNTIME_API void rl_ppc_set_xer(rl_ctx *c, uint32_t xer);

#endif