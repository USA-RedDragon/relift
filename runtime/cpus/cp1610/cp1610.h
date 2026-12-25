/**
 * @file cp1610.h
 * @brief The CP1610 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the thread entry, reset, the binding of a thread
 * to a scheduler CPU with the interrupt hooks, bus stalls and the status
 * word. Lifted code uses only relift/cp1610/abi.h.
 */
#ifndef RELIFT_CP1610_H
#define RELIFT_CP1610_H

#include <relift/cp1610/hook.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The machine's interrupt request and pins, as the CP1610 layer sees them. */
typedef struct rl_cp1610_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief INTRM, nonzero while a device (the display chip) requests an interrupt. NULL: never. */
    uint8_t (*request)(void *opaque);
    /** @brief The CPU takes the interrupt (IAB: the device acknowledges and drops its request). Optional. */
    void (*ack)(void *opaque);
    /** @brief External condition line 0 to 15 for BEXT, nonzero while asserted. NULL: never. */
    uint8_t (*bext)(void *opaque, uint8_t line);
    /** @brief The TCI pulse. Optional. */
    void (*tci)(void *opaque);
    /** @brief The PCIT pulse of SIN. Optional. */
    void (*sin)(void *opaque);
} rl_cp1610_ints;

/** @brief The CP1610 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_cp1610_cpu(void);

/** @brief Whether the CPU takes an interrupt now: a request, I set, and not a sync point after an instruction no interrupt may follow. */
RL_RUNTIME_API int rl_cp1610_request(const rl_ctx *c, int request);

/**
 * @brief Binds thread t to scheduler CPU k and installs the interrupt entry
 * and return hooks. The machine raises RL_CP1610_LINE_INTRM while INTRM is
 * asserted so the budget ends. The entry hook stores next in c->pc and
 * returns RL_CP1610_ENTRY plus RL_CP1610_ENTRY_INTERRUPT; the return hook
 * gives the word at R6, where the handler's pull of R7 read it. Returns 0,
 * or -1.
 */
RL_RUNTIME_API int rl_cp1610_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_cp1610_ints *ints);

/** @brief The entry hook rl_cp1610_attach installs. */
RL_RUNTIME_API rl_irq_hook *rl_cp1610_irq_hook(void);

/** @brief The status word as GSWD writes it: S, Z, O, C in bits 7 to 4. */
RL_RUNTIME_API uint8_t rl_cp1610_sw(const rl_ctx *c);
/** @brief Sets the flag slots from bits 7 to 4 of sw, as RSWD does. */
RL_RUNTIME_API void rl_cp1610_set_sw(rl_ctx *c, uint8_t sw);

/** @brief BUSRQ: the machine holds the bus for cycles CPU cycles (a display chip's fetch); the CPU's clock moves on. */
RL_RUNTIME_API void rl_cp1610_busrq(rl_ctx *c, uint64_t cycles);

/** @brief Reset: clears the registers, the flags, I and the halt state. Returns the entry to run, RL_CP1610_ENTRY plus RL_CP1610_ENTRY_RESET. */
RL_RUNTIME_API uint64_t rl_cp1610_reset(rl_ctx *c);

/** @brief The guest thread entry: runs the function at pc, following redirects. Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_cp1610_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/** @brief Sets the function rl_dispatch_miss runs instead of the core's miss path; NULL restores the core's path. */
RL_RUNTIME_API void rl_cp1610_set_miss(rl_fn fn);

#endif
