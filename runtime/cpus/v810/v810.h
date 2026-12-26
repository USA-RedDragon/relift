/**
 * @file v810.h
 * @brief The V810 CPU layer's host-side interface: the descriptor the core
 * allocates contexts from, the machine's interrupt sources and I/O space, the
 * binding of a thread to a scheduler CPU with the interrupt hooks, the
 * acceptance rule, the PSW and the thread entry. Lifted code uses only
 * relift/v810/abi.h.
 */
#ifndef RELIFT_V810_H
#define RELIFT_V810_H

#include <relift/sched.h>
#include <relift/v810/abi.h>

#include "core.h"

/** @brief The CPU clocks of an interrupt or NMI entry (the entry blocks charge them themselves). */
#define RL_V810_ENTRY_CLOCKS 14u

/**
 * @brief The machine's interrupt sources and I/O space, as the V810 layer
 * sees them. The guest layer fills one in and gives it to rl_v810_attach; it
 * must outlive the thread. After any change of a source the machine calls
 * rl_v810_update.
 */
typedef struct rl_v810_ints {
    /** @brief Passed to every callback. */
    void *opaque;
    /** @brief The highest interrupt level the machine requests now, 0 to 15, or -1 for none. NULL: none. */
    int (*level)(void *opaque);
    /** @brief Nonzero while the machine requests the NMI. NULL: never. */
    int (*nmi)(void *opaque);
    /** @brief The CPU took the interrupt of level (RL_V810_ENTRY_INTERRUPT) or the NMI (RL_V810_ENTRY_NMI). Optional. */
    void (*ack)(void *opaque, unsigned kind, unsigned level);
    /** @brief IN of size bytes at addr of a separate I/O space. NULL reads 0. */
    uint32_t (*in)(void *opaque, uint32_t addr, unsigned size);
    /** @brief OUT of the low size bytes of value at addr. NULL ignores it. */
    void (*out)(void *opaque, uint32_t addr, unsigned size, uint32_t value);
    /** @brief A word of the program space at addr, read by the CPU itself (a cache dump or restore). NULL reads 0. */
    uint32_t (*mem_read)(void *opaque, uint32_t addr);
    /** @brief A word of the program space written by the CPU itself (a cache dump). NULL ignores it. */
    void (*mem_write)(void *opaque, uint32_t addr, uint32_t value);
} rl_v810_ints;

/** @brief The V810 descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_v810_cpu(void);

/** @brief The PSW as the CPU shows it: psw | fpf << 4 | il << 16. */
static inline uint32_t rl_v810_psw(const rl_ctx *c)
{
    return (c->psw & 0xF00Fu) | (uint32_t)(c->fpf & 0x3Fu) << 4 | (uint32_t)(c->il & 0xFu) << 16;
}

/** @brief Sets the PSW fields from psw as LDSR does (bits 19 to 12 and 9 to 0). */
RL_RUNTIME_API void rl_v810_set_psw(rl_ctx *c, uint32_t psw);

/**
 * @brief The entry block the CPU takes now for a machine requesting level (0
 * to 15, or -1 for none) and the NMI when nmi is nonzero, or RL_NO_IRQ: the
 * fatal entry of a pending fatal exception first; else the NMI unless PSW.NP
 * is set; else the interrupt of level when PSW.ID, EP and NP are clear and
 * level is at least PSW.I (the V810 user's manual's acceptance rule).
 */
RL_RUNTIME_API uint64_t rl_v810_request(const rl_ctx *c, int level, int nmi);

/** @brief Whether an entry is due now from the requests rl_v810_update last read: for a guest layer's sync point. */
static inline int rl_v810_due(const rl_ctx *c)
{
    if (c->fatal || c->halted == RL_V810_STOPPED)
        return 1;
    if (c->nmi_req && !(c->psw & RL_V810_PSW_NP))
        return 1;
    return c->req && !(c->psw & (RL_V810_PSW_ID | RL_V810_PSW_EP | RL_V810_PSW_NP)) &&
           (unsigned)(c->req - 1u) >= (c->il & 0xFu);
}

/**
 * @brief The machine changed a source: reads the requests again into c->req
 * and c->nmi_req and raises RL_V810_LINE while any is pending (lowers it
 * otherwise), so the budget ends and the next sync point looks at them.
 */
RL_RUNTIME_API void rl_v810_update(rl_ctx *c);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach), installs the
 * entry and return hooks and owns the line RL_V810_LINE. The entry hook, at a
 * sync point whose exit goes to next, takes what rl_v810_request gives: for an
 * interrupt or the NMI it stores next in ret, acknowledges and returns the
 * entry block, which saves ret and the PSW and goes to the handler. The return
 * hook gives the address RETI went to: FEPC after the NMI, else EIPC. Returns
 * 0, or -1 when t has no context or k is already bound.
 */
RL_RUNTIME_API int rl_v810_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_v810_ints *ints);

/** @brief The entry hook rl_v810_attach installs, for a guest layer that wraps it. */
RL_RUNTIME_API rl_irq_hook *rl_v810_irq_hook(void);

/**
 * @brief Ends a HALT from outside the CPU (the guest layer stops the run):
 * the CPU leaves HALT at once, and the sync point after it runs the entry hook.
 */
RL_RUNTIME_API void rl_v810_wake(rl_ctx *c);

/** @brief The CPU's state at reset: PC 0xFFFFFFF0 is the caller's; PSW 0x8000 (NP), ECR 0x0000FFF0, PIR for pir. */
RL_RUNTIME_API void rl_v810_reset(rl_ctx *c, uint32_t pir);

/** @brief The guest thread entry: runs the function at pc, following redirects (rl_run_from). Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_v810_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/** @brief Sets the function rl_dispatch_miss runs instead of the core's miss path; NULL restores the core's path. */
RL_RUNTIME_API void rl_v810_set_miss(rl_fn fn);

#endif
