/**
 * @file place.h
 * @brief Where the render thread runs: one physical core of the fastest kind
 * kept for it, with the game's threads kept off that core and its SMT
 * siblings, and the render thread above normal priority where the process
 * may raise it without privileges.
 *
 * The render thread does every GPU call of a frame, so the frame waits
 * whenever it is ready but not running. Shared with game threads (and SMT
 * siblings busy with them), it was runnable-but-not-running for 9.8 ms per
 * present inside its own work under load (frame-attr a4). Longshot keeps the
 * same core for its replay thread.
 *
 * The choice (rl_place_pick): among the cores the process may run on wholly,
 * the cores of the big kind (capacity at least 3/4 of the fastest's: ARM
 * big.LITTLE's prime and big cores, Intel's performance cores); with at least
 * 4 of them, the one of highest capacity, then the highest numbered. Fewer
 * than 4: nothing is kept, and the render thread only gets its priority.
 *
 * Hosts: Linux and Android (sysfs topology, sched_setaffinity, setpriority
 * within RLIMIT_NICE), Windows (GetLogicalProcessorInformationEx, the
 * thread's affinity and ideal processor, THREAD_PRIORITY_ABOVE_NORMAL),
 * macOS and iOS (no affinity: the user-interactive QoS class only). Anything
 * the OS refuses is logged once and left as it was; nothing needs root.
 */
#ifndef RELIFT_PLACE_H
#define RELIFT_PLACE_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Logical processors one core may have. */
#define RL_PLACE_SIBLINGS 8
/** @brief Logical processors the placement knows (Linux's CPU_SETSIZE). */
#define RL_PLACE_CPUS 1024

/** @brief One physical core: its logical processors, capacity (1024 = fastest kind) and whether the process may run on all of them. */
typedef struct rl_place_core {
    uint16_t cpu[RL_PLACE_SIBLINGS];
    uint8_t n;
    uint32_t capacity;
    bool allowed;
} rl_place_core;

/** @brief The core to keep for the render thread: an index into cores, or -1 for none (fewer than 4 big cores allowed). */
int rl_place_pick(const rl_place_core *cores, int n);

/**
 * @brief Reads the cores of a Linux sysfs tree at root (normally "/sys"): each cpuN's topology/core_cpus_list
 * (thread_siblings_list on older kernels) and cpu_capacity, with devices/cpu_core/cpus (Intel hybrid) marking the
 * performance cores when present. allowed has RL_PLACE_CPUS bits (the process's affinity). Returns the core count.
 */
int rl_place_read_sysfs(const char *root, const uint64_t *allowed, rl_place_core *out, int max);

/** @brief Parses a Linux cpu list ("0-7,16-23") into bits (RL_PLACE_CPUS of them); false when it does not parse. */
bool rl_place_parse_list(const char *s, uint64_t *bits);

/** @brief A guest thread's host thread starts (rl_thread_bind): kept off the render thread's core while placement is on. */
void rl_place_guest_thread(void);

/**
 * @brief Called by the render thread at its start and after each present with whether placement is on (a dev
 * switch can flip it at run time) and the presents so far: applies or undoes the placement on a change, and every
 * so often moves threads that inherited the render thread's core (driver workers it started) off it.
 */
void rl_place_render_tick(bool on, uint64_t presents);

/** @brief Threads other than the caller whose mask breaks the arm (on: may run on the kept core; off: held off it);
 * -1 when no core is kept or the host has no per-thread masks. */
int rl_place_impure(bool on);

#endif
