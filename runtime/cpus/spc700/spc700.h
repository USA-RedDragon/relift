/**
 * @file spc700.h
 * @brief The SPC700 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the thread entry and the binding of a thread to a
 * scheduler CPU with the RESET hook. Lifted code uses only
 * relift/spc700/abi.h. Nothing here knows a machine: the S-DSP, the I/O
 * registers and the boot ROM are the SNES guest layer's.
 */
#ifndef RELIFT_SPC700_H
#define RELIFT_SPC700_H

#include <relift/spc700/abi.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The SPC700 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_spc700_cpu(void);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * SPC700 RESET hook on k, with the lines and the reset entry of b (NULL for a
 * machine with neither line). The machine raises b's RESET line with
 * rl_sched_raise; the next sync point takes it as a redirect (the host frames
 * of the code it interrupts are dropped): the layer lowers the line, sets the
 * state to running, calls b's reset (or keeps the registers) and goes to the
 * address it returns (or b's reset_pc). The wake line only ends SLEEP; the
 * machine lowers it. There is no return hook, as nothing but RESET enters.
 * Returns 0, or -1 when t has no context or k is already bound.
 */
RL_RUNTIME_API int rl_spc700_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_spc700_binding *b);

/** @brief Sets the internal cycle observer of c (traced builds), or NULL for none; bus must outlive the thread. */
RL_RUNTIME_API void rl_spc700_set_bus(rl_ctx *c, const rl_spc700_bus *bus);

/** @brief The guest thread entry: sets c->pc and runs the block at pc, following redirects (rl_run_from). Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_spc700_run(rl_ctx *c, uint8_t *mem, uint16_t pc);

/**
 * @brief The interrupt hook rl_spc700_attach installs, for a guest layer that
 * sets its own hook (rl_sched_set_irq) to bring its inputs up to date first
 * and then calls this one.
 */
RL_RUNTIME_API rl_irq_hook *rl_spc700_irq_hook(void);

/** @brief Flags of psw as "NVPBHIZC" with '-' for a clear bit, into buf (at least 9 bytes). */
RL_RUNTIME_API const char *rl_spc700_flags_str(uint8_t psw, char *buf);

/** @brief Writes block address a as "0x1234" (or "0x12345 (not a 16-bit address)") into buf (at least 40 bytes). */
RL_RUNTIME_API const char *rl_spc700_block_str(uint64_t a, char *buf, size_t n);

/**
 * @brief Sets the function rl_dispatch_miss runs instead of the layer's miss
 * report, with the lifted signature and the target in c->pc; NULL restores
 * the report.
 */
RL_RUNTIME_API void rl_spc700_set_miss(rl_fn fn);

#endif
