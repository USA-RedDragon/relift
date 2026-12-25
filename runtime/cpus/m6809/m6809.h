/**
 * @file m6809.h
 * @brief The 6809 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the thread entry and the binding of a thread to a
 * scheduler CPU with the CPU's interrupt hooks. Lifted code uses only
 * relift/m6809/abi.h.
 */
#ifndef RELIFT_M6809_H
#define RELIFT_M6809_H

#include <relift/m6809/abi.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The 6809 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_m6809_cpu(void);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * 6809 interrupt entry and return hooks on k, reading the machine's inputs
 * through ints. The machine raises a line (RL_M6809_LINE_IRQ, FIRQ, NMI,
 * RESET) with rl_sched_raise when its input is asserted and lowers it when
 * it is released or taken. Returns 0, or -1 when t has no context or k is
 * already bound.
 *
 * The entry, at a sync point whose exit goes to next: RESET first, then a
 * latched NMI edge, then FIRQ while F is clear, then IRQ while I is clear.
 * The hook stores next in the context's pc and returns the address of the
 * entry block (RL_M6809_ENTRY plus the kind), an ordinary lifted unit that
 * pushes the registers, sets the masks, charges its cycles and goes to the
 * vector, so a lifted program must contain the entry blocks it can take.
 * RESET is entered as a redirect: the host frames of the code it interrupts
 * are dropped. After a handler returns the return hook reads the address RTI
 * pulled; when it is not next, rl_sync redirects there (RL_PEND_REDIRECT). A
 * masked line that is asserted ends the budget so the next sync point looks
 * again. The NMI inhibit until S is first loaded is the machine's: it holds
 * the line back.
 */
RL_RUNTIME_API int rl_m6809_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_m6809_ints *ints);

/**
 * @brief The guest thread entry: sets c->target and runs the function at pc,
 * following redirects (rl_run_from). pc RL_M6809_ENTRY plus
 * RL_M6809_ENTRY_RESET boots through the RESET vector. Returns RL_OK or
 * RL_PENDING.
 */
RL_RUNTIME_API int rl_m6809_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/**
 * @brief The interrupt entry hook rl_m6809_attach installs, for a guest
 * layer that sets its own hook (rl_sched_set_irq) to bring its inputs up to
 * date first and then calls this one.
 */
RL_RUNTIME_API rl_irq_hook *rl_m6809_irq_hook(void);

/** @brief Flags of cc as "EFHINZVC" with '-' for a clear bit, into buf (at least 9 bytes). */
RL_RUNTIME_API const char *rl_m6809_flags_str(uint8_t cc, char *buf);

/**
 * @brief Sets the function rl_dispatch_miss runs instead of the core's miss
 * path (a guest layer's bank dispatcher), with the lifted signature and the
 * target in c->target; NULL restores the core's path.
 */
RL_RUNTIME_API void rl_m6809_set_miss(rl_fn fn);

#endif
