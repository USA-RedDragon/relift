/**
 * @file f8.h
 * @brief The F8 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the thread entry, the binding of a thread to a
 * scheduler CPU with the interrupt hooks, and W. Lifted code uses only
 * relift/f8/abi.h.
 */
#ifndef RELIFT_F8_H
#define RELIFT_F8_H

#include <relift/f8/hook.h>
#include <relift/sched.h>

#include "core.h"

/** @brief The machine's interrupt request input, as the F8 layer sees it. */
typedef struct rl_f8_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief INT REQ, nonzero while a device (a 3853 SMI) requests an interrupt. NULL: never. */
    uint8_t (*request)(void *opaque);
    /** @brief The CPU takes the interrupt (the 3853 drives its vector next). Optional. */
    void (*ack)(void *opaque);
} rl_f8_ints;

/** @brief The F8 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_f8_cpu(void);

/** @brief Whether the CPU takes an interrupt now: a request, ICB set and not the sync point after a privileged instruction. */
RL_RUNTIME_API int rl_f8_request(const rl_ctx *c, int request);

/**
 * @brief Binds thread t to scheduler CPU k and installs the interrupt entry
 * and return hooks. The machine raises RL_F8_LINE_INT while INT REQ is
 * asserted so the budget ends. The entry hook stores next in c->pc and
 * returns RL_F8_ENTRY plus RL_F8_ENTRY_VECTORED; the return hook gives PC1,
 * where the handler's POP went. Returns 0, or -1.
 */
RL_RUNTIME_API int rl_f8_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_f8_ints *ints);

/** @brief The entry hook rl_f8_attach installs. */
RL_RUNTIME_API rl_irq_hook *rl_f8_irq_hook(void);

/** @brief W as the CPU has it: ICB in bit 4, O, Z, C, S in bits 3 to 0. */
RL_RUNTIME_API uint8_t rl_f8_w(const rl_ctx *c);
/** @brief Sets the W slots from w. */
RL_RUNTIME_API void rl_f8_set_w(rl_ctx *c, uint8_t w);

/** @brief The guest thread entry: runs the function at pc, following redirects. Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_f8_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/** @brief Sets the function rl_dispatch_miss runs instead of the core's miss path; NULL restores the core's path. */
RL_RUNTIME_API void rl_f8_set_miss(rl_fn fn);

#endif
