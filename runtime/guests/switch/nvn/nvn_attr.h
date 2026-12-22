/**
 * @file nvn_attr.h
 * @brief Frame time attribution of the render thread (RELIFT_NVN_FRAME_ATTR=1; dev, lane and debug-key builds only).
 *
 * The render thread runs every NVN job the game threads post, and it ends each present: so the time from one present
 * it finishes to the next is the frame, and that time is spent in exactly one of these at each moment:
 *  - waiting for the game: idle with no job posted (the game thread had not posted the next one), or waiting for the
 *    NVN lock a game thread holds;
 *  - waiting for the GPU: inside vkWaitForFences, vkWaitSemaphores, vkQueueWaitIdle or vkDeviceWaitIdle;
 *  - waiting for the display: inside vkQueuePresentKHR or vkAcquireNextImageKHR;
 *  - busy (the render thread's own work): everything else, split by the Vulkan entry point it was in and otherwise by
 *    the innermost relift phase (the job's entry point, replay command kinds, pump, submit).
 * The time is charged from one clock mark to the next, so the parts of a frame sum to the frame exactly. Per present
 * the split goes to an optional CSV (RELIFT_NVN_ATTR_CSV), per A/B arm; the report adds per-arm totals of every part.
 * Off (the default) the hooks are one load and a not-taken branch; player packages (RL_NO_DEBUG_STUB) compile them out.
 *
 * Known-answer hook: RELIFT_NVN_ATTR_SPIN=<phase>:<us> spins that long each time the named phase begins (the test and a
 * run check that the time shows up in that phase and on the frame's busy part).
 */
#ifndef NVN_ATTR_H
#define NVN_ATTR_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/** @brief Whether attribution is on for this process (set once by nvn_attr_setup or a test). */
extern int nvn_attr_active;

/** @brief Reads RELIFT_NVN_FRAME_ATTR (and _CSV, _SPIN) once; true when on. */
bool nvn_attr_setup(void);
/** @brief Test hook: turns attribution on or off without the environment, and resets every total. */
void nvn_attr_force(int on);
/** @brief Test hook: spins ns each time phase begins (NULL: none). */
void nvn_attr_spin_set(const char *phase, int64_t ns);

/** @brief Makes the calling thread the attributed one (the render thread); its clock mark starts now. */
void nvn_attr_thread(void);
/** @brief Charges [t0, t1) of the attributed thread to part (a Vulkan command id, or NVN_ATTR_IDLE / NVN_ATTR_LOCK). */
void nvn_attr_span(unsigned part, int64_t t0, int64_t t1);
/** @brief Charges the last ns (ending now) to part. */
void nvn_attr_span_ending_now(unsigned part, int64_t ns);
/** @brief Enters and leaves a named phase (a string literal; phases nest, time goes to the innermost). */
void nvn_attr_begin(const char *phase);
void nvn_attr_end(void);
/** @brief Charges the time since the last mark (a phase change, a Vulkan call's end or a mark) to segment (a string
 * literal), inside the current phase: for code already split by marks, such as a draw's phases. */
void nvn_attr_mark(const char *segment);
/** @brief Adds ns to the sampled estimate of piece (one call in 256 of a per-command piece; reported times 256, outside
 * the frame's split). Each call counts one sample. */
void nvn_attr_sample(const char *piece, int64_t ns);
void nvn_attr_item_begin(uint64_t seq, const char *entry, uint32_t cmds, uint64_t pool, uint64_t start, bool waited);
void nvn_attr_item_end(bool waited);
void nvn_attr_items_set(FILE *f, int64_t min_ns);
/** @brief Ends a present on the attributed thread: the frame since the last one is split and filed under arm (-1: no A/B). */
void nvn_attr_present(int arm);
/** @brief Logs the per-present split since the last report, per arm, and rewrites the totals file. */
void nvn_attr_report(void);

/** @brief Cumulative totals of one arm (0, 1, or 2 for no A/B), for tests and the report. */
typedef struct nvn_attr_totals {
    uint64_t presents;
    uint64_t frame_ns, game_ns, gpu_ns, display_ns, busy_ns, cpu_ns;
} nvn_attr_totals;
void nvn_attr_totals_get(int arm, nvn_attr_totals *out);
/** @brief Cumulative ns and entries of a phase (by name) or Vulkan call (by its name) for arm; false if never seen. */
bool nvn_attr_part_get(int arm, const char *name, uint64_t *ns, uint64_t *n);

/** @brief The A/B arm now (nvn_vk.c): 0 or 1, -1 without an A/B. */
int nvn_ab_arm_now(void);

/** @brief The non-Vulkan parts, numbered after the Vulkan commands. */
enum { NVN_ATTR_IDLE = 0x10000, NVN_ATTR_LOCK };

#if defined(RL_NO_DEBUG_STUB)
#define NVN_ATTR_ON() 0
#else
#define NVN_ATTR_ON() __builtin_expect(nvn_attr_active > 0, 0)
#endif

#endif
