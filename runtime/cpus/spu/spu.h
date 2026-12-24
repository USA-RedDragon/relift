/**
 * @file spu.h
 * @brief The Cell SPU CPU layer's host-side interface: the descriptor the
 * core allocates contexts from, the hooks a guest layer installs (effective
 * address mapping, blocking, reservations), the host side of the mailboxes
 * and signals, and the MFC. Lifted code uses only relift/spu/abi.h.
 *
 * Not tied to a machine or an OS: a guest layer owns the SPU threads (what
 * a blocked channel access parks on, what a mailbox write wakes) and
 * provides the hooks.
 */
#ifndef RELIFT_SPU_H
#define RELIFT_SPU_H

#include "core.h"

#include <relift/spu/abi.h>

#include <stdbool.h>

/** @brief The SPU descriptor for rl_core_init (context layout, word code granule, big-endian data). */
RL_RUNTIME_API const rl_cpu_desc *rl_spu_cpu(void);

/** @brief Result of a channel access that may wait. */
enum rl_spu_status {
    /** @brief Done. */
    RL_SPU_OK = 0,
    /** @brief It would block: the channel's state is unchanged. */
    RL_SPU_WOULD_BLOCK = 1
};

/**
 * @brief The reservation granule's service: a guest layer with real
 * concurrency provides one that shares versions with every other agent that
 * writes main storage; the default is a table of versions (rl_spu_default_resv).
 */
typedef struct rl_spu_resv_ops {
    /** @brief The current version of the 128-byte line at effective address line. */
    uint64_t (*version)(void *user, uint64_t line);
    /**
     * @brief Atomically: when the line's version is ver, copies 128 bytes from src to dst, bumps the version and
     * returns true; else returns false and writes nothing.
     */
    bool (*commit)(void *user, uint64_t line, uint64_t ver, uint8_t *dst, const uint8_t *src);
    /** @brief Bumps the version of every line the effective range [ea, ea + size) touches (a plain write to main storage). */
    void (*touch)(void *user, uint64_t ea, uint64_t size);
} rl_spu_resv_ops;

/** @brief The hooks a guest layer provides; every member may be NULL for its default. */
typedef struct rl_spu_ops {
    /**
     * @brief The host pointer of [ea, ea + size) of main storage for a read or a write, or NULL when the range is
     * not mapped. Default: ea is an offset into ch.main_mem.
     */
    uint8_t *(*ea_map)(rl_ctx *c, uint64_t ea, uint32_t size, bool write);
    /**
     * @brief Called when a channel access cannot complete (ca is the channel). Returns 0 when the guest layer waited
     * and the access should be retried, nonzero when the thread has to give up (would block). Default: nonzero.
     */
    int (*wait)(rl_ctx *c, unsigned ca);
    /** @brief Called after a channel access the host side may be waiting on (an outbound mailbox or a stall written, the inbound mailbox read) with the channel. */
    void (*wrote)(rl_ctx *c, unsigned ca);
    /** @brief The reservation service (NULL: rl_spu_default_resv). */
    const rl_spu_resv_ops *resv;
    /** @brief Passed to the reservation hooks. */
    void *resv_user;
    /**
     * @brief A stop, a guard or a missed transfer (code: a trap code of abi.h, or 0 for a miss to c->pc), at pc with
     * instruction word insn. RL_OK goes on after the instruction; nonzero unwinds the lifted frames. Default: stop
     * the process with a report.
     */
    int (*trap)(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn);
} rl_spu_ops;

/** @brief The default reservation service: a table of versions hashed by line address. */
RL_RUNTIME_API const rl_spu_resv_ops *rl_spu_default_resv(void);

/** @brief Sets the thread's local store (RL_SPU_LS_SIZE bytes the guest layer owns); lifted code gets it as `mem`. */
RL_RUNTIME_API void rl_spu_set_ls(rl_ctx *c, uint8_t *ls);
/** @brief Sets the hooks of c (NULL: the defaults) and the user pointer they get. */
RL_RUNTIME_API void rl_spu_set_ops(rl_ctx *c, const rl_spu_ops *ops, void *user);
/** @brief Sets the main storage the default effective address mapping uses. */
RL_RUNTIME_API void rl_spu_set_main(rl_ctx *c, uint8_t *main_mem, uint64_t size);
/** @brief Advances the default clock (the decrementer's) by ticks. */
RL_RUNTIME_API void rl_spu_advance(rl_ctx *c, uint64_t ticks);

/** @brief Writes the inbound mailbox (the PPE side). Returns false when it is full. */
RL_RUNTIME_API bool rl_spu_in_mbox_write(rl_ctx *c, uint32_t v);
/** @brief Reads the outbound mailbox (the PPE side). Returns false when it is empty. */
RL_RUNTIME_API bool rl_spu_out_mbox_read(rl_ctx *c, uint32_t *v);
/** @brief Reads the outbound interrupt mailbox. Returns false when it is empty. */
RL_RUNTIME_API bool rl_spu_out_intr_mbox_read(rl_ctx *c, uint32_t *v);
/** @brief Writes signal notification register which (0 or 1): ORs or overwrites by its mode. */
RL_RUNTIME_API void rl_spu_signal_write(rl_ctx *c, unsigned which, uint32_t v);
/** @brief Sets whether signal notification register which (0 or 1) ORs writes into its value. */
RL_RUNTIME_API void rl_spu_signal_set_or(rl_ctx *c, unsigned which, bool or_mode);

/** @brief The event status now: the latched events and the level events. */
RL_RUNTIME_API uint32_t rl_spu_event_status(rl_ctx *c);

/** @brief A read of channel ca done without blocking: RL_SPU_OK with *v set, or RL_SPU_WOULD_BLOCK. */
RL_RUNTIME_API int rl_spu_try_rdch(rl_ctx *c, unsigned ca, uint32_t *v);
/** @brief A write of channel ca done without blocking: RL_SPU_OK or RL_SPU_WOULD_BLOCK. */
RL_RUNTIME_API int rl_spu_try_wrch(rl_ctx *c, unsigned ca, uint32_t v);

/** @brief Runs an MFC command at once: the opcode with the context's parameter channels; false when the DMA was refused. */
RL_RUNTIME_API bool rl_spu_mfc_command(rl_ctx *c, uint32_t cmd);

/** @brief The registers as 32-bit words of register n, word 0 first. */
RL_RUNTIME_API void rl_spu_reg_words(const rl_ctx *c, unsigned n, uint32_t w[4]);
/** @brief Sets register n from four words, word 0 first. */
RL_RUNTIME_API void rl_spu_set_reg_words(rl_ctx *c, unsigned n, const uint32_t w[4]);

#endif