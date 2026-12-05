/**
 * @file r3000a.h
 * @brief The R3000A CPU layer's host-side interface (the PlayStation CPU and
 * the PS2's IOP): the descriptor the core allocates contexts from, COP0
 * (exception entry with the three-level Status stack, RFE, Cause and the
 * interrupt lines), the load in flight, and the thread entry. Lifted code
 * uses only relift/r3000a/abi.h.
 *
 * Not tied to a machine: a guest layer binds its scheduler CPU, drives
 * hardware interrupt line IP2 and installs the interrupt hooks.
 *
 * Facts: the LSI R3000 manual and psx-spx "COP0 Exception Handling".
 */
#ifndef RELIFT_R3000A_H
#define RELIFT_R3000A_H

#include <relift/r3000a/abi.h>

#include "core.h"

#include <stdbool.h>

/** @brief The R3000A descriptor for rl_core_init (context layout, word code granule, little-endian data). */
RL_RUNTIME_API const rl_cpu_desc *rl_r3000a_cpu(void);

/** @brief The reset vector. */
#define RL_R3000A_RESET_VECTOR 0xBFC00000u
/** @brief The general exception vector with Status.BEV clear, and the offset of the one with it set from RL_R3000A_RESET_VECTOR. */
#define RL_R3000A_VECTOR_RAM 0x80000080u
#define RL_R3000A_VECTOR_ROM 0xBFC00180u

/** @brief Reset: Status BEV, everything else of Status and Cause clear, no load in flight. Returns the reset vector. */
RL_RUNTIME_API uint32_t rl_r3000a_reset(rl_ctx *c);

/**
 * @brief Exception entry with Cause.ExcCode code (and Cause.CE ce) for the
 * instruction at pc, in the delay slot of the branch at pc - 4 when
 * in_delay: EPC := pc (or the branch's), Cause.BD set or cleared, the Status
 * stack pushed (IEc and KUc cleared, the old pairs move up), and a load in
 * flight lands. Returns the vector (0xBFC00180 with Status.BEV, else
 * 0x80000080).
 */
RL_RUNTIME_API uint32_t rl_r3000a_exception(rl_ctx *c, uint32_t code, uint32_t pc, bool in_delay, uint32_t ce);

/** @brief Whether an interrupt is taken now: IEc set and an IP bit set whose IM bit is set. */
RL_RUNTIME_API bool rl_r3000a_irq_pending(const rl_ctx *c);
/** @brief Sets Cause.IP2 (the hardware interrupt line) from bit 2 of ip and applies rl_r3000a_cp0_sync. */
RL_RUNTIME_API void rl_r3000a_set_ip(rl_ctx *c, uint32_t ip);
/**
 * @brief The interrupt entry at a sync point whose block goes on at next:
 * takes Cause.IP2 from bit 2 of ip, and when an interrupt is taken enters it
 * (EPC := next) with a host frame that the handler's return to next closes.
 * Returns the vector, or RL_NO_IRQ. The guest layer's rl_irq_hook calls it.
 */
RL_RUNTIME_API uint64_t rl_r3000a_irq_enter(rl_ctx *c, uint64_t next, uint32_t ip);

/**
 * @brief The guest thread entry: runs the function at pc, following
 * redirects; every restart begins with no open host frame. Returns RL_OK or
 * RL_PENDING.
 */
RL_RUNTIME_API int rl_r3000a_run(rl_ctx *c, uint8_t *mem, uint64_t pc);
/** @brief Ends the run with a redirect to pc. Returns RL_PENDING. */
RL_RUNTIME_API int rl_r3000a_redirect(rl_ctx *c, uint64_t pc);

/** @brief Finds the function for a guest address the dispatch table does not hold, or NULL. */
typedef rl_fn rl_r3000a_lookup_hook(rl_ctx *c, uint64_t pc);
/** @brief Installs the lookup a dispatch miss tries first (NULL: none). */
RL_RUNTIME_API void rl_r3000a_set_lookup_hook(rl_r3000a_lookup_hook *hook);

/** @brief Counters for tests and --stats. */
typedef struct rl_r3000a_stats {
    /** @brief Returns through the frame stack. */
    uint64_t returns;
    /** @brief Dispatch misses. */
    uint64_t misses;
    /** @brief Exception entries (interrupts included). */
    uint64_t exceptions;
    /** @brief Interrupt entries. */
    uint64_t interrupts;
    /** @brief Restarts of the run loop after a redirect. */
    uint64_t redirects;
} rl_r3000a_stats;
/** @brief The counters. */
RL_RUNTIME_API rl_r3000a_stats *rl_r3000a_get_stats(void);

/** @brief The mnemonic of an ExcCode ("Int", "AdEL", ...), or "???". */
RL_RUNTIME_API const char *rl_r3000a_exc_name(uint32_t code);

#endif
