/**
 * @file w65c816.h
 * @brief The 65C816 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the thread entry and the binding of a thread to a
 * scheduler CPU with the CPU's interrupt hooks. Lifted code uses only
 * relift/w65c816/abi.h. Nothing here knows a machine: the SNES, the SA-1 and
 * the Apple IIgs bind it in their guest layers.
 */
#ifndef RELIFT_W65C816_H
#define RELIFT_W65C816_H

#include <relift/w65c816/abi.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The 65C816 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_w65c816_cpu(void);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * 65C816 interrupt entry and return hooks on k, reading the machine's inputs
 * through ints. The machine raises a line (RL_W65C816_LINE_IRQ, NMI, ABORT,
 * RESET) with rl_sched_raise when its input is asserted and lowers it when it
 * is released or taken. Returns 0, or -1 when t has no context or k is
 * already bound.
 *
 * The entry, at a sync point whose exit goes to the block address next:
 * RESET first, then ABORT, then a latched NMI edge, then IRQ while I is
 * clear. The hook stores the 24-bit address of next in the context's ret and
 * returns the entry block of the mode next runs in (rl_w65c816_entry with
 * next's mode field, or E, M and X of the context when next has none), so the
 * native or the emulation vector is taken as E says. The entry block is an
 * ordinary lifted unit that pushes, masks, charges its cycles and goes to the
 * block of the handler in the mode it leaves (emulation mode keeps E, native
 * mode keeps M and X), so a lifted program must contain the entry blocks it
 * can take. RESET is entered as a redirect: the host frames of the code it
 * interrupts are dropped. After a handler returns the return hook reads the
 * address RTI pulled (K too in native mode; bank 0 in emulation mode, where
 * RTI does not pull K and the entry cleared it) with E, M and X as RTI left
 * them; when that block address is not next, rl_sync redirects there
 * (RL_PEND_REDIRECT). A masked IRQ that is asserted ends the budget so the
 * next sync point looks again.
 */
RL_RUNTIME_API int rl_w65c816_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_w65c816_ints *ints);

/** @brief Sets the bus cycle observers of c (traced builds), or NULL for none; bus must outlive the thread. */
RL_RUNTIME_API void rl_w65c816_set_bus(rl_ctx *c, const rl_w65c816_bus *bus);

/**
 * @brief The guest thread entry: sets c->pc and runs the block at pc,
 * following redirects (rl_run_from). pc rl_w65c816_entry(RL_W65C816_ENTRY_RESET,
 * RL_W65C816_EMULATION) boots through the RESET vector. Returns RL_OK or
 * RL_PENDING.
 */
RL_RUNTIME_API int rl_w65c816_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/**
 * @brief The interrupt entry hook rl_w65c816_attach installs, for a guest
 * layer that sets its own hook (rl_sched_set_irq) to bring its inputs up to
 * date first and then calls this one.
 */
RL_RUNTIME_API rl_irq_hook *rl_w65c816_irq_hook(void);

/** @brief Flags of p as "NVMXDIZC" (native) or "NV1BDIZC" (emulation, e set) with '-' for a clear bit, into buf (at least 9 bytes). */
RL_RUNTIME_API const char *rl_w65c816_flags_str(uint8_t p, int e, char *buf);

/** @brief Writes block address a as "bb:pppp E1 M1 X1" (or "entry IRQ E1 M1 X1") into buf (at least 32 bytes). */
RL_RUNTIME_API const char *rl_w65c816_block_str(uint64_t a, char *buf, size_t n);

/**
 * @brief Sets the function rl_dispatch_miss runs instead of the layer's miss
 * report (a guest layer's bank dispatcher), with the lifted signature and the
 * target in c->pc; NULL restores the report.
 */
RL_RUNTIME_API void rl_w65c816_set_miss(rl_fn fn);

#endif
