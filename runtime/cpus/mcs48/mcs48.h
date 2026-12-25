/**
 * @file mcs48.h
 * @brief The MCS-48 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the thread entry, the binding of a thread to a
 * scheduler CPU with the interrupt hooks, and the PSW. Lifted code uses only
 * relift/mcs48/abi.h.
 */
#ifndef RELIFT_MCS48_H
#define RELIFT_MCS48_H

#include <relift/mcs48/hook.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The machine's interrupt input, as the MCS-48 layer sees it. */
typedef struct rl_mcs48_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief The INT pin, nonzero while asserted (level). NULL: never asserted. */
    uint8_t (*int_pin)(void *opaque);
    /** @brief The CPU takes the interrupt of RL_MCS48_ENTRY_* kind. Optional. */
    void (*ack)(void *opaque, unsigned kind);
    /** @brief The T1 pin, sampled for the event counter at each sync point (rl_mcs48_count). NULL: not sampled. */
    uint8_t (*t1)(void *opaque);
} rl_mcs48_ints;

/**
 * @brief One sample of the T1 pin for the event counter: while it runs
 * (STRT CNT), a high-to-low edge since the last sample counts T up; the
 * count wrapping to 0 sets TF, and the pending timer interrupt while the
 * timer interrupt is enabled. The entry hook samples ints->t1 at each sync
 * point; a guest layer that sees each edge itself calls this with the levels.
 */
RL_RUNTIME_API void rl_mcs48_count(rl_ctx *c, uint8_t t1);

/** @brief The MCS-48 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_mcs48_cpu(void);

/**
 * @brief The interrupt the CPU takes now, as an RL_MCS48_ENTRY_* kind, or
 * -1: none while an interrupt is in progress (until RETR); else the external
 * one when int_pin is nonzero and xie is set, else the timer one when an
 * overflow is pending and tie is set.
 */
RL_RUNTIME_API int rl_mcs48_request(const rl_ctx *c, int int_pin);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * interrupt entry and return hooks. The machine raises RL_MCS48_LINE_INT
 * while INT is asserted so the budget ends; the timer interrupt is seen at
 * the next sync point whose budget is spent. The entry hook stores next in
 * c->pc and returns the entry block (RL_MCS48_ENTRY plus the kind); the
 * return hook reads the address RETR popped from the stack in internal RAM.
 * Returns 0, or -1 when t has no context or k is already bound.
 */
RL_RUNTIME_API int rl_mcs48_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_mcs48_ints *ints);

/** @brief The entry hook rl_mcs48_attach installs, for a guest layer that wraps it. */
RL_RUNTIME_API rl_irq_hook *rl_mcs48_irq_hook(void);

/** @brief The address RETR or RET returns to: the stack entry below sp in internal RAM at mem. */
RL_RUNTIME_API uint16_t rl_mcs48_stack_top(const rl_ctx *c, const uint8_t *mem);

/** @brief PSW as the CPU has it: CY AC F0 BS, bit 3 set, SP. */
RL_RUNTIME_API uint8_t rl_mcs48_psw(const rl_ctx *c);
/** @brief Sets the PSW slots from psw. */
RL_RUNTIME_API void rl_mcs48_set_psw(rl_ctx *c, uint8_t psw);
/** @brief The internal RAM address of register r (0 to 7) in the selected bank. */
RL_RUNTIME_API uint8_t rl_mcs48_reg_addr(const rl_ctx *c, unsigned r);

/** @brief The guest thread entry: runs the function at pc, following redirects (rl_run_from). Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_mcs48_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/** @brief Sets the function rl_dispatch_miss runs instead of the core's miss path; NULL restores the core's path. */
RL_RUNTIME_API void rl_mcs48_set_miss(rl_fn fn);

#endif
