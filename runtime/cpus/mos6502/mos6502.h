/**
 * @file mos6502.h
 * @brief The 6502 family CPU layer's host-side interface: the descriptor the
 * core allocates contexts from, the thread entry and the binding of a thread
 * to a scheduler CPU with the CPU's interrupt hooks. Lifted code uses only
 * relift/mos6502/abi.h.
 */
#ifndef RELIFT_MOS6502_H
#define RELIFT_MOS6502_H

#include <relift/mos6502/abi.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The 6502 family descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_mos6502_cpu(void);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * 6502 interrupt entry and return hooks on k, reading the machine's inputs
 * through ints. The machine raises a line (RL_MOS6502_LINE_IRQ, NMI, RESET)
 * with rl_sched_raise when its input is asserted and lowers it when it is
 * released or taken. Returns 0, or -1 when t has no context or k is already
 * bound.
 *
 * The entry, at a sync point whose exit goes to next: RESET first, then a
 * latched NMI edge, then IRQ while I is clear. NMI coming before IRQ is the
 * NMI hijack of the 6502 seen at an instruction boundary: the entry block
 * that runs is NMI's, and BRK always vectors through 0xFFFE. The hook stores
 * next in the context's ret and returns the address of the entry block
 * (RL_MOS6502_ENTRY plus the kind), an ordinary lifted unit that pushes ret
 * and P with B clear, sets I, charges its 7 cycles and goes to the vector, so
 * a lifted program must contain the entry blocks it can take. RESET is
 * entered as a redirect: the host frames of the code it interrupts are
 * dropped. After a handler returns the return hook reads the address RTI
 * popped; when it is not next, rl_sync redirects there (RL_PEND_REDIRECT).
 */
RL_RUNTIME_API int rl_mos6502_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_mos6502_ints *ints);

/**
 * @brief rl_mos6502_attach for the HuC6280: the inputs are RESET, NMI, then
 * TIMER, IRQ1 (RL_MOS6502_PEND_IRQ) and IRQ2 in that priority while I is
 * clear, entered through RL_MOS6502_ENTRY plus RL_MOS6502_ENTRY_TIMER, IRQ
 * and IRQ2. The return hook reads the stack through MPR1 (logical 0x2100),
 * in the 2 MiB physical mem the guest runs with.
 */
RL_RUNTIME_API int rl_huc6280_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_mos6502_ints *ints);

/** @brief The HuC6280 interrupt entry hook rl_huc6280_attach installs (rl_sched_set_irq). */
RL_RUNTIME_API uint64_t rl_huc6280_irq_enter(rl_ctx *c, uint8_t *mem, uint64_t next);

/** @brief The HuC6280 interrupt return hook rl_huc6280_attach installs: the address RTI pops, through MPR1. */
RL_RUNTIME_API uint64_t rl_huc6280_irq_return(rl_ctx *c, uint8_t *mem, uint64_t expected);

/**
 * @brief The guest thread entry: sets c->pc and runs the function at pc,
 * following redirects (rl_run_from). pc RL_MOS6502_ENTRY plus
 * RL_MOS6502_ENTRY_RESET boots through the RESET vector. Returns RL_OK or
 * RL_PENDING.
 */
RL_RUNTIME_API int rl_mos6502_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/**
 * @brief The interrupt entry hook rl_mos6502_attach installs, for a guest
 * layer that sets its own hook (rl_sched_set_irq) to bring its inputs up to
 * date first and then calls this one.
 */
RL_RUNTIME_API rl_irq_hook *rl_mos6502_irq_hook(void);

/** @brief Flags of p as "NV1BDIZC" with '-' for a clear bit, into buf (at least 9 bytes). */
RL_RUNTIME_API const char *rl_mos6502_flags_str(uint8_t p, char *buf);

/**
 * @brief Sets the function rl_dispatch_miss runs instead of the core's miss
 * path (a guest layer's bank dispatcher), with the lifted signature and the
 * target in c->pc; NULL restores the core's path.
 */
RL_RUNTIME_API void rl_mos6502_set_miss(rl_fn fn);

#endif
