/**
 * @file v30mz.h
 * @brief The V30MZ CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the binding of a thread to a scheduler CPU with
 * the machine's interrupt controller, HLT, the bus and the thread entry.
 * Lifted code uses only relift/v30mz/abi.h.
 */
#ifndef RELIFT_V30MZ_H
#define RELIFT_V30MZ_H

#include <relift/sched.h>
#include <relift/v30mz/abi.h>

#include "core.h"

/** @brief The scheduler line the CPU layer raises while the machine has an interrupt request or a stop. */
#define RL_V30MZ_LINE 0u

/**
 * @brief The machine's interrupt controller as the V30MZ layer sees it. The
 * guest layer fills one in and gives it to rl_v30mz_attach; it must outlive
 * the thread. After any change of a request, an enable or a stop the machine
 * calls rl_v30mz_update.
 */
typedef struct rl_v30mz_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /**
     * @brief The vector of the request the CPU takes when IE is set, or -1 when none: on the V30MZ any request
     * also ends HLT, whether IE is set or not.
     */
    int (*request)(void *opaque);
    /** @brief True when the run must end at the next sync point (the guest layer's stop): ends HLT too. */
    bool (*stopping)(void *opaque);
} rl_v30mz_ints;

/** @brief The V30MZ descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_v30mz_cpu(void);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * interrupt entry and return hooks on k, reading the machine's controller
 * through ints. The layer owns the line RL_V30MZ_LINE.
 *
 * The entry hook, at a sync point whose exit goes to next, takes the request
 * when IE is set: it stores the IP of next in ret, sets CS to next's and runs
 * the entry block of the vector, which pushes PSW, CS and ret and goes
 * through the vector table. After the handler returns the return hook reads
 * the CS:IP its IRET popped; when it is not next, rl_sync redirects there.
 * While a request waits with IE clear the budget ends at every sync point,
 * so it is taken right after the instruction that sets IE.
 */
RL_RUNTIME_API int rl_v30mz_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_v30mz_ints *ints);

/** @brief The interrupt entry hook rl_v30mz_attach installs, for a guest layer that wraps it with rl_sched_set_irq. */
RL_RUNTIME_API rl_irq_hook *rl_v30mz_irq_hook(void);

/** @brief The machine changed a request, an enable or its stop: raises or lowers RL_V30MZ_LINE. */
RL_RUNTIME_API void rl_v30mz_update(rl_ctx *c);

/** @brief The 20-bit address of seg:off. */
static inline uint32_t rl_v30mz_linear(uint16_t seg, uint16_t off)
{
    return (((uint32_t)seg << 4) + off) & RL_V30MZ_ADDR_MASK;
}

/** @brief The PSW as PUSHF stores it: the flags with bits 1 and 12 to 14 set. */
RL_RUNTIME_API uint16_t rl_v30mz_psw(const rl_ctx *c);

/**
 * @brief The guest thread entry: sets c->pc and runs the function at the
 * block address pc, following redirects (rl_run_from). Returns RL_OK or
 * RL_PENDING.
 */
RL_RUNTIME_API int rl_v30mz_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/**
 * @brief Sets the function rl_dispatch_miss and the core's miss path run to
 * find code the flat table does not hold (a guest layer's banked dispatch),
 * with the lifted signature and the target in c->pc; it returns the code's
 * result or the stop report's. NULL restores the core's path.
 */
RL_RUNTIME_API void rl_v30mz_set_miss(rl_fn fn);

/**
 * @brief Sets the lookup the core's miss path asks for code at target before
 * it reports missed code (rl_cpu_desc.miss_lookup): it returns the function
 * with c->pc set to target, or NULL. NULL clears it.
 */
RL_RUNTIME_API void rl_v30mz_set_lookup(rl_fn (*lookup)(rl_ctx *c, uint64_t target));

#endif
