/**
 * @file sh.h
 * @brief The SuperH CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the binding of a thread to a scheduler CPU with
 * the CPU's interrupt hooks, the interrupt and NMI inputs, exceptions the
 * machine raises, resets and the thread entry. Lifted code uses only
 * relift/sh/abi.h.
 */
#ifndef RELIFT_SH_H
#define RELIFT_SH_H

#include <relift/sh/abi.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The SH-2 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_sh_cpu(void);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach), routes
 * ints->line to k and installs the interrupt entry and return hooks on k,
 * with the machine ints (NULL for none: line 0, auto-vectors). Returns 0, or
 * -1 when t has no context or k is already bound.
 *
 * The entry, at a sync point whose exit goes to next: an NMI edge is taken
 * first (level 16, mask 15, vector 11 unless ack answers another), else the
 * asserted level when it is above the mask. The hook runs the acknowledge
 * (rl_sh_ints.ack, else the auto-vector), stores next in ret and the new mask
 * in level, and returns the interrupt entry block of the vector, which
 * stacks SR and ret and jumps through VBR. After the handler's RTE the
 * return hook reads the PC it popped (the longword at R15 - 8); when it is
 * not next, rl_sync redirects there.
 */
RL_RUNTIME_API int rl_sh_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_sh_ints *ints);

/**
 * @brief The interrupt entry hook rl_sh_attach installs (rl_irq_hook): a guest layer that replaces the hook on a CPU
 * (rl_sched_set_irq) to handle a line of its own first calls this for the CPU's interrupts.
 */
RL_RUNTIME_API uint64_t rl_sh_irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next);

/**
 * @brief The machine asserts interrupt level (0 to 15, 0 for none): the
 * highest request the interrupt controller holds. Raises the CPU's line when
 * the level is above the mask, which ends the budget, so the next sync point
 * takes it; lowers it otherwise.
 */
RL_RUNTIME_API void rl_sh_irq(rl_ctx *c, uint32_t level);

/** @brief An NMI edge: latched until the next sync point takes it, whatever the mask. */
RL_RUNTIME_API void rl_sh_nmi(rl_ctx *c);

/** @brief The level of the request the hook would take now, 16 for NMI, or 0. */
RL_RUNTIME_API uint32_t rl_sh_deliverable(const rl_ctx *c);

/**
 * @brief The machine raises exception vector (an address error, say) at a
 * call boundary of c, with the context stored: runs the exception entry
 * block of vector with ret as the address it stacks and the mask kept, and
 * follows the handler as rl_run_from does. Returns RL_OK or RL_PENDING; a
 * missing entry block stops the guest with a report.
 */
RL_RUNTIME_API int rl_sh_exception(rl_ctx *c, uint8_t *mem, uint32_t vector, uint32_t ret);

/**
 * @brief A reset (manual when manual is true, else power-on): VBR 0, mask 15,
 * SR flags cleared, PC and R15 from vectors 0 and 1 (2 and 3 for manual)
 * read big endian through ints->read32 or mem. Returns the PC to run from.
 */
RL_RUNTIME_API uint32_t rl_sh_reset(rl_ctx *c, uint8_t *mem, bool manual);

/** @brief The guest thread entry: runs from pc following redirects (rl_run_from). Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_sh_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/** @brief The flags of sr as "MQST" with '-' for a clear bit, into buf (at least 5 bytes). */
RL_RUNTIME_API const char *rl_sh_flags_str(uint32_t sr, char *buf);

#endif
