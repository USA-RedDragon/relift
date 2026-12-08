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
/** @brief Waits until every item posted before the call has finished (not ones posted while it waits); at once from the worker itself or when none is pending. */
void nvn_async_drain(void);
/** @brief Total time guest threads waited in nvn_async_drain, ns. */
uint64_t nvn_async_drain_ns(void);
/**
 * @brief Whether object lifetimes wait only for the queued replay that can see them (pool, texture, program and
 * sampler initialize; program, sampler and pool finalize queued behind replay). Always in player packages
 * (RL_NO_DEBUG_STUB); dev, lane and debug-key builds take RELIFT_NVN_DRAIN_NARROW=0 for the old unconditional drains
 * and RELIFT_NVN_AB=DRAIN_NARROW:<n> for an in-run A/B.
 */
bool nvn_async_narrow_drains(void);
/**
 * @brief Runs run(arg) where queued replay sees it in post order: as an item behind the work queued now, or at once
 * when none is queued (or on the worker). For a change queued replay must not see early (an object's free): the work
 * posted before it still sees the object, the game does not wait. True when it was queued.
 */
bool nvn_async_defer(const char *entry, nvn_async_fn run, void *arg);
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
/**
 * @brief Why a wait made on the guest's behalf was made (RELIFT_NVN_DRAIN_WHY): the rule that forced it. A wait with
 * no rule named before it is NVN_WHY_UNCOND (the code waits with no condition, e.g. every DRAIN-class proc).
 */
typedef enum {
    NVN_WHY_UNCOND = 0,
    /** @brief A queued item names a range overlapping the object's: range, item post number and command index. */
    NVN_WHY_RANGE,
    /** @brief The object is made again over a live one (obj). */
    NVN_WHY_REMADE,
    /** @brief A GPU write to the range may be pending. */
    NVN_WHY_GPU_WRITE,
    /** @brief The call needs the worker or device idle (a finish, a fence, a finalize returning the memory). */
    NVN_WHY_IDLE,
    NVN_WHY_KINDS
} nvn_why_kind;

/** @brief One recorded wait. */
typedef struct nvn_why_rec {
    nvn_why_kind kind;
    /** @brief The proc the guest called (or the runtime site) and the wait's own site (drain, prev-present, idle). */
    const char *proc, *site, *what;
    /** @brief RANGE: the overlapping queued range [lo, hi), the item's post number and its command index (-1 none). */
    uint64_t lo, hi, seq, obj;
    int64_t cmd;
    uint64_t wait_ns, present, host_tid, guest_tid, guest_entry;
    /** @brief The items the wait found queued (and running) and the entry point of the oldest. */
    uint32_t queued;
    const char *oldest;
    /** @brief The render work ahead of the wait: estimated ms (each item kind's mean run time, the running item's
     * time left) and the top kinds with their counts and estimated ms. */
    double ahead_ms;
    char ahead[200];
    /** @brief The item the worker was running when the wait began and how long it had run (ms). */
    const char *running;
    double running_ms;
    /** @brief Items other threads posted while the wait ran (a drain to idle waits for those too). */
    uint32_t posted_during;
} nvn_why_rec;

/** @brief A range a queued item names, for the range rule: [lo, hi) and the command index within the item. */
typedef struct nvn_async_range {
    uint64_t lo, hi;
    int64_t cmd;
} nvn_async_range;

/** @brief RELIFT_NVN_DRAIN_WHY=1 or =<dump ms> (debug only; off costs one load per wait). */
bool nvn_why_on(void);
/** @brief Test hook: forces the recorder on with a dump threshold in µs (>= 0), or back to the setting (-1). */
void nvn_why_force(int64_t dump_us);
/** @brief Names the proc the calling thread is in, for the waits it makes next (the DRAIN wrap calls it). */
void nvn_why_proc(const char *proc);
/** @brief nvn_why_proc for the whole of a DRAIN-class proc's call: every wait inside it is named after it; NULL ends it. */
void nvn_why_wrap(const char *proc);
/** @brief Names the rule that forces the calling thread's next wait. */
void nvn_why_set(nvn_why_kind kind, uint64_t lo, uint64_t hi, uint64_t obj, const char *what);
/**
 * @brief The range rule's check: if a queued item names a range overlapping [addr, addr + size), names it as the
 * reason for the calling thread's next wait and returns true. Nothing when the recorder is off.
 */
bool nvn_why_object(uint64_t addr, uint64_t size);
/** @brief nvn_async_post_at for an item that names guest ranges (n at most 8, copied). */
bool nvn_async_post_ranges(const char *entry, nvn_async_fn run, void *arg, const nvn_async_range *r, uint32_t n);
/** @brief Records a wait of ns made at site (the reason set before it, else unconditional). */
void nvn_why_wait(const char *site, int64_t ns, uint32_t queued, const char *oldest);
/** @brief The census of the work ahead of a wait (queued, oldest, ahead_ms, ahead); filled by the drains. */
typedef struct nvn_why_ahead {
    uint32_t queued;
    const char *oldest;
    double ms;
    char kinds[200];
    const char *running;
    double running_ms;
    uint32_t posted_during;
} nvn_why_ahead;
/** @brief A present passed: logs the summary of the present's waits and moves the present number on. */
void nvn_why_present(void);
/** @brief Test hook: the last wait recorded (false when none since the recorder came on). */
bool nvn_why_last(nvn_why_rec *out);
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

/**
 * @name Span checks (RELIFT_NVN_POOL_USE=1 with RELIFT_NVN_DRAIN_WHY): for each pool initialize or finalize that waits
 * for the worker, whether the items it waited for touched the pool's guest span when they replayed (buffer and texture
 * addresses the replay resolved), which item and command first did, and how many ran a WIDE program (one reaching
 * memory through the pool table, built addresses or bindless handles, which no address list names). Per present, the
 * submits that ran a wide program and those whose every reach was a resolved address.
 * @{
 */
/** @brief Whether span checks are on (both RELIFT_NVN_POOL_USE and RELIFT_NVN_DRAIN_WHY). */
bool nvn_span_on(void);
/** @brief Before a wait: checks the items queued now (and the one running) against [lo, hi) as they replay. */
void nvn_span_check_begin(const char *proc, uint64_t lo, uint64_t hi);
/** @brief After the wait: logs what the check found (every checked item has finished by then) and ends it. */
void nvn_span_check_end(void);
/** @brief On the worker: the replay resolved guest bytes [guest, guest + size). */
void nvn_span_touch(uint64_t guest, uint64_t size);
/** @brief On the worker: the replay ran a program reaching memory through the pool table, built stores or bindless. */
void nvn_span_wide(bool table, bool store, bool bindless);
/** @brief On the worker: the next program's built-address stores were bounded by its store-range records (and touched). */
void nvn_span_store_ranged(void);
/** @brief On the worker: the command the replay runs now (for naming the first touch). */
void nvn_span_cmd(uint32_t op);
/** @brief The per-present line of submit counts (named vs wide); called at each present. */
void nvn_span_present(uint64_t present);
/** @brief Test hooks: force on or off (-1: from the environment) and run item-end accounting. */
void nvn_span_force(int on);
void nvn_span_item_done(uint64_t seq, const char *entry);
/** @brief What the last ended check found. */
typedef struct nvn_span_result {
    uint32_t items, hits, wide;
    uint64_t first_seq;
    uint32_t first_op;
} nvn_span_result;
/** @brief The last ended check's result; false when none ended yet. */
bool nvn_span_last(nvn_span_result *out);
/** @} */

struct rl_ctx;
/** @brief The guest address just above the worker's scratch stack (0 until the layer reserved it). */
void nvn_async_set_stack(uint64_t top);
/** @brief A copy of the guest context for a queued item, its stack pointer on the worker's own stack; free it after. */
struct rl_ctx *nvn_async_snapshot(const struct rl_ctx *c);

#endif
