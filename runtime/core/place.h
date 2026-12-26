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
/** @brief 64-bit words of a mask of RL_PLACE_CPUS bits. */
#define RL_PLACE_WORDS (RL_PLACE_CPUS / 64)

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

/** @brief Startup-only role placement setting; off retains the render reservation. */
#define RL_PLACE_KEY "cpu.placement"

enum { RL_PLACE_AFFINITY = 1, RL_PLACE_UCLAMP = 2, RL_PLACE_HINT = 4 };

typedef enum rl_place_role {
    RL_PLACE_GUEST,
    RL_PLACE_REPLAY,
    RL_PLACE_PRESENT
} rl_place_role;

/** @brief Maps the configured enum choice to its requested arms. */
unsigned rl_place_role_arms(uint32_t choice);

/** @brief Selects fast allowed CPUs and returns the utilization floor, or 0 on uniform or unknown topology. */
uint32_t rl_place_role_plan(const rl_place_core *cores, int n, const uint64_t *allowed, uint64_t *fast);

/** @brief Whether a Linux clamp failure means later threads should not retry it. */
bool rl_place_clamp_unavailable(int error);

#if defined(__linux__)
/** @brief Registers the calling runtime thread and applies the selected role placement. */
void rl_place_role_enter(rl_place_role role);
#else
static inline void rl_place_role_enter(rl_place_role role) { (void)role; }
#endif

#if defined(__ANDROID__)
/** @brief Unregisters the calling thread at exit. */
void rl_place_role_leave(void);
/** @brief Whether Android frame timing should be sampled for the hint session. */
bool rl_place_hint_enabled(void);
/** @brief Reports one guest frame to the Android hint session. */
void rl_place_frame(uint64_t target_ns);
#else
static inline void rl_place_role_leave(void) {}
#endif

/** @brief A guest thread's host thread starts (rl_thread_bind): kept off the render thread's core while placement is on. */
void rl_place_guest_thread(void);

/**
 * @brief Splits the host's cores among guest emulated cores, the way each core of the console is its own processor:
 * a woken guest thread on one emulated core then never lands on, or displaces, the host CPU of a thread running on
 * another. Usable are the cores the process may run on wholly with no logical processor in avoid (the render
 * thread's core), taken fastest first and dealt in turn, so every set gets its share of the fast ones and SMT
 * siblings stay together. sets holds guest_cores masks of RL_PLACE_CPUS bits, disjoint, each within allowed.
 * Returns guest_cores, or 0 (sets cleared: the guest threads share the host's CPUs as before) when guest_cores is
 * below 2 or fewer usable cores than guest_cores remain.
 */
int rl_place_core_plan(const rl_place_core *cores, int n, const uint64_t *allowed, const uint64_t *avoid,
                       int guest_cores, uint64_t *sets);

/**
 * @brief Windows processor groups: a mask of RL_PLACE_CPUS bits numbers group g's processor k as bit g * 64 + k. The
 * group holding most of set's processors goes in *group and its processors of set in *mask, the form
 * SetThreadGroupAffinity takes. False when set is empty.
 */
bool rl_place_core_group(const uint64_t *set, uint16_t *group, uint64_t *mask);

/**
 * @brief rl_place_core_plan within the one processor group (64 processors, a word of the masks) that has the most
 * usable cores, the lowest such word on a tie, so every emulated core's set lies in one group, as a Windows thread's
 * affinity must. Returns 0 (sets cleared) when that group has fewer usable cores than guest_cores.
 */
int rl_place_core_plan_grouped(const rl_place_core *cores, int n, const uint64_t *allowed, const uint64_t *avoid,
                               int guest_cores, uint64_t *sets);

/**
 * @brief The calling guest thread's host thread now runs guest code for emulated core core of ncores: it is kept
 * to that core's host CPUs (rl_place_core_plan of the process's topology, allowed CPUs and render core, made once;
 * the plan and any fallback are logged once). A call for the core the thread is already on costs nothing. Linux and
 * Android: sched_setaffinity; Windows: SetThreadAffinityMask within the process's group. No effect where the plan
 * falls back, where the OS refuses (logged once, then not tried again), where role placement (cpu.placement) owns
 * the guest threads' affinity, and on hosts without thread affinity (macOS, iOS, WebAssembly).
 */
void rl_place_guest_core(int core, int ncores);

/**
 * @brief The calling guest thread leaves its scheduler to run host code without an emulated core (a host wait).
 * rl_place_guest_core, which a scheduler calls only for the thread that holds an emulated core, puts that thread in
 * the user-interactive QoS class on Apple hosts (the render thread's), so higher-QoS host work cannot take a holder's
 * CPU while it wakes another core. A scheduler that lets one thread run guest code per emulated core therefore has at
 * most one such thread running per core: the others are parked, waiting for a core. This puts the thread back in the
 * class it had. Other hosts keep a holder on its core's CPUs instead and do nothing here.
 */
void rl_place_guest_core_release(void);

#if defined(RL_CHECKS)
/** @brief Tests only: the next n QoS changes of rl_place_guest_core and rl_place_guest_core_release fail as if the host
 * refused them. */
void rl_place_test_fail_qos(int n);
#endif

/** @brief The host CPUs of emulated core core in the plan rl_place_guest_core uses; false when the plan falls back. */
bool rl_place_guest_core_set(int core, int ncores, uint64_t *set);

#if defined(__linux__)
/** @brief The policy a guest thread in policy current takes when the emulated cores share host CPUs: SCHED_BATCH for
 * SCHED_OTHER, current for any other (idle, batch, real-time, deadline stay as the process set them). */
int rl_place_batch_policy(int current);
#endif

/** @brief Moves a new shader worker off the render core if it inherited exactly that core's mask. */
void rl_place_compile_thread(void);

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
