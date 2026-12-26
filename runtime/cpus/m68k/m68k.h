/**
 * @file m68k.h
 * @brief The 68000 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the binding of a thread to a scheduler CPU with
 * the CPU's interrupt hooks, the interrupt input, exceptions the machine
 * raises and the thread entry. Lifted code uses only relift/m68k/abi.h.
 */
#ifndef RELIFT_M68K_H
#define RELIFT_M68K_H

#include <relift/m68k/abi.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The 68000 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_m68k_cpu(void);

/**
 * @brief The SCC68070 descriptor for rl_core_init: the 68000 layer with 32-bit
 * instruction and bus addresses. Its contexts start with variant
 * RL_M68K_VARIANT_68070, so entry blocks are RL_M68070_ENTRY plus the vector,
 * rl_m68k_retake records RL_M68070_SITE and RL_M68070_XSITE blocks, the halt
 * address is RL_M68070_HALT and the PC an RTE pops keeps all 32 bits.
 */
RL_RUNTIME_API const rl_cpu_desc *rl_m68070_cpu(void);

/**
 * @brief The MC68008 descriptor for rl_core_init: the 68000 layer with 20-bit
 * instruction and bus addresses (the 48-pin package's A0-A19). Its contexts
 * start with variant RL_M68K_VARIANT_68008; its names are the 68000's
 * (RL_M68008_ENTRY, RL_M68008_SITE with a 20-bit pc, RL_M68008_XSITE,
 * RL_M68008_HALT), and TAS and the PC an RTE pops are cut to 20 bits.
 */
RL_RUNTIME_API const rl_cpu_desc *rl_m68008_cpu(void);

/**
 * @brief The descriptor of variant (a row of RL_M68K_VARIANTS), NULL for none. Every variant's contexts come from
 * one context init, which sets rl_ctx.variant to the row of the descriptor the core was started with.
 */
RL_RUNTIME_API const rl_cpu_desc *rl_m68k_cpu_of(uint32_t variant);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * 68000 interrupt entry and return hooks on k, with the machine ints (NULL
 * for none). The scheduler mask of k follows the interrupt mask: the lines
 * of the levels above it, and level 7 while an edge is latched. Returns 0, or
 * -1 when t has no context or k is already bound.
 *
 * The entry, at a sync point whose exit goes to next: the asserted level is
 * taken when it is above the mask, or is 7 with a new edge. The hook runs the
 * acknowledge cycle (rl_m68k_ints.ack, else the vector rl_m68k_irq was
 * given), stores next in ret and the level in level, and returns the entry
 * block (RL_M68K_ENTRY, on the SCC68070 RL_M68070_ENTRY, plus the vector, an
 * autovector 24 plus the level). That
 * lifted block stacks the frame, sets the mask, charges the clocks and reads
 * the vector through the bus, so a lifted program must contain the entry
 * blocks it can take. After the handler's RTE the return hook reads the PC it
 * popped (the long below the supervisor stack pointer); when it is not next,
 * rl_sync redirects there (RL_PEND_REDIRECT).
 */
RL_RUNTIME_API int rl_m68k_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_m68k_ints *ints);

/**
 * @brief The machine asserts interrupt level (0 to 7, 0 releases the input)
 * with vector, the vector number the device answers with or
 * RL_M68K_AUTOVECTOR. A rise to 7 latches the non-maskable edge. Raises the
 * level's scheduler line (lowering the others), which ends the budget when
 * the level can be taken, so the next sync point enters it.
 */
RL_RUNTIME_API void rl_m68k_irq(rl_ctx *c, uint32_t level, uint32_t vector);

/**
 * @brief The machine raises exception vector (a bus error, say) at a call
 * boundary of c, with the context stored: runs the entry block of vector with
 * ret as the address it stacks and the current mask kept, and follows the
 * handler as rl_run_from does. Vector 0 is reset: SSP and PC from the vector
 * table. Returns RL_OK or RL_PENDING; a missing entry block stops the guest
 * with a report.
 */
RL_RUNTIME_API int rl_m68k_exception(rl_ctx *c, uint8_t *mem, uint32_t vector, uint32_t ret);

/** @brief The guest thread entry: runs from pc following redirects (rl_run_from). Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_m68k_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/** @brief The condition codes of sr as "XNZVC" with '-' for a clear bit, into buf (at least 6 bytes). */
RL_RUNTIME_API const char *rl_m68k_flags_str(uint16_t sr, char *buf);

/** @brief The scheduler mask for interrupt mask ipl with the level 7 edge latched or not, on line base 0. */
RL_RUNTIME_API uint64_t rl_m68k_lines(uint8_t ipl, uint8_t nmi_edge);

/** @brief rl_m68k_lines for a context whose interrupt levels sit on the seven scheduler lines from base; zero for an invalid base. */
RL_RUNTIME_API uint64_t rl_m68k_lines_at(uint8_t base, uint8_t ipl, uint8_t nmi_edge);

/**
 * @brief Moves c's interrupt levels to seven disjoint scheduler lines from base (RL_M68K_LINE_AT).
 * Set before using IRQ on a secondary CPU. The lines from a nonzero base are routed to c's scheduler
 * CPU here and at rl_m68k_attach; base 0 keeps the scheduler's existing routing. A level raised by
 * rl_m68k_irq on an attached CPU moves with it. Returns -1 for a base above RL_M68K_LINE_BASE_MAX.
 */
RL_RUNTIME_API int rl_m68k_set_line_base(rl_ctx *c, uint32_t base);

#endif
