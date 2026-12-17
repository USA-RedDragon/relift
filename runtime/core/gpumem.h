/**
 * @file gpumem.h
 * @brief The GPU memory report (setting gpu.profile_memory): which memory every timed GPU interval reads and writes,
 * where that memory lives, and what the traffic to it costs. The core of it knows no guest, no CPU and no graphics
 * API: a GPU layer names its pools and what each command binds, hands over the time of each interval the GPU profile
 * measures and counts the transfers it makes; the report ranks the intervals with their bindings and splits the GPU
 * time by where the memory lives.
 *
 * A layer uses it in this order. It describes a pool when the pool is first bound (rl_gpumem_bind), calls
 * rl_gpumem_command once per draw or dispatch it records, then rl_gpumem_bind for each binding of that command.
 * The profile's mark that ends an interval calls rl_gpumem_mark, which takes the bindings recorded since the last
 * mark and returns a handle; when the interval's time is known the layer passes the handle and the time to
 * rl_gpumem_time. rl_gpumem_count and rl_gpumem_cpu_pages feed the per-present totals, and rl_gpumem_report prints and
 * clears the interval's tables.
 *
 * Where memory lives decides what an access costs: RL_GPUMEM_HOST is host memory the device reads and writes over the
 * bus (an import of guest pages), so a pass that stores to it or issues atomics on it waits on the bus; the other
 * places are device memory, which the host reaches by copies. A binding says what the command may do with it, not what
 * it did, so the ms of a pass are attributed to its worst binding.
 */
#ifndef RELIFT_CORE_GPUMEM_H
#define RELIFT_CORE_GPUMEM_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Where a pool's bytes live for the GPU. */
typedef enum {
    /** @brief Host memory the device accesses over the bus (an import of guest pages). */
    RL_GPUMEM_HOST,
    /** @brief A device-memory copy the layer keeps equal to host memory by uploads and readbacks. */
    RL_GPUMEM_MIRROR,
    /** @brief Device-local memory with no host copy kept in step. */
    RL_GPUMEM_DEVICE,
    /** @brief Device memory mapped at the host address the guest uses (placed). */
    RL_GPUMEM_PLACED,
    RL_GPUMEM_WHERE_N
} rl_gpumem_where;

/** @brief How a command may use a binding (bits). */
enum { RL_GPUMEM_LOAD = 1, RL_GPUMEM_STORE = 2, RL_GPUMEM_ATOMIC = 4 };

/** @brief Counters a layer feeds (rl_gpumem_count). The four fallbacks are why a batch's writes were taken as everything. */
typedef enum {
    RL_GPUMEM_UPLOAD_BYTES,
    RL_GPUMEM_READBACK_BYTES,
    RL_GPUMEM_MIRROR_UPLOAD_BYTES,
    /** @brief A stage stores through addresses it builds and marks no pages: every pool is taken as written. */
    RL_GPUMEM_FALLBACK_ALL_STORE,
    /** @brief A store through built addresses that no page mark covers (the unmarked-store fallback). */
    RL_GPUMEM_FALLBACK_UNMARKED,
    /** @brief The write ranges of a batch could not be kept. */
    RL_GPUMEM_FALLBACK_OVERFLOW,
    /** @brief The device may touch memory while the batch is pending: the layer took it all as written. */
    RL_GPUMEM_FALLBACK_DEVICE,
    RL_GPUMEM_COUNT_N
} rl_gpumem_count_kind;

/** @brief Receives one line of the report. */
typedef void (*rl_gpumem_sink)(void *ctx, const char *line);

/** @brief Whether both profile settings are set and the timestamp provider has not disabled collection. */
bool rl_gpumem_on(void);
/** @brief Forgets all state and re-reads the settings, for tests and a device that restarts. */
void rl_gpumem_reset(void);
/** @brief Start a fresh session or disable collection without timestamps. Quiesce old callbacks before either. */
void rl_gpumem_set_ready(bool ready);
/** @brief A command (a draw or a dispatch) begins: its bindings count once per pool for the pool's reads and writes. */
void rl_gpumem_command(void);
/**
 * @brief The command being recorded binds bytes of the pool identified by key (name for the report, where it lives,
 * size its bytes) with use (RL_GPUMEM_* bits). The first observation in a report window names a pool. A change of
 * location or size starts a new generation; pending intervals and report entries keep their original generation.
 */
void rl_gpumem_bind(uint64_t key, const char *name, rl_gpumem_where where, uint64_t size, uint64_t bytes, uint32_t use);
/**
 * @brief The command may store (use RL_GPUMEM_STORE or RL_GPUMEM_ATOMIC bits) anywhere, through addresses it builds:
 * the interval is attributed to host memory when the layer has any host pool.
 */
void rl_gpumem_bind_anywhere(uint32_t use);
/**
 * @brief Closes the bindings recorded since the last mark into a record for the interval labelled label and returns its
 * handle, 0 when none were recorded or the report is off. Pass the handle to rl_gpumem_time.
 */
uint32_t rl_gpumem_mark(const char *label);
/** @brief Like mark, using live host membership from the layer rather than this report window's observations. */
uint32_t rl_gpumem_mark_live(const char *label, bool hosts);
/** @brief Consume a handle instead of timing it when its query failed or was abandoned. */
void rl_gpumem_discard(uint32_t rec);
/** @brief The interval of record rec (from rl_gpumem_mark) took ns of GPU time; frees the record. rec 0 is ignored. */
void rl_gpumem_time(const char *label, uint32_t rec, double ns);
/**
 * @brief Adds n (bytes or events) to a counter. Lock-free and async-signal-safe, so a fault hook may call it, once
 * rl_gpumem_on has answered on some thread (until then the call reads the settings, which a signal handler must not).
 */
void rl_gpumem_count(rl_gpumem_count_kind kind, uint64_t n);
/** @brief The CPU wrote pages of 4096 bytes of the pool with key (named and placed as rl_gpumem_bind does) since the last call. */
void rl_gpumem_cpu_pages(uint64_t key, const char *name, rl_gpumem_where where, uint64_t size, uint64_t pages);
/**
 * @brief Writes the report of the frames presents since the last one to sink (the top intervals with their bindings,
 * the per-present split and the per-pool table) and clears it. Does nothing when the report is off.
 */
void rl_gpumem_report(double frames, rl_gpumem_sink sink, void *ctx);
/** @brief The name of a place, as the report prints it. */
const char *rl_gpumem_where_name(rl_gpumem_where where);

#endif
