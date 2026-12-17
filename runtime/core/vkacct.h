/**
 * @file vkacct.h
 * @brief Vulkan object accounting for every device relift makes, for any guest (dev builds; .work/design/gpu-accounting.md).
 *
 * rl_hostlib_vulkan_gipa hands out rl_vkacct_wrap_gipa's wrapper, so every vkGetDeviceProcAddr and every create and
 * destroy of device memory, images, buffers, image views, samplers, descriptor pools and sets, pipelines and command
 * pools goes through a counting wrapper that keeps the call site (the wrapper's return address). rl_vkacct_present
 * (called by the core presenter once per present) closes windows of presents. After a warm-up, a site that creates
 * memory, images, buffers or pipelines in at least 1/8 of a window's presents, or spends 0.05 ms per present in those
 * calls, in two windows in a row while destroying at least half of what it makes (or in four in a row: a leak), is
 * logged once (`vk churn:`), with its function and rate: in steady state these should be zero. Each window
 * that saw any steady creation of those kinds logs every such site (`vk churn site:`) with its rate and ms per present,
 * so slower churn under the alarm still shows, plus the accounting's own measured cost (`vk accounting cost:`).
 *
 * Environment: RELIFT_VK_CHURN=0 turns it off (the real loader is handed out; nothing is wrapped);
 * RELIFT_VK_CHURN_WARMUP=<presents> (300) and RELIFT_VK_CHURN_WINDOW=<presents> (300); RELIFT_VK_ACCT=1 also logs
 * every window's sites of every kind and the warm-up totals.
 *
 * Built out of player packages (RL_NO_DEBUG_STUB): the functions are then empty inlines.
 */
#ifndef RELIFT_CORE_VKACCT_H
#define RELIFT_CORE_VKACCT_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief Object kinds the accounting counts. */
typedef enum rl_vkacct_kind {
    RL_VKACCT_MEMORY,
    RL_VKACCT_IMAGE,
    RL_VKACCT_BUFFER,
    RL_VKACCT_IMAGE_VIEW,
    RL_VKACCT_SAMPLER,
    RL_VKACCT_DESCRIPTOR_POOL,
    RL_VKACCT_DESCRIPTOR_SET,
    RL_VKACCT_PIPELINE,
    RL_VKACCT_COMMAND_POOL,
    RL_VKACCT_KIND_N
} rl_vkacct_kind;

/** @brief One call site's totals (rl_vkacct_site_get). */
typedef struct rl_vkacct_site_stats {
    rl_vkacct_kind kind;
    uintptr_t at;
    uint64_t made, gone, bytes;
    uint64_t steady_made;
    bool alarmed;
} rl_vkacct_site_stats;

#if !defined(RL_NO_DEBUG_STUB)

/** @brief The gipa to hand out instead of gipa: its accounting wrapper, or gipa itself when accounting is off. */
RL_RUNTIME_API void *rl_vkacct_wrap_gipa(void *gipa);
/**
 * @brief A wrapper of its own that sits above the accounting's (a layer's timing or memory-site table) names the call
 * site it was called from, so the next wrapped call on this thread is counted there instead of at the wrapper.
 */
RL_RUNTIME_API void rl_vkacct_from(uintptr_t at);
/** @brief Where a present tick comes from: a guest's own frame (rl_frame_presented) or the core presenter. */
enum { RL_VKACCT_FROM_GUEST, RL_VKACCT_FROM_PRESENTER };
/**
 * @brief Marks one present; closes a window every RELIFT_VK_CHURN_WINDOW presents. Once a guest frame has ticked, the
 * presenter's ticks are ignored (headless runs have no presenter; windowed runs would otherwise count twice).
 */
RL_RUNTIME_API void rl_vkacct_tick(int from);
/** @brief rl_vkacct_tick from the presenter (tests, and guests without their own frame). */
static inline void rl_vkacct_present(void) { rl_vkacct_tick(RL_VKACCT_FROM_PRESENTER); }
/** @brief Whether the wrappers are handed out. */
RL_RUNTIME_API bool rl_vkacct_on(void);
/** @brief Number of call sites seen; rl_vkacct_site_get(i) reads site i. */
RL_RUNTIME_API uint32_t rl_vkacct_sites(void);
RL_RUNTIME_API bool rl_vkacct_site_get(uint32_t i, rl_vkacct_site_stats *out);
/** @brief The accounting's own measured cost so far, in ns, and the wrapped calls it counted. */
RL_RUNTIME_API void rl_vkacct_cost(uint64_t *ns, uint64_t *calls);
/** @brief Names the function holding address at (dladdr, then the running file's ELF symbol table). */
RL_RUNTIME_API bool rl_vkacct_symbol(uintptr_t at, char *out, uint32_t size);
/** @brief Tests: forgets everything and reads the environment again, with warm-up and window in presents (0: env). */
RL_RUNTIME_API void rl_vkacct_test_reset(uint32_t warmup, uint32_t window);
/** @brief Tests: also hands every report line to fn (NULL stops). */
RL_RUNTIME_API void rl_vkacct_test_sink(void (*fn)(const char *line));

#else

static inline void *rl_vkacct_wrap_gipa(void *gipa) { return gipa; }
static inline void rl_vkacct_tick(int from) { (void)from; }
static inline void rl_vkacct_present(void) {}
static inline bool rl_vkacct_on(void) { return false; }
static inline void rl_vkacct_from(uintptr_t at) { (void)at; }

#endif

#endif
