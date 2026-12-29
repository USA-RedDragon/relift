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
bool nvn_async_post_wait(const char *entry, nvn_async_fn run, void *arg);
uint64_t nvn_async_guest_progress(void);
/** @brief A sync-backed acquire can return the index one present ahead; its signal stays in FIFO order. */
bool nvn_async_post_acquire(nvn_async_fn run, void *arg);
/**
 * @brief RELIFT_NVN_RENDER_THREAD=1 (default off; an nvn_flag, so RELIFT_NVN_AB=RENDER_THREAD:n flips it at presents):
 * the replay worker is the render thread. It owns every replay and device wait: each queue entry (submit, fence and
 * wait syncs, present, acquire, event pump, nvnSyncWait's settle, nvnQueueFinish) posts a job and waits for it.
 */
bool nvn_render_thread_on(void);
/**
 * @brief With the render thread on, the game can run past nvn_rt_ahead_entry jobs. Replay reads memory live:
 * storage in use by a submitted command stays live until the guest's fence completes. A sync-backed acquire
 * can return the next index before the last present runs, but the signal and later work stay in FIFO order.
 * An acquire without a sync, QueueFinish and ordinary drained procs still wait for earlier jobs.
 */
bool nvn_rt_ahead_on(void);
/** @brief Whether the render thread lets the game run on past a job of entry with RELIFT_NVN_RT_AHEAD on. */
bool nvn_rt_ahead_entry(const char *entry);
/** @brief Test hook: forces RELIFT_NVN_RT_AHEAD on (1) or off (0), or back to its setting (-1). */
void nvn_rt_ahead_force(int on);
/** @brief Test hook: forces queued texture/image/sampler registrations on (1), off (0), or back to the setting (-1). */
void nvn_reg_queued_force(int on);
/** @brief Whether the render thread may be on in this run (RELIFT_NVN_RENDER_THREAD set or named by the A/B). */
bool nvn_render_thread_configured(void);
/** @brief Test hook: forces the render thread on (1) or off (0), or back to its setting (-1). */
void nvn_render_thread_force(int on);
/** @brief Logs the render thread's jobs by entry point and the NVN lock's waits by thread kind per present over frames presents. */
void nvn_render_thread_report(double frames);
/** @brief Waits until every item posted before the call has finished (not ones posted while it waits); at once from the worker itself or when none is pending. */
void nvn_async_drain(void);
/** @brief Test worker rendezvous: wait up to ms for the caller to begin draining pending replay. */
bool nvn_async_await_drain_for_test(unsigned ms);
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
bool nvn_async_adjacent_submit(uint64_t queue);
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

/**
 * @name Pool span waits (RELIFT_NVN_POOL_SPAN, a dev-only nvn_flag; always on in player builds): a pool initialize or
 * finalize waits for the last queued item that may reach the pool's span, not for every item, and its device wait
 * for the batch that item and the finished replay that reached the span recorded into, not for an idle device.
 * An item may reach the span when it is not a submit, fence, sync wait, present, texture registration or command
 * handle finalize; or when a command of its submit names an address in the span (an argument or recorded bytes);
 * or when a draw or dispatch runs while the queue's bound state may name one (the state after the last finished
 * item, or any bind queued since); or when a draw or dispatch runs a program whose module reaches memory through the
 * pool table, built addresses or bindless handles, or whose module the replay has not met yet (WIDE), except a direct
 * dispatch of a program whose built-address stores are affine entries from its storage slots, all outside the span.
 * A span holding texture storage is reached only through the textures commands name: a bank 2 handle or image id
 * bound (registered to a texture with storage in the span at the call or by a queued registration), a texture object
 * (copies, clears, downsamples, render targets), a draw or dispatch while the queue's state names one, a present of
 * a window texture in it; a program reading handles it cannot name (bindless, register, other banks) is WIDE there.
 * A span holding a texture or sampler pool keeps the full drain and device idle.
 * @{
 */
struct nvn_cmdset;

typedef enum { NVN_IND_CPU, NVN_IND_COMPUTE, NVN_IND_COPY } nvn_indirect_source;
void nvn_indirect_write(uint64_t guest, uint64_t size, nvn_indirect_source source);
void nvn_indirect_force(int on);
struct nvn_indirect_snap;
struct nvn_indirect_snap *nvn_indirect_take(const uint8_t *mem, const struct nvn_cmdset *set);
uint64_t nvn_indirect_sequence(void);
const char *nvn_indirect_report(uint64_t guest, const uint32_t words[5], uint32_t size, uint64_t read_seq,
                                bool multi, uint32_t ordinal, uint32_t stride, const char *fallback, bool pending);
struct nvn_iface_rec;
struct nvn_span_load;
/** @brief Whether pool span waits are on. */
bool nvn_pool_span_on(void);
/** @brief Test hook: force on (1) or off (0); -1 back to the flag. */
void nvn_pool_span_force(int on);
/** @brief nvn_async_post_at for a submit of command set s to queue: the span wait reads its commands. */
bool nvn_async_post_submit(const char *entry, nvn_async_fn run, void *arg, uint64_t queue, const struct nvn_cmdset *s);
/** @brief Kinds of guest bytes reached through objects. */
enum { NVN_IND_TEXTURE, NVN_IND_DESCRIPTORS, NVN_IND_CODE, NVN_IND_KINDS };
/** @brief Guest bytes [lo, hi) are reached through objects of kind (NVN_IND_*), not addresses commands name. */
void nvn_span_indirect(int kind, uint64_t lo, uint64_t hi);
/** @brief The first kind with bytes in [lo, hi) named by nvn_span_indirect, or -1. */
int nvn_span_indirect_in(uint64_t lo, uint64_t hi);
/** @brief nvn_span_indirect_in over the kinds whose bit is set in kinds. */
int nvn_span_indirect_in_kinds(uint64_t lo, uint64_t hi, unsigned kinds);
/** @brief On the worker: the replay met the module with key key; wide when it reaches memory without an address. */
void nvn_span_learn(const char *key, bool wide);
/** @brief On the worker: the module with key key reaches textures it cannot name by bank 2 handle (register or
 * bindless handles, handles in other banks): it may reach any texture's storage. */
void nvn_span_learn_tex(const char *key, bool tex_wide);
/** @brief On the worker: every store of the module with key key through a built address is one of its n (at most 4)
 * NVN_IFACE_STORE_AFFINE entries recs[5 * i..] from compute storage slot slot[i]'s address, with workgroup size
 * block (from its control section); it reaches memory otherwise only through what it binds. */
void nvn_span_learn_affine(const char *key, const uint32_t block[3], uint32_t n, const uint32_t *slot,
                           const struct nvn_iface_rec *recs, uint32_t nl, const struct nvn_span_load *loads);
/** @brief nvn_vk.c: the address bound to compute uniform buffer slot slot in queue qi's copied state. */
uint64_t nvn_vk_span_ubo(int qi, uint32_t slot);
/** @brief nvn_tex.c: the registered texture ids whose storage may lie in [lo, hi), malloc'd (n of them); NULL with n
 * UINT32_MAX when out of memory. */
uint32_t *nvn_tex_ids_in(uint64_t lo, uint64_t hi, uint32_t *n);
/** @brief nvn_tex.c: 1 when the texture object at tex has storage that may lie in [lo, hi), 0 not, -1 not a texture. */
int nvn_tex_obj_in(uint64_t tex, uint64_t lo, uint64_t hi);
/** @brief nvn_tex.c: for a queued texture registration (run, arg): its id and texture, and in = whether that texture's
 * storage may lie in [lo, hi). False for any other item. */
bool nvn_tex_reg_item(nvn_async_fn run, void *arg, uint32_t *id, uint64_t *tex, int *in, uint64_t lo, uint64_t hi);
/** @brief nvn_window.c: for a queued present (run, arg): the texture it presents. False for any other item. */
bool nvn_window_present_item(nvn_async_fn run, void *arg, uint64_t *texture);
/** @brief The compute storage slot address of copied state qi, and its render targets' storage as n [lo, hi) pairs
 * (colors then depth; an empty pair for none). */
uint64_t nvn_vk_span_storage(int qi, uint32_t slot);

const uint64_t *nvn_vk_span_rts(int qi, uint32_t *n);
/** @brief The texture and image handle words of copied state qi (every stage's bank 2 and image ids), n words. */
const uint32_t *nvn_vk_span_handles(int qi, uint32_t *n);
/** @brief What a span wait found. */
typedef struct nvn_span_wait {
    /** @brief Whether the narrow wait was made (false: the caller keeps the full drain and device idle). */
    bool narrow;
    /** @brief Items unfinished at the call, the post number waited for (0: none), and the place of that item. */
    uint32_t items, upto_pos;
    uint64_t upto;
    /** @brief Items that may reach the span, by reason: a named address, the queue's bound state, a wide program, an
     * item kind that names nothing. */
    uint32_t named, carried, wide, other;
    /** @brief What ended the wait: "named", "carried", "wide", "entry" or "none"; the wide program's key (16 hex). */
    const char *ended_by;
    char wide_key[17];
    const char *entry;
    /** @brief The span holds texture storage and the wait named its textures (texture ids and objects); dispatches of
     * affine-store programs the wait found to write outside the span. */
    bool texture;
    uint32_t affine_clear;
    /** @brief The batch the device must finish before the span's pages go (0: none in flight). */
    uint64_t vk;
    /** @brief Where the replay wait went (ms): the item running at the call, the items after it up to the one waited
     * for (their own run time on the render thread), and the rest (the render thread between items). */
    double total_ms, running_ms, items_ms, gap_ms;
    /** @brief The three longest items waited for: entry, run ms, place in the queue (1 = first after the running one),
     * commands (submits). */
    struct {
        const char *entry;
        double ms;
        uint32_t pos, cmds;
    } top[3];
} nvn_span_wait;
/**
 * @brief Waits for the items that may reach guest [lo, hi) (pool object obj) to finish replay. Fills out; when
 * out->narrow is false nothing was waited for and the caller drains as before.
 */
void nvn_async_wait_span(const char *proc, uint64_t lo, uint64_t hi, uint64_t obj, nvn_span_wait *out);
/** @brief Waits for the device through batch vk (nvn_span_wait.vk); false when it cannot and the caller idles it. */
bool nvn_span_device_wait(uint64_t vk);
/** @brief nvn_vk.c, on the worker: copies the queue states for a span wait (the worker alone writes them). */
void nvn_vk_span_snap(void);
/** @brief The copied state's index of queue, -1 when the replay never ran it. */
int nvn_vk_span_queue(uint64_t queue);
/** @brief Whether a word of copied state qi lies in one of the n ranges [lo[i], hi[i]). */
bool nvn_vk_span_state_names(int qi, const uint64_t *lo, const uint64_t *hi, uint32_t n);
/** @brief The code address the copied state qi binds to stage. */
uint64_t nvn_vk_span_code(int qi, uint32_t stage);
/**
 * @brief nvn_dev.c: the GPU address ranges of the pool table's spans over guest [lo, hi), at most max (UINT32_MAX
 * when more); last_vk is set to 0 (reserved).
 */
uint32_t nvn_pool_gpu_spans(uint64_t lo, uint64_t hi, uint64_t *glo, uint64_t *ghi, uint32_t max, uint64_t *last_vk);
/** @brief The last span wait (tests). */
bool nvn_span_wait_last(nvn_span_wait *out);
/** @brief Per-present report line (RELIFT_NVN_DRAIN_WHY): span waits and what ended them. */
void nvn_span_wait_report(uint64_t present);
/** @} */

struct rl_ctx;
/** @brief The guest address just above the worker's scratch stack (0 until the layer reserved it). */
void nvn_async_set_stack(uint64_t top);
/** @brief A copy of the guest context for a queued item, its stack pointer on the worker's own stack; free it after. */
struct rl_ctx *nvn_async_snapshot(const struct rl_ctx *c);

#endif
