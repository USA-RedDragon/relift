/**
 * @file tlcs900h.h
 * @brief The TLCS-900/H CPU layer's host-side interface: the descriptor the
 * core allocates contexts from, the binding of a thread to a scheduler CPU
 * with the interrupt controller's hooks, micro-DMA, the bus, the register
 * banks and the thread entry. Lifted code uses only relift/tlcs900h/abi.h.
 */
#ifndef RELIFT_TLCS900H_H
#define RELIFT_TLCS900H_H

#include <relift/sched.h>
#include <relift/tlcs900h/abi.h>

#include "core.h"

/** @brief The micro-DMA clocks of a transfer in modes 0 to 4: 8 before the read, 4 more before the write. */
#define RL_TLCS900H_DMA_CLOCKS 12u
/** @brief The micro-DMA clocks of a step in the counter mode (5) and the undefined modes 6 and 7. */
#define RL_TLCS900H_DMA_COUNT_CLOCKS 10u
/** @brief Of those, the clocks counted through the prefetch queue (the rest are spent at once). */
#define RL_TLCS900H_DMA_PREFETCH 6u
/** @brief The clocks of one HALT step: a HALT ends on a multiple of this from its start. */
#define RL_TLCS900H_HALT_STEP 16u

/** @brief The TLCS-900/H descriptor for rl_core_init. */
RL_RUNTIME_API const rl_cpu_desc *rl_tlcs900h_cpu(void);

/**
 * @brief Binds thread t to scheduler CPU k (rl_sched_attach) and installs the
 * interrupt entry and return hooks on k, reading the machine's sources and bus
 * through ints. The layer owns the line RL_TLCS900H_LINE: it raises it while a
 * request can be taken and lowers it otherwise. Returns 0, or -1 when t has no
 * context or k is already bound.
 *
 * The entry, at a sync point whose exit goes to next, takes the request of
 * highest priority as the TLCS-900/H interrupt controller does: a source whose
 * vector is a channel's start vector has priority 6 and starts the channel
 * while IFF is 6 or less (unless RL_TLCS900H_SRC_NO_DMA); NMI is 7; a maskable
 * source has its level. It is taken when its priority is at least IFF. A
 * micro-DMA request runs one transfer in place (rl_tlcs900h_dma) and the next
 * request is looked at; an interrupt stores next in ret and runs the entry
 * block of its vector, and at that block's sync point, once SR is pushed, IFF
 * becomes the priority plus 1 (7 stays 7). After the handler returns the
 * return hook reads the address its return popped (at xsp - 4); when it is not
 * next, rl_sync redirects there.
 */
RL_RUNTIME_API int rl_tlcs900h_attach(rl_sched_cpu *k, struct rl_thread *t, const rl_tlcs900h_ints *ints);

/**
 * @brief The interrupt entry hook rl_tlcs900h_attach installs, for a guest
 * layer that wraps it (to end the run at a sync point first) with
 * rl_sched_set_irq.
 */
RL_RUNTIME_API rl_irq_hook *rl_tlcs900h_irq_hook(void);

/** @brief The machine changed a source (a request, its enable or level): looks again at what can be taken. */
RL_RUNTIME_API void rl_tlcs900h_update(rl_ctx *c);

/** @brief Sets the start vector of micro-DMA channel ch (DMAnV); 0 turns the channel off. */
RL_RUNTIME_API void rl_tlcs900h_set_dmav(rl_ctx *c, unsigned ch, uint8_t vector);

/**
 * @brief The priority of the request that would be taken now and its vector
 * in *vector, or 0 when none can be taken at the current IFF.
 */
RL_RUNTIME_API unsigned rl_tlcs900h_request(const rl_ctx *c, uint8_t *vector);

/**
 * @brief One micro-DMA transfer of channel ch, as the data book and ares
 * give it: mode (DMAM bits 4 to 2) 0 destination up, 1 destination down, 2
 * source up, 3 source down, 4 both fixed, 5 counter (source up, no transfer);
 * size (bits 1 and 0) 1, 2 or 4 bytes. Charges the clocks to c's clock, the
 * first 6 through the prefetch queue reading at at (the next instruction's
 * address) and the bus waits of the machine's speed table, and counts DMAC
 * down (0 is 65536). Returns 1 when the count reached 0.
 */
RL_RUNTIME_API int rl_tlcs900h_dma(rl_ctx *c, uint8_t *mem, unsigned ch, uint32_t at);

/** @brief A bus read of size bytes (1, 2 or 4) at the 24-bit addr: the machine's read, else the memory window. */
RL_RUNTIME_API uint32_t rl_tlcs900h_read(rl_ctx *c, uint8_t *mem, uint32_t addr, unsigned size);
/** @brief A bus write of the low size bytes of value at the 24-bit addr. */
RL_RUNTIME_API void rl_tlcs900h_write(rl_ctx *c, uint8_t *mem, uint32_t addr, unsigned size, uint32_t value);

/** @brief Register i (0 XWA, 1 XBC, 2 XDE, 3 XHL) of bank b, live or stored. */
RL_RUNTIME_API uint32_t rl_tlcs900h_bank(const rl_ctx *c, unsigned b, unsigned i);
/** @brief Sets register i of bank b. */
RL_RUNTIME_API void rl_tlcs900h_set_bank(rl_ctx *c, unsigned b, unsigned i, uint32_t v);
/** @brief Makes bank n live as an RFP write does: the live bank is stored, then bank n loaded. */
RL_RUNTIME_API void rl_tlcs900h_set_rfp(rl_ctx *c, unsigned n);
/** @brief SR as PUSH SR gives it: 1, IFF, 1, 0, RFP and F from bit 15 down. */
RL_RUNTIME_API uint16_t rl_tlcs900h_sr(const rl_ctx *c);

/**
 * @brief The guest thread entry: sets c->pc and runs the function at pc,
 * following redirects (rl_run_from). Returns RL_OK or RL_PENDING.
 */
RL_RUNTIME_API int rl_tlcs900h_run(rl_ctx *c, uint8_t *mem, uint64_t pc);

/**
 * @brief Sets the function rl_dispatch_miss runs instead of the core's miss
 * path (a guest layer's variant dispatcher), with the lifted signature and the
 * target in c->pc; NULL restores the core's path.
 */
RL_RUNTIME_API void rl_tlcs900h_set_miss(rl_fn fn);

#endif
