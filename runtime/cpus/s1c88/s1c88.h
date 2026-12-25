/**
 * @file s1c88.h
 * @brief The S1C88 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the thread entry, the binding of a thread to a
 * scheduler CPU with the interrupt hooks, the acceptance rule and SC. Lifted
 * code uses only relift/s1c88/abi.h.
 */
#ifndef RELIFT_S1C88_H
#define RELIFT_S1C88_H

#include <relift/s1c88/hook.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The S1C88 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_s1c88_cpu(void);

/**
 * @brief Whether the CPU takes a request of level now: NMI (level 4)
 * always, IRQ3 to IRQ1 when the level is above I1 I0; never at the sync point
 * of an instruction that wrote SC.
 */
RL_RUNTIME_API int rl_s1c88_accepts(const rl_ctx *c, unsigned level);

/**
 * @brief The level of the request the CPU would take now and its entry
 * number in *entry, or 0 when none can be taken.
 */
RL_RUNTIME_API unsigned rl_s1c88_request(const rl_ctx *c, uint8_t *entry);

/** @brief I1 I0 after the CPU accepts a request of level: 3 for NMI and IRQ3, else the level. */
RL_RUNTIME_API uint8_t rl_s1c88_mask_after(unsigned level);

/**
 * @brief Binds thread t to scheduler CPU k and installs the interrupt entry
 * and return hooks. The layer owns the line RL_S1C88_LINE_IRQ: it raises it
 * while a request can be taken and lowers it otherwise.
 *
 * The entry hook, at a sync point whose exit goes to next, takes the request
 * rl_s1c88_request gives: it acknowledges it, stores the logical address of
 * next in c->ret and the level I1 I0 take in c->lvl, and runs
 * RL_S1C88_ENTRY plus its entry number, which pushes CB, the return address
 * and SC and goes to the vector. After the handler returns (RETE) the return
 * hook gives the block of the address and bank its return popped; when it is
 * not next, rl_sync redirects there. Returns 0, or -1.
 */
RL_RUNTIME_API int rl_s1c88_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_s1c88_ints *ints);

/** @brief The entry hook rl_s1c88_attach installs. */
RL_RUNTIME_API rl_irq_hook *rl_s1c88_irq_hook(void);

/** @brief The machine changed a source (a request or its level): looks again at what can be taken. */
RL_RUNTIME_API void rl_s1c88_update(rl_ctx *c);

/** @brief The block address of the reset vector (the word at address 0) in bank 0. */
RL_RUNTIME_API uint32_t rl_s1c88_reset_pc(const uint8_t *mem);

/** @brief The guest thread entry: runs the function at block address pc, following redirects. Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_s1c88_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/** @brief Sets the function rl_dispatch_miss runs instead of the core's miss path; NULL restores the core's path. */
RL_RUNTIME_API void rl_s1c88_set_miss(rl_fn fn);

#endif
