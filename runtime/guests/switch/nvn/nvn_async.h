/**
 * @file nvn_async.h
 * @brief The replay worker of RELIFT_NVN_ASYNC_REPLAY: in-order items and a drain.
 */
#ifndef NVN_ASYNC_H
#define NVN_ASYNC_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*nvn_async_fn)(void *arg);

/** @brief Whether RELIFT_NVN_ASYNC_REPLAY=1 (default off). */
bool nvn_async_enabled(void);
/** @brief Queues run(arg) behind every earlier item; the worker thread starts on the first. False when it cannot be queued. */
bool nvn_async_post(nvn_async_fn run, void *arg);
/**
 * @brief nvn_async_post for the NVN entry point entry (a string literal, counted per present). With the render thread
 * on, a game thread then waits, holding no NVN lock and off its core, until the worker finished the item.
 */
bool nvn_async_post_at(const char *entry, nvn_async_fn run, void *arg);
/**
 * @brief RELIFT_NVN_RENDER_THREAD=1 (default off; an nvn_flag, so RELIFT_NVN_AB=RENDER_THREAD:n flips it at presents):
 * the replay worker is the render thread. It owns every replay and device wait: each queue entry (submit, fence and
 * wait syncs, present, acquire, event pump, nvnSyncWait's settle, nvnQueueFinish) posts a job and waits for it.
 */
bool nvn_render_thread_on(void);
/**
 * @brief RELIFT_NVN_RT_AHEAD=1 (default off, an nvn_flag; only with RELIFT_NVN_CAPTURE=1): with the render thread on,
 * the game does not wait for the jobs of entry points whose results it never reads (nvn_rt_ahead_entry: submit,
 * event signal, fence and wait syncs, present, finalize). Each job reads guest memory as the capture taken when it
 * was posted, so the game's later CPU writes do not reach it; entry points that return results (acquire, nvnSyncWait,
 * nvnQueueFinish) and every other proc's drain still wait for every job before them, so the game's own nvnSyncWait
 * is its frame wait.
 */
bool nvn_rt_ahead_on(void);
/** @brief Whether the render thread lets the game run on past a job of entry with RELIFT_NVN_RT_AHEAD on. */
bool nvn_rt_ahead_entry(const char *entry);
/** @brief Test hook: forces RELIFT_NVN_RT_AHEAD on (1) or off (0), or back to its setting (-1). */
void nvn_rt_ahead_force(int on);
/** @brief Whether the render thread may be on in this run (RELIFT_NVN_RENDER_THREAD set or named by the A/B). */
bool nvn_render_thread_configured(void);
/** @brief Test hook: forces the render thread on (1) or off (0), or back to its setting (-1). */
void nvn_render_thread_force(int on);
/** @brief Logs the render thread's jobs by entry point and the NVN lock's waits by thread kind per present over frames presents. */
void nvn_render_thread_report(double frames);
/** @brief Waits until every posted item has finished; at once from the worker itself or when none is pending. */
void nvn_async_drain(void);
/** @brief Total time guest threads waited in nvn_async_drain, ns. */
uint64_t nvn_async_drain_ns(void);
/** @brief RELIFT_NVN_DRAIN=narrow (default off): nvnMemoryPoolInitialize and nvnTextureInitialize drain the worker only when the new object could be seen by queued replay. */
bool nvn_async_narrow_drains(void);
/**
 * @brief RELIFT_NVN_DRAIN_STATS=1: every proc that drains the worker is counted, with or without the worker: its calls,
 * the calls that found work pending and the time they waited. The census of what a render thread with no drains must
 * turn into jobs or answer on the game's thread.
 */
bool nvn_drain_stats_on(void);
/** @brief Counts one call of the draining proc name (slot: its registry index, -1 at first), or one drain of waited ns. */
void nvn_drain_count(const char *name, int *slot, int64_t waited, bool drained);
/**
 * @brief Waits for the worker to finish the items posted up to the present before the last one posted: what a game
 * thread may read back without a sync of its own is the work of the frame its frame wait has let it past, not the
 * frame it has just handed over (the reference recompiler waits only for the part that writes the range).
 */
void nvn_async_drain_prev_present(void);
/** @brief Logs the draining procs by calls per present over frames presents and clears the counts. */
void nvn_drain_stats_report(double frames);
/** @brief Whether the calling thread is the worker. */
bool nvn_async_on_worker(void);
/** @brief On the worker, the post number of the item it runs (items posted before it have smaller ones); 0 elsewhere. */
uint64_t nvn_async_replay_seq(void);
/** @brief How many items were posted so far: an item posted from now on has a larger post number. */
uint64_t nvn_async_posted(void);
/** @brief How many items the worker finished, in post order: every item numbered up to it is done. */
uint64_t nvn_async_finished(void);
/** @brief Items posted and not finished. */
uint32_t nvn_async_pending(void);

struct rl_ctx;
/** @brief The guest address just above the worker's scratch stack (0 until the layer reserved it). */
void nvn_async_set_stack(uint64_t top);
/** @brief A copy of the guest context for a queued item, its stack pointer on the worker's own stack; free it after. */
struct rl_ctx *nvn_async_snapshot(const struct rl_ctx *c);

#endif
