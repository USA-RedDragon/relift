/**
 * @file relift/ramcode.h
 * @brief Dispatch into RAM code versions, CPU- and guest-neutral.
 *
 * A build lifts code found in writable memory per version (relift-ramcode):
 * a run of bytes (an instruction sequence, a function, a whole loaded
 * program) with the bytes it was found with, keyed by where the CPU fetches
 * its first byte (a guest source, a CPU mode and the offset in the source)
 * and a hash of the bytes that must match. A version's bytes point into a
 * blob of the build (one per table, or the program image it was cut from);
 * the bytes that need not match are skipped ranges, so tables grow with the
 * program, not per instruction. Several versions may cover one place.
 *
 * Two objects: an rl_rc_mem per memory (its sources, a generation counter
 * per 256-byte page of each source, a watched bit per page) and an rl_rc_cpu
 * per CPU (its table, its view of the memory map, its match cache) that
 * points at the rl_rc_mem of the memory it runs from. Every CPU that sees a
 * memory (SH-4 and ARM7 on one RAM; SNES and SA-1) shares its rl_rc_mem, so
 * a store by one invalidates the others' cached matches.
 *
 * rl_rc_find picks the version covering the place whose matched bytes equal
 * memory now, and the unit function at its block address (the CPU's u64
 * key, the mode above the address bits; block(addr + n) = block(addr) + n
 * within a version). A match is cached: a memory-wide epoch that only
 * watched stores advance makes the common check O(1); after a watched
 * store only the pages whose generation changed are compared again. A miss
 * writes the stop report (rl_rc_missed); nothing is interpreted.
 *
 * The CPU mode (ctx) is CPU state, not memory's: the caller passes it to
 * rl_rc_find and rl_rc_missed.
 *
 * Every writer of watched memory calls rl_rc_store, not only CPU stores:
 * device DMA and HDMA into RAM, SH-4 store-queue flushes, uploads through a
 * co-processor's ports, sectors a disk or tape controller puts in RAM. A
 * write that bypasses it leaves a stale match in place. rl_rc_store and
 * rl_rc_watched are O(1) (a direct index by source and page).
 *
 * Counters are plain integers, bumped and read only at points the device
 * scheduler serializes (relift/sched.h runs one CPU at a time on one host
 * thread), so no atomics are used. There is no process-global state.
 */
#ifndef RELIFT_RAMCODE_H
#define RELIFT_RAMCODE_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>

/** @brief A range of a version's bytes that need not match: offset from its first byte, length. */
typedef struct rl_rc_skip {
    uint64_t off;
    uint64_t len;
} rl_rc_skip;

/**
 * @brief A version: the place of its first byte (source, CPU mode,
 * offset), its CPU and block addresses, its length and hash, its bytes (in a
 * blob), the ranges that need not match and its lifted unit.
 */
typedef struct rl_rc_version {
    uint16_t src;
    uint16_t ctx;
    uint64_t off;
    uint64_t addr;
    uint64_t block;
    uint64_t len;
    uint64_t hash;
    const uint8_t *bytes;
    const rl_rc_skip *skips;
    uint32_t skip_count;
    const rl_unit *unit;
} rl_rc_version;

/** @brief One CPU's versions. */
typedef struct rl_rc_table {
    const rl_rc_version *versions;
    uint32_t count;
} rl_rc_table;

/** @brief A CPU's view of the memory map now. */
typedef struct rl_rc_view {
    void *opaque;
    /** @brief The source and offset the CPU fetches addr from now; returns 1 when it is writable memory, 0 when not. */
    int (*place)(void *opaque, uint64_t addr, uint16_t *src, uint64_t *off);
    /** @brief The byte at off of source src, or -1 when the source has no byte there. */
    int (*byte)(void *opaque, uint16_t src, uint64_t off);
} rl_rc_view;

/** @brief One memory's page generations, shared by the CPUs that run from it (opaque). */
typedef struct rl_rc_mem rl_rc_mem;
/** @brief One CPU's RAM code state (opaque). */
typedef struct rl_rc_cpu rl_rc_cpu;

/** @brief Counters for tests and --stats. */
typedef struct rl_rc_stats {
    uint64_t finds, checks, pages_checked, hits, misses, stores;
} rl_rc_stats;

/** @brief A memory of source_count sources, source i being sizes[i] bytes; NULL when memory runs out. */
RL_RUNTIME_API rl_rc_mem *rl_rc_mem_new(const uint64_t *sizes, uint32_t source_count);
/** @brief Frees m (NULL is fine); free its CPUs first. */
RL_RUNTIME_API void rl_rc_mem_free(rl_rc_mem *m);
/** @brief Whether a version of any CPU spans the page of (src, off): stores there must reach rl_rc_store. O(1). */
RL_RUNTIME_API int rl_rc_watched(const rl_rc_mem *m, uint16_t src, uint64_t off);
/** @brief A write reached (src, off): bumps that page's generation when it is watched. O(1). */
RL_RUNTIME_API void rl_rc_store(rl_rc_mem *m, uint16_t src, uint64_t off);
/** @brief The number of watched stores so far. */
RL_RUNTIME_API uint64_t rl_rc_mem_stores(const rl_rc_mem *m);

/** @brief A CPU running table t over view from memory m (all outlive it); marks t's pages watched in m; NULL on failure. */
RL_RUNTIME_API rl_rc_cpu *rl_rc_cpu_new(rl_rc_mem *m, const rl_rc_table *t, const rl_rc_view *view);
/** @brief Frees x (NULL is fine). */
RL_RUNTIME_API void rl_rc_cpu_free(rl_rc_cpu *x);
/** @brief The lifted function for CPU address addr, in CPU mode ctx, of the version whose matched bytes equal memory now, or NULL. */
RL_RUNTIME_API rl_fn rl_rc_find(rl_rc_cpu *x, uint64_t addr, uint16_t ctx);
/** @brief Like rl_rc_find, but only accepts versions starting exactly at addr. */
RL_RUNTIME_API rl_fn rl_rc_find_exact(rl_rc_cpu *x, uint64_t addr, uint16_t ctx);
/** @brief The version the last successful rl_rc_find picked, or NULL. */
RL_RUNTIME_API const rl_rc_version *rl_rc_last(const rl_rc_cpu *x);
/** @brief The FNV-1a 64 hash of the n bytes at (src, off) (bytes the source lacks count as 0xFF). */
RL_RUNTIME_API uint64_t rl_rc_hash_at(const rl_rc_cpu *x, uint16_t src, uint64_t off, size_t n);
/**
 * @brief Writes the missed-code text for addr into buf (n bytes): the place,
 * the bytes there, the hash of the next 16 bytes and the hashes of the
 * versions lifted over that place. Returns buf.
 */
RL_RUNTIME_API const char *rl_rc_describe(const rl_rc_cpu *x, uint64_t addr, uint16_t ctx,
                                          const char *const *source_names, uint32_t source_count, char *buf, size_t n);
/** @brief The stop at a miss: rl_rc_describe as the summary of a missed-code stop report with the transfer (rl_stop_code_miss), then the process ends with its status. */
RL_RUNTIME_API int rl_rc_missed(rl_rc_cpu *x, rl_ctx *c, uint64_t addr, uint16_t ctx, const char *const *source_names,
                                uint32_t source_count);
/** @brief The CPU's counters (stores counts the memory's). */
RL_RUNTIME_API rl_rc_stats rl_rc_get_stats(const rl_rc_cpu *x);

#endif
