/**
 * @file relift/ramcode.h
 * @brief Dispatch into RAM code versions, CPU- and guest-neutral.
 *
 * A build lifts code found in writable memory per version (relift-ramcode):
 * a run of instructions with the bytes they were found with, keyed by where
 * the CPU fetches its first byte (a guest source, a CPU mode and the offset
 * in the source) and a hash of the bytes that must match (the CPU's rule:
 * a lifter that reads plain operands from memory needs only opcodes and the
 * operands of control transfers to match). Several versions may sit at one
 * place. rl_rc_find picks the version whose matched bytes equal memory now,
 * caching the match against generation counters kept per (source, 256-byte
 * page of the source), which the guest's write path bumps (rl_rc_store) for
 * the pages rl_rc_watched names; a mirrored RAM shares one counter per
 * physical page. A miss writes the stop report (rl_rc_missed); nothing is
 * interpreted.
 *
 * The CPU mode (ctx: 65C816 E/M/X, ARM or Thumb; 0 for a CPU with one) is
 * CPU state, not a property of memory: one RAM may run under several modes,
 * so the caller passes it to rl_rc_find and rl_rc_missed, and versions are
 * kept by (source, ctx, offset).
 *
 * Every writer of watched memory calls rl_rc_store, not only CPU stores: DMA
 * and HDMA into RAM, uploads through a co-processor's ports, sectors a disk
 * or tape controller puts in RAM. A write that bypasses it leaves a stale
 * match in place.
 *
 * There is no process-global state: the guest owns an rl_rc_ctx (in its
 * machine) and passes it to every call. Two CPUs that run from one memory
 * share one rl_rc_ctx for it. Counters are plain integers, bumped and read
 * only at points the device scheduler serializes (relift/sched.h runs one
 * CPU at a time on one host thread), so no atomics are used.
 */
#ifndef RELIFT_RAMCODE_H
#define RELIFT_RAMCODE_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>

/** @brief One instruction of a version: its CPU address, length, bytes and the mask of the bytes that must match (1 or 0 each). */
typedef struct rl_rc_insn {
    uint64_t addr;
    uint16_t len;
    const uint8_t *bytes;
    const uint8_t *mask;
} rl_rc_insn;

/** @brief A version: the place of its first byte (source, CPU mode, offset), its CPU address, hash, instructions and lifted unit. */
typedef struct rl_rc_version {
    uint16_t src;
    uint16_t ctx;
    uint64_t off;
    uint64_t addr;
    uint64_t hash;
    const rl_rc_insn *insns;
    uint32_t insn_count;
    const rl_unit *unit;
} rl_rc_version;

/** @brief A build's versions. */
typedef struct rl_rc_table {
    const rl_rc_version *versions;
    uint32_t count;
} rl_rc_table;

/** @brief The guest's view of memory now. */
typedef struct rl_rc_view {
    void *opaque;
    /** @brief The source and offset the CPU fetches addr from now; returns 1 when it is writable memory, 0 when not. */
    int (*place)(void *opaque, uint64_t addr, uint16_t *src, uint64_t *off);
    /** @brief The byte at off of source src, or -1 when the source has no byte there. */
    int (*byte)(void *opaque, uint16_t src, uint64_t off);
} rl_rc_view;

/** @brief The RAM code state of one machine (opaque). */
typedef struct rl_rc_ctx rl_rc_ctx;

/** @brief Counters for tests and --stats. */
typedef struct rl_rc_stats {
    uint64_t finds, checks, hits, misses, stores;
} rl_rc_stats;

/** @brief The state for table t over view (both outlive it), or NULL when memory runs out. */
RL_RUNTIME_API rl_rc_ctx *rl_rc_new(const rl_rc_table *t, const rl_rc_view *view);
/** @brief Frees x (NULL is fine). */
RL_RUNTIME_API void rl_rc_free(rl_rc_ctx *x);
/** @brief Whether a version spans the source page of (src, off): stores there must reach rl_rc_store. */
RL_RUNTIME_API int rl_rc_watched(const rl_rc_ctx *x, uint16_t src, uint64_t off);
/** @brief A store reached (src, off): bumps that source page's generation when a version spans it. */
RL_RUNTIME_API void rl_rc_store(rl_rc_ctx *x, uint16_t src, uint64_t off);
/** @brief The lifted function for CPU address addr, in CPU mode ctx, of the version whose matched bytes equal memory now, or NULL. */
RL_RUNTIME_API rl_fn rl_rc_find(rl_rc_ctx *x, uint64_t addr, uint16_t ctx);
/** @brief The version the last successful rl_rc_find picked, or NULL. */
RL_RUNTIME_API const rl_rc_version *rl_rc_last(const rl_rc_ctx *x);
/** @brief The FNV-1a 64 hash of the n bytes at (src, off) (bytes the source lacks count as 0xFF). */
RL_RUNTIME_API uint64_t rl_rc_hash_at(const rl_rc_ctx *x, uint16_t src, uint64_t off, size_t n);
/**
 * @brief Writes the missed-code text for addr into buf (n bytes): the place,
 * the bytes there, the hash of the next 16 bytes and the hashes of the
 * versions lifted at that place. Returns buf.
 */
RL_RUNTIME_API const char *rl_rc_describe(const rl_rc_ctx *x, uint64_t addr, uint16_t ctx,
                                          const char *const *source_names, uint32_t source_count, char *buf, size_t n);
/** @brief The stop at a miss: rl_rc_describe in the stop report, then rl_pend_exit_process(c, RL_EXIT_SOFTWARE). */
RL_RUNTIME_API int rl_rc_missed(rl_rc_ctx *x, rl_ctx *c, uint64_t addr, uint16_t ctx, const char *const *source_names,
                                uint32_t source_count);
/** @brief The counters. */
RL_RUNTIME_API rl_rc_stats rl_rc_get_stats(const rl_rc_ctx *x);

#endif
