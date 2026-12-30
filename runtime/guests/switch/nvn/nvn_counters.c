#include "nvn_memory.h"
/**
 * @file nvn_counters.c
 * @brief NVN GPU counters on the host device.
 *
 * nvnCommandBufferResetCounter zeroes a counter and nvnCommandBufferReportCounter writes its value and a timestamp
 * (16 bytes) to a GPU address. The timestamp word counts ticks of the console's 19.2 MHz GPU timer, as its GPU writes
 * it (nvnDeviceGetTimestampInNanoseconds converts; a game may also read the word and convert it itself). The driver's ResetCounter writes only a CLEAR_REPORT_VALUE method (SDK 22.2.0): the
 * counter restarts from zero and no memory changes. The timestamp (type 0) is the guest clock. Every other type
 * counts what the draws since its reset did: once a queue has reset one, each of its draws runs inside an occlusion
 * query and a pipeline statistics query, and a report reads the batch back and adds each statistic to the counters it
 * feeds. The timestamp at the top of the pipe (type 16) is the same clock as type 0: relift runs a command set's work in order, so the top and the bottom of the pipe are one moment. The statistic of each NVN counter is the one Vulkan names alike: samples passed, input assembly vertices and
 * primitives, vertex, tessellation control, tessellation evaluation, geometry and fragment invocations, geometry
 * primitives, and the clipper's input and output primitives. Without geometry, tessellated primitives are the
 * clipper's input; ordinary draws generate their assembled primitives. A geometry stage counts its own output.
 * Native transform feedback contributes the stream query's accepted count; memory captures add complete
 * primitives after settling the batch (nvn_xfb_draw_finish).
 *
 * A report does not wait for the device: it writes a GPU timestamp query where it sits in the command stream, and
 * once the batch finished, its completion adds the queries of the draws before each report (and zeroes a counter at
 * each reset) in stream order and writes each report's value and moment, on the guest clock, to its address, as the
 * console's GPU writes it when it reaches the report: the value is what the waiting path read back at the same place.
 * A reports thread runs the completion as soon as the batch's timeline value is reached, so a guest spinning on the
 * memory sees it then, and a wait on the batch runs it itself if the thread has not, so no wait depends on that
 * thread waking. A GPU timestamp becomes a guest time through a pair of the GPU clock and the guest clock's host clock
 * read at one moment when the batch is submitted (VK_KHR_calibrated_timestamps), so a report's time is when the GPU
 * reached it. Where the host has no such pair (nvn_vk_calibrate false) the fallback takes the batch's last timestamp
 * as the moment the reports thread saw the fence signal, which is late by that thread's wake-up. A wait on the batch (nvn_vk_settle and everything that waits for the device) returns only after its
 * reports are written. In fixed-step mode a report still waits for the device and takes the guest clock then, so
 * runs repeat exactly.
 */
#include "nvn_cond_spv.h"
#include <relift/thread_name.h>
#include "nvn_capture.h"
#include "nvn_async.h"
#include "nvn_vk.h"
#include "vkdev.h"

#include <pthread.h>
#include <stdlib.h>
#include <time.h>

#define BATCH 1024u
#define STATS 10u

/** @brief Each slot's draws in queries: the pools, the slots used, and each one's queue and stages. */
static struct qslot {
    VkQueryPool occ, stats, xfb;
    bool xfb_tried, has_xfb[BATCH];
    uint32_t pending;
    uint32_t ended;
    /** @brief Queries the completion read, which the slot's next batch resets first. */
    uint32_t dirty;
    nvn_gfx *owner[BATCH];
    uint8_t tess[BATCH];
    uint32_t geom[BATCH]; /* GS invocations per input primitive; zero without a GS. */
    /** @brief Whether the slot's draws ran inside a pipeline statistics query too (stats_needed). */
    uint8_t has_stats[BATCH];
    /** @brief Transform feedback stream query results: primitives written, then primitives needed. */
    uint64_t feedback[BATCH][2];
} qs[NVN_SLOTS];

/** @brief The counter types the pipeline statistics query feeds: all but the timestamps and samples passed. */
#define STATS_TYPES (~((1u << 0) | (1u << NVN_COUNTER_SAMPLES_PASSED) | (1u << NVN_COUNTER_TIMESTAMP_TOP)))

/** @brief The slot the counters record into (nvn_counters_slot). */
static uint32_t rec;

/**
 * @brief The replay thread's: why the counters of the range being replayed in place would have made a range prepared
 * elsewhere replay in place (bits 1 << NVN_CC_*), taken and cleared at each range's end (nvn_counters_range_take).
 */
static uint32_t cc_would;

static bool pools(void)
{
    if (qs[rec].occ)
        return true;
    cc_would |= 1u << NVN_CC_POOL;
    VkQueryPoolCreateInfo oi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                 .queryType = VK_QUERY_TYPE_OCCLUSION,
                                 .queryCount = BATCH };
    VkQueryPoolCreateInfo si = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                 .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
                                 .queryCount = BATCH,
                                 .pipelineStatistics = 0x3ffu };
    if (VK(vkCreateQueryPool)(g.dev, &oi, NULL, &qs[rec].occ) != VK_SUCCESS ||
        VK(vkCreateQueryPool)(g.dev, &si, NULL, &qs[rec].stats) != VK_SUCCESS) {
        qs[rec].occ = NULL;
        return false;
    }
    VK(vkResetQueryPool)(g.dev, qs[rec].occ, 0, BATCH);
    VK(vkResetQueryPool)(g.dev, qs[rec].stats, 0, BATCH);
    return true;
}

/** @brief The generated Vulkan subset omits VK_EXT_transform_feedback. Stream queries are optional even
 * on a device that supports capture. Allocate only for an actual capture after a type 14 reset. */
static bool feedback_pool(void)
{
    struct qslot *q = &qs[rec];
    if (q->xfb_tried)
        return q->xfb != NULL;
    q->xfb_tried = true;
    if (!g.xfb_queries)
        return false;
    VkQueryPoolCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                 .queryType = (VkQueryType)1000028004, /* TRANSFORM_FEEDBACK_STREAM_EXT */
                                 .queryCount = BATCH };
    if (VK(vkCreateQueryPool)(g.dev, &ci, NULL, &q->xfb) != VK_SUCCESS) {
        q->xfb = NULL;
        return false;
    }
    VK(vkResetQueryPool)(g.dev, q->xfb, 0, BATCH);
    return true;
}

/** @brief Reports and resets a batch may hold before one waits for the device first. */
#define EVENTS 255u

/** @brief A reset or a report at its place in the stream: after the draws of query slots below slot. */
typedef struct event {
    nvn_gfx *st;
    uint64_t addr;
    uint32_t type, slot;
    /** @brief ReportValue's payload (type NVN_COUNTERS); zero for all counter events. */
    uint32_t immediate;
    /** @brief A report, not a reset; and whether its counter had been reset when it was recorded. */
    bool report, valid;
    uint16_t skip; /* bytes superseded by later writes, protected by rq.mu */
    uint64_t probe_gpu; /* unique pool alias at dispatch, not a lookup from the reports thread */
    /** @brief The take the replay that recorded it read as (RELIFT_NVN_REPLAY_WRITES: its write's place). */
    uint64_t take, submit;
    uint32_t pos;
} event;

/**
 * @brief The resets and reports of the batch being recorded or run, in stream order, each report with a timestamp
 * query of its own index (index n is the batch's last timestamp, for the fallback clock), and the completion state.
 * One batch at a time is recorded or in flight (nvn_vk_begin waits for the previous), so one list serves both.
 */
static struct rslot {
    VkQueryPool pool;
    event ev[EVENTS];
    /* Lazy coherent address readback; reused only after this slot's completion. */
    staging addresses;
    struct { uint64_t delta; uint32_t before; } probe[64];
    uint32_t nprobe;
    /* Recorder-owned bounds; stale after completion is harmless. Reject unrelated
     * uniform updates before taking rq.mu or walking the event lists. */
    uint64_t report_lo, report_hi;
    uint32_t n;
    /** @brief The batch's timeline value and whether its completion is queued, being done (claimed) or done. */
    uint64_t value, seq;
    bool queued, claimed, done;
    /** @brief The batch's calibrated pair (nvn_vk_calibrate), read when it was submitted; cal false without one. */
    bool cal;
    uint64_t cal_gpu, cal_ns;
    /** @brief The GPU timestamps of the slot's last batch's reports, for nvn_counters_async_check. */
    uint64_t last_ts[EVENTS];
} rps[NVN_SLOTS];

_Static_assert(NVN_SLOTS <= 32, "report slot mask");
static uint32_t report_slots_live;

/**
 * @brief The counters of a replay range prepared on another thread (nvn_counters_ctx_use): the queries its draws
 * opened and the resets and reports it made, numbered from 0 within the range; the replay gives them the batch's next
 * slots and event indices when it joins the range (nvn_counters_ctx_join), which also moves the range's query and
 * timestamp indices in its recorded calls (nvn_rec_seg_rebase_query). A range whose counters the batch has no room for,
 * or that needs what only the replay may do (wait for the device, write guest memory, make query pools), is failed:
 * the replay then replays it in place.
 */
struct nvn_counters_ctx {
    uint32_t pending;
    nvn_gfx *owner[BATCH];
    uint8_t tess[BATCH], has_stats[BATCH], has_xfb[BATCH];
    uint32_t geom[BATCH];
    event ev[EVENTS];
    uint32_t n;
    /** @brief The open query pair of the range (oq's), slot numbered within the range. */
    struct {
        bool open, tess;
        uint32_t geom, slot;
        nvn_gfx *owner;
    } oq;
    /** @brief The batch slot whose pools the range records into, and the pools as the range started. */
    uint32_t rec;
    VkQueryPool occ, stats, xfb, ts;
    bool failed;
};

/** @brief The range context the calling thread records counters into, NULL on the replay thread. */
static _Thread_local struct nvn_counters_ctx *t_cc;

/** @brief Ranges failed, by why (NVN_CC_*), since the start; any thread adds. */
static uint64_t cc_fails[NVN_CC_FAIL_KINDS];

/** @brief Marks the calling thread's range as failed for why (it needs something only the replay does); false. */
static bool cc_fail(uint32_t why)
{
    if (!t_cc->failed)
        nvn_stat_add(&cc_fails[why], 1);
    t_cc->failed = true;
    return false;
}


uint32_t nvn_counters_range_take(void)
{
    uint32_t w = cc_would;
    cc_would = 0;
    return w;
}

void nvn_counters_ctx_fails(uint64_t out[NVN_CC_FAIL_KINDS])
{
    for (uint32_t i = 0; i < NVN_CC_FAIL_KINDS; i++)
        out[i] = __atomic_load_n(&cc_fails[i], __ATOMIC_RELAXED);
}

/** @brief What the slots share: the reports thread and its lock. */
static struct {
    bool failed, started;
    const event *publishing; /* only one completion walks at a time */
    /** @brief Test seam: the reports thread leaves queued completions alone (a wait still completes them). */
    bool hold;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t thread;
} rq = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

/**
 * @brief The device side of conditional render (VK_EXT_conditional_rendering): a host-visible ring of entries per
 * batch slot, each a 32-bit predicate word, padding, then up to COND_SLOTS 64-bit occlusion query results, and the
 * compute pipeline of cond.comp that sums the results and writes the predicate.
 */
#define COND_ENTRIES 64u
#define COND_SLOTS 120u
#define COND_BYTES 1024u
static struct {
    bool tried, ok;
    VkBuffer buf;
    VkDeviceMemory mem;
    uint8_t *map;
    VkDeviceAddress addr;
    VkShaderModule mod;
    VkPipelineLayout layout;
    VkPipeline pipe;
    /** @brief Replay allocates entries only for the batch it is recording. */
    uint32_t used[NVN_SLOTS];
    /** @brief The last predicate made, reused while nothing it depends on changed. */
    struct {
        bool valid;
        /** @brief The slot it was recorded in and the slot of the report it reads. */
        uint32_t slot, src, events, entry;
        uint64_t at, other, value;
        bool equal;
    } last;
} cdev;

/** @brief Adds the query results of slots [from, to) to their queues' counters. */
static void accumulate(uint32_t sl, const uint64_t *occ, const uint64_t (*stats)[STATS], uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i++) {
        uint64_t *a = qs[sl].owner[i]->counter_acc;
        const uint64_t *s = stats[i];
        a[1] += occ[i];
        a[14] += qs[sl].feedback[i][0];
        a[2] += s[0];
        a[3] += s[1];
        a[4] += s[2];
        a[5] += s[8];
        a[6] += s[9];
        a[7] += s[3];
        a[8] += s[7];
        a[10] += s[4];
        a[11] += s[5];
        a[12] += s[6];
        /* With no GS, the clipper receives the tessellator's output, not its input patches or TES vertices. */
        uint32_t instances = qs[sl].geom[i];
        if (qs[sl].tess[i])
            a[9] += instances ? s[3] / instances : s[5];
        a[13] += instances ? s[4] : qs[sl].tess[i] ? s[5] : s[1];
    }
}

/**
 * @brief The latest report time walk wrote without a calibrated pair. Those times hang off the moment a batch's
 * completion was seen, which can come later after one batch's end than the next batch's start does, so a later
 * report's time could come before an earlier one's; it is kept from going back past this. Completions run one at a
 * time in stream order (claim_or_wait), so no lock is needed.
 */
static uint64_t uncal_floor;

/** Publish only surviving bytes. Keep naturally aligned 64/32-bit stores for intact
 * payloads and words; a byte-sized CPU update or R8 copy must not discard its neighbors. */
static void publish_half(const event *e, unsigned first, uint64_t value, unsigned skip)
{
    unsigned live = (~skip >> first) & 0xffu;
    while (live) {
        unsigned i = (unsigned)__builtin_ctz(live);
        unsigned n = live == 255 ? 8 : !(i % 4) && ((live >> i) & 15) == 15 ? 4 : 1;
        uint64_t addr = e->addr + first + i, data = value >> (8 * i);
        if (nvn_replay_writes_on()) {
            nvn_rw_seg seg = { addr, n, (const uint8_t *)&data };
            nvn_replay_writev_at(NVN_RW_REPORT_GPU, e->take, (nvn_guest_view){ 0 }, &seg, 1);
        } else {
            nvn_publish((nvn_guest_view){ 0 }, addr, n, data, 0);
        }
        live &= ~(((1u << n) - 1) << i);
    }
}

/**
 * @brief The completion's work on read-back results: the events in stream order, each draw's queries added to its
 * queue's counters before the events after it, a counter zeroed at its reset, and each report's value and time
 * (from ts on the calibrated pair or the fallback, or seen without ts, never before uncal_floor) written to guest
 * memory.
 */
static void walk(uint32_t s, const uint64_t *occ, const uint64_t (*stats)[STATS], const uint64_t *ts, uint32_t np,
                 uint32_t n, uint64_t seen)
{
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; i++) {
        const event *e = &rps[s].ev[i];
        accumulate(s, occ, stats, at, e->slot);
        at = e->slot;
        if (!e->report) {
            e->st->counter_acc[e->type] = 0;
            continue;
        }
        uint64_t value = e->type == 0 || e->type == NVN_COUNTER_TIMESTAMP_TOP || e->type >= NVN_COUNTERS || !e->valid
                             ? e->immediate
                             : e->st->counter_acc[e->type];
        uint64_t when = seen;
        if (ts && rps[s].cal) {
            when = (uint64_t)((double)rps[s].cal_ns + (double)(int64_t)(ts[i] - rps[s].cal_gpu) * g.timestamp_period_ns);
        } else if (ts) {
            uint64_t back = (uint64_t)((double)(ts[n] - ts[i]) * g.timestamp_period_ns);
            when = back < seen ? seen - back : 0;
        }
        if (!(ts && rps[s].cal)) {
            when = when < uncal_floor ? uncal_floor : when;
            uncal_floor = when;
        }
        pthread_mutex_lock(&rq.mu);
        rq.publishing = e;
        unsigned skip = e->skip;
        /* The address was sampled by the GPU at dispatch, not guessed from the
         * CPU copy. A redirect wins only its actual word, and only over reports
         * already in the stream at that point. */
        for (uint32_t j = 0; j < rps[s].nprobe; j++) {
            if (i >= rps[s].probe[j].before)
                continue;
            uint64_t gpu = rl_ld64(rps[s].addresses.map, 8 * j) + rps[s].probe[j].delta;
            uint64_t off = gpu - e->probe_gpu;
            if (off <= 12)
                skip |= 15u << off;
        }
        pthread_mutex_unlock(&rq.mu);
        uint64_t ticks = nvn_gpu_ticks(when);
        uint64_t cut = nvn_deferred_write_begin();
        if (skip) {
            publish_half(e, 0, value, skip);
            __atomic_thread_fence(__ATOMIC_RELEASE);
            publish_half(e, 8, ticks, skip);
        } else if (nvn_replay_writes_on()) {
            uint8_t record[16];
            rl_st64(record, 0, value);
            rl_st64(record, 8, ticks);
            nvn_rw_seg seg = { e->addr, sizeof record, record };
            nvn_replay_writev_at(NVN_RW_REPORT_GPU, e->take, (nvn_guest_view){ 0 }, &seg, 1);
        } else {
            nvn_publish((nvn_guest_view){ 0 }, e->addr, 16, value, ticks);
        }
        nvn_deferred_write_end();
        nvn_deferred_publish(cut, e->submit, e->pos, e->addr, value, ticks, skip);
        pthread_mutex_lock(&rq.mu);
        rq.publishing = NULL;
        pthread_cond_broadcast(&rq.cv);
        pthread_mutex_unlock(&rq.mu);
        uint64_t what[6] = { e->addr, e->type, value, e->valid, nvn_gpu_ticks(when), nvn_gpu_ticks(seen) };
        nvn_trace_order("report", "counter report written", 0, 0, 0, what, 6, 0, true);
    }
    accumulate(s, occ, stats, at, np);
    if (ts)
        memcpy(rps[s].last_ts, ts, sizeof ts[0] * n);
}

/**
 * @brief The batch's completion, once its work finished: walks its resets and reports in stream order, adding each
 * draw's queries to its queue's counters before the events after it, zeroing a counter at its reset, and writing each
 * report's value and time to guest memory. Runs once per batch, on whichever thread claimed it.
 */
static void complete(uint32_t s)
{
    /* The queries are read with WAIT: a host that signals the timeline before its query results are visible (MoltenVK) would
     * answer VK_NOT_READY, and the batch's reports would never be written. The batch has finished, so the wait is short. */
    static uint64_t occ[BATCH], stats[BATCH][STATS], ts[EVENTS + 1];
    uint32_t np = qs[s].pending, n = rps[s].n;
    uint64_t seen = rl_guest_clock_ns();
    bool ok = np <= qs[s].ended;
    if (ok && np)
        ok = VK(vkGetQueryPoolResults)(g.dev, qs[s].occ, 0, np, sizeof occ[0] * np, occ, sizeof occ[0],
                                       VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS;
    /* The statistics in runs of slots that had the query (a slot without one never becomes available: WAIT on it
     * would not return), zeros for the others. */
    for (uint32_t a = 0; ok && a < np;) {
        uint32_t b = a;
        while (b < np && qs[s].has_stats[b] == qs[s].has_stats[a])
            b++;
        if (qs[s].has_stats[a])
            ok = VK(vkGetQueryPoolResults)(g.dev, qs[s].stats, a, b - a, sizeof stats[0] * (b - a), stats[a],
                                           sizeof stats[0], VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) ==
                 VK_SUCCESS;
        else
            memset(stats[a], 0, sizeof stats[0] * (b - a));
        a = b;
    }
    /* WAIT only for slots that actually began a stream query. Stream zero is implicit with vkCmdBeginQuery. */
    for (uint32_t i = 0; ok && i < np; i++) {
        if (!qs[s].has_xfb[i]) {
            qs[s].feedback[i][0] = 0;
            continue;
        }
        ok = VK(vkGetQueryPoolResults)(g.dev, qs[s].xfb, i, 1, sizeof qs[s].feedback[i], qs[s].feedback[i],
                                       sizeof qs[s].feedback[i], VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) ==
             VK_SUCCESS;
    }
    bool stamped = n && !hos_fixed();
    if (ok && stamped)
        ok = VK(vkGetQueryPoolResults)(g.dev, rps[s].pool, 0, n + 1, sizeof ts[0] * (n + 1), ts, sizeof ts[0],
                                       VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS;
    if (!ok)
        rl_log(RL_LOG_ERROR, "nvn", "the host device could not read its counter queries; %u reports are not written", n);
    else
        walk(s, occ, stats, stamped ? ts : NULL, np, n, seen);
    /* The draw query pools are reset by the slot's next batch on the device (nvn_counters_batch_begin), not here: a
     * later batch still on the device may copy them for a conditional render. */
    qs[s].dirty = np;
    if (stamped)
        VK(vkResetQueryPool)(g.dev, rps[s].pool, 0, n + 1);
    qs[s].pending = 0;
}

/**
 * @brief Claims slot s's queued completion and runs it, or waits for the thread that claimed it, after the completions
 * of older batches, so counters add up in stream order. rq.mu held.
 */
static void claim_or_wait(uint32_t s)
{
    for (uint32_t o = 0; o < NVN_SLOTS; o++)
        if (o != s && rps[o].queued && !rps[o].done && rps[o].value < rps[s].value)
            claim_or_wait(o);
    if (!rps[s].claimed) {
        rps[s].claimed = true;
        pthread_mutex_unlock(&rq.mu);
        complete(s);
        pthread_mutex_lock(&rq.mu);
        /* Keep the event list alive until publication finishes. Readers under rq.mu can then
         * check exact report ranges even while another thread owns this completion. */
        rps[s].n = rps[s].nprobe = 0;
        if (rps[s].report_hi)
            __atomic_fetch_and(&report_slots_live, ~(1u << s), __ATOMIC_RELEASE);
        __atomic_store_n(&rps[s].report_hi, 0, __ATOMIC_RELEASE);
        rps[s].done = true;
        pthread_cond_broadcast(&rq.cv);
    }
    while (!rps[s].done)
        pthread_cond_wait(&rq.cv, &rq.mu);
}

/**
 * @brief The reports thread: waits on the timeline for each queued batch with reports and completes it as soon as
 * the GPU finished it, so a guest spinning on a report's memory sees it then, unless settle completed it first.
 */
static void *reports_main(void *arg)
{
    rl_thread_name("relift-reports");
    (void)arg;
    pthread_mutex_lock(&rq.mu);
    for (;;) {
        int s = -1;
        for (uint32_t i = 0; i < NVN_SLOTS && !rq.hold; i++)
            if (rps[i].queued && !rps[i].claimed && rps[i].n && rps[i].value &&
                (s < 0 || rps[i].value < rps[s].value))
                s = (int)i;
        if (s < 0) {
            pthread_cond_wait(&rq.cv, &rq.mu);
            continue;
        }
        uint64_t value = rps[s].value;
        pthread_mutex_unlock(&rq.mu);
        VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                   .semaphoreCount = 1,
                                   .pSemaphores = &g.timeline,
                                   .pValues = &value };
        VkResult vr = rl_vkdev_result(VK(vkWaitSemaphores)(g.dev, &wi, UINT64_MAX));
        pthread_mutex_lock(&rq.mu);
        if (vr == VK_SUCCESS && rps[s].queued && rps[s].value == value)
            claim_or_wait((uint32_t)s);
        else if (vr != VK_SUCCESS)
            while (rps[s].queued && rps[s].value == value)
                pthread_cond_wait(&rq.cv, &rq.mu);
    }
    return NULL;
}

/** @brief Whether counter events stay in the pass (query_in_pass): the device's answer once asked, or a test's; -1 before. */
static int query_in_pass_on = -1;

/**
 * @brief On immediate-mode devices (off on tilers), a counter reset or report recorded while a render pass is open
 * stays inside it. Vulkan allows vkCmdEndQuery, vkCmdBeginQuery and vkCmdWriteTimestamp inside a render pass (relift's
 * passes have viewMask 0, so each takes one query); the query pools are reset at the batch's start, outside any pass
 * (nvn_counters_batch_begin), and read back on the host after the batch, or copied for a conditional render after the
 * pass ends (nvn_counters_cond_gpu ends it, with the pass end's barrier). Only the full barrier before the timestamp
 * is left out, as RELIFT_NVN_COUNTER_NO_BARRIER leaves it out: no value depends on it. Exact: a query never spans a
 * pass break (a pass end closes it, nvn_vk_end_rendering) and a report sums every query slot since its reset, so a
 * span over a break is two slots summed. Saves one pass break per event (about 320 a present in a scene measured). The
 * report's time word is the in-pass bottom-of-pipe timestamp: on an immediate-mode GPU after the draws before it; a
 * tiling GPU may latch it elsewhere in the pass.
 * Measured on the RTX 3090 (qp1, house, 117 pairs): frame -5.38 ms, 95% [-6.44, -4.35]. On a tiler the time word may
 * not follow the draws before it, and the game reads report times; that check is open (the Thor, Turnip), so tilers
 * keep it off.
 */
static bool query_in_pass(void)
{
    if (__builtin_expect(query_in_pass_on < 0, 0))
        query_in_pass_on = g.immediate ? 1 : 0;
    return query_in_pass_on != 0;
}

void nvn_counters_query_in_pass_force(int on) { query_in_pass_on = on; }

bool nvn_counters_query_in_pass_now(void) { return query_in_pass(); }

/** @brief Counter events that ended an open render pass, and those kept inside one (nvn_counters_pass_counts). */
static uint64_t pass_breaks, kept_in_pass;

void nvn_counters_pass_counts(uint64_t *breaks, uint64_t *kept)
{
    *breaks = __atomic_load_n(&pass_breaks, __ATOMIC_RELAXED);
    *kept = __atomic_load_n(&kept_in_pass, __ATOMIC_RELAXED);
}

/** @brief Whether the event recorded now stays inside the open render pass (query_in_pass). */
static bool stays_in_pass(void) { return query_in_pass() && nvn_vk_pass_open(); }

/** @brief nvn_vk_begin for a counter event: kept off while the event stays in the open pass, and counts a break. */
static bool event_begin(replay *r)
{
    if (stays_in_pass())
        return true;
    if (nvn_vk_pass_open())
        __atomic_fetch_add(&pass_breaks, 1, __ATOMIC_RELAXED);
    return nvn_vk_begin(r);
}

/** @brief Whether reports and resets can wait for the batch's completion; false keeps the waiting path. */
static bool deferrable(replay *r)
{
    if (rq.failed || g.timestamp_period_ns <= 0)
        return t_cc ? cc_fail(NVN_CC_WAIT) : false;
    if (t_cc) {
        /* a range's events: the batch's list and pool must already be there, and the list must not fill */
        if (!t_cc->ts || !rq.started)
            return cc_fail(NVN_CC_POOL);
        if (hos_fixed())
            return cc_fail(NVN_CC_WAIT);
        if (t_cc->n == EVENTS)
            return cc_fail(NVN_CC_ROOM);
        return event_begin(r);
    }
    /* A full event list goes with its batch, as a full query pool does (nvn_counters_prepare): the submit moves
     * recording to the next slot's list, and completions run in timeline order, so no wait is needed.
     * RELIFT_NVN_EVENTS_FLUSH=1 waits for the batch instead (the path before). */
    static int flush_full = -1;
    if (flush_full < 0) {
        const char *e = getenv("RELIFT_NVN_EVENTS_FLUSH");
        flush_full = e && *e == '1';
    }
    if (rps[rec].n == EVENTS)
        cc_would |= 1u << NVN_CC_ROOM;
    if (hos_fixed())
        cc_would |= 1u << NVN_CC_WAIT;
    if (rps[rec].n == EVENTS && !(flush_full || hos_fixed() ? nvn_vk_flush(r) : nvn_vk_submit(r)))
        return false;
    /* The batch begins before the slot's list is read: a submit above moved recording to another slot. */
    if (!event_begin(r))
        return false;
    if (!rps[rec].pool || !rq.started)
        cc_would |= 1u << NVN_CC_POOL;
    if (!rps[rec].pool) {
        VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                     .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                     .queryCount = EVENTS + 1 };
        if (VK(vkCreateQueryPool)(g.dev, &qi, NULL, &rps[rec].pool) != VK_SUCCESS) {
            rq.failed = true;
            return false;
        }
        VK(vkResetQueryPool)(g.dev, rps[rec].pool, 0, EVENTS + 1);
    }
    if (!rq.started && g.timeline_ok && !hos_fixed()) {
        if (pthread_create(&rq.thread, NULL, reports_main, NULL) != 0) {
            rq.failed = true;
            return false;
        }
        rq.started = true;
    }
    return event_begin(r);
}

/**
 * @brief A counter reset or report records only its timestamp, not the full barrier (RELIFT_NVN_COUNTER_NO_BARRIER=0
 * records the barrier, for a measurement)
 * before it. The counts are the same (queries end where they ended; the completion adds them in stream order); the
 * timestamp at the bottom of the pipe still comes after the work before it. Saves a GPU drain per counter event
 * (640 a present in one measured indoor scene).
 */
static bool counter_no_barrier(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_COUNTER_NO_BARRIER", &on, &is_ab);
}

/** @brief Publish in stream order on the owner; notify before locking so earlier reports can be masked. */
static void publish_event(event e)
{
    e.take = nvn_capture_replay_take();
    if (e.report)
        nvn_notify_write(e.addr, 16, NVN_WRITE_REPORT, NULL);
    pthread_mutex_lock(&rq.mu);
    if (!rps[rec].n) {
        __atomic_store_n(&rps[rec].report_lo, UINT64_MAX, __ATOMIC_RELEASE);
        __atomic_store_n(&rps[rec].report_hi, 0, __ATOMIC_RELEASE);
    }
    if (e.report) {
        if (!rps[rec].report_hi)
            __atomic_fetch_or(&report_slots_live, 1u << rec, __ATOMIC_RELEASE);
        if (e.addr < rps[rec].report_lo)
            __atomic_store_n(&rps[rec].report_lo, e.addr, __ATOMIC_RELEASE);
        if (e.addr + 16 > rps[rec].report_hi)
            __atomic_store_n(&rps[rec].report_hi, e.addr + 16, __ATOMIC_RELEASE);
    }
    rps[rec].ev[rps[rec].n++] = e;
    pthread_mutex_unlock(&rq.mu);
    /* A later report over the address of the last device predicate's counter: that predicate no longer holds. */
    if (e.report && cdev.last.valid && e.addr < cdev.last.at + 8 && cdev.last.at < e.addr + 16)
        cdev.last.valid = false;
}

/** @brief Records event e at this place in the stream, with a timestamp query of its index. */
static void add_event(event e)
{
    /* Inside a pass the query ends there, as Vulkan requires; no barrier may be recorded there, and none is needed. */
    bool in_pass = stays_in_pass();
    nvn_counters_close_query();
    if (in_pass)
        __atomic_fetch_add(&kept_in_pass, 1, __ATOMIC_RELAXED);
    else if (!counter_no_barrier())
        nvn_vk_barrier(g.cb);
    if (t_cc) {
        VK(vkCmdWriteTimestamp)(g.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, t_cc->ts, t_cc->n);
        e.slot = t_cc->pending;
        e.take = 0;
        t_cc->ev[t_cc->n++] = e;
        return;
    }
    VK(vkCmdWriteTimestamp)(g.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, rps[rec].pool, rps[rec].n);
    e.slot = qs[rec].pending;
    publish_event(e);
}

/** @brief Submits what the queue recorded and waits for it: the completion adds the finished draws' queries. */
static int harvest(replay *r)
{
    if (t_cc) {
        cc_fail(NVN_CC_WAIT);
        return nvn_vk_range_fail("a replay range's counters wait for the device (replayed in place)");
    }
    if (!qs[rec].pending && !rps[rec].n)
        return RL_OK;
    cc_would |= 1u << NVN_CC_WAIT;
    if (!nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed a submit");
    return RL_OK;
}

/** @brief Reports the game has made, by counter type. */
static uint64_t reports_by_type[NVN_COUNTERS];

void nvn_counters_report_counts(uint64_t out[NVN_COUNTERS])
{
    for (uint32_t i = 0; i < NVN_COUNTERS; i++)
        out[i] = __atomic_load_n(&reports_by_type[i], __ATOMIC_RELAXED);
}

/**
 * @brief RELIFT_NVN_OCC_CPU=1: samples-passed counters as Longshot keeps them (its RX_VK_OCC_FIXED): no occlusion
 * queries, no barrier or timestamp per reset and report; a report writes RELIFT_NVN_OCC_VALUE (default 4096,
 * everything visible) and the guest clock at the place the replay reaches it, in stream order, so a conditional
 * render reads it with no wait. Longshot measured flickering sun visibility with the per-draw count (30-52 frames
 * per 2,700 in one scene) and found that the fixed value removed most of it. The other counter types stay exact.
 */
static bool occ_cpu(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_OCC_CPU", &on, &is_ab);
}

static uint64_t occ_value(void)
{
    static int64_t v = -1;
    if (v < 0) {
        const char *e = getenv("RELIFT_NVN_OCC_VALUE");
        v = e && *e ? strtoll(e, NULL, 0) : 4096;
        if (v < 0)
            v = 0;
    }
    return (uint64_t)v;
}

int nvn_counters_reset(replay *r, uint32_t type)
{
    if (type == 0 || type >= NVN_COUNTERS)
        return RL_OK;
    nvn_gfx *st = r->st;
    if (type == NVN_COUNTER_SAMPLES_PASSED && occ_cpu()) {
        st->counter_valid |= 1u << type;
        st->counter_inexact &= ~(1u << type);
        st->counter_list &= ~(1u << type);
        return RL_OK;
    }
    if (!g.query_ok)
        return nvn_vk_stop(r, "nvnCommandBufferResetCounter of counter type %u: the host device has no occlusion and "
                              "pipeline statistics queries",
                           type);
    if (t_cc ? !t_cc->occ : !pools()) {
        if (t_cc) {
            cc_fail(NVN_CC_POOL);
            return nvn_vk_range_fail("a replay range's counters have no query pools yet (replayed in place)");
        }
        return nvn_vk_stop(r, "the host device could not make its counter query pools");
    }
    if (deferrable(r)) {
        add_event((event){ .st = st, .type = type });
    } else {
        int rc = harvest(r);
        if (rc != RL_OK)
            return rc;
        st->counter_acc[type] = 0;
    }
    if (!(st->counter_valid >> type & 1u))
        rl_log(RL_LOG_INFO, "nvn", "counters: the game uses counter type %u (first reset of it on this queue)", type);
    st->counting = true;
    st->counter_valid |= 1u << type;
    st->counter_inexact &= ~(1u << type);
    st->counter_list &= ~(1u << type);
    return RL_OK;
}

void nvn_counters_close(VkCommandBuffer cb)
{
    if (rps[rec].n)
        VK(vkCmdWriteTimestamp)(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, rps[rec].pool, rps[rec].n);
}

bool nvn_counters_need_submit(void) { return rps[rec].n || qs[rec].pending; }

void nvn_counters_submitted(uint64_t value)
{
    if (!nvn_counters_need_submit())
        return;
    uint64_t cg = 0, cn = 0;
    bool cal = rps[rec].n && nvn_vk_calibrate(&cg, &cn);
    pthread_mutex_lock(&rq.mu);
    rps[rec].cal = cal;
    rps[rec].cal_gpu = cg;
    rps[rec].cal_ns = cn;
    rps[rec].value = value;
    rps[rec].seq = nvn_vk_submitted() + 1;
    rps[rec].queued = true;
    rps[rec].claimed = false;
    rps[rec].done = false;
    if (rq.started && value && rps[rec].n)
        pthread_cond_broadcast(&rq.cv);
    pthread_mutex_unlock(&rq.mu);
}

void nvn_counters_settle(uint32_t s)
{
    pthread_mutex_lock(&rq.mu);
    if (rps[s].queued) {
        claim_or_wait(s);
        rps[s].queued = false;
        pthread_cond_broadcast(&rq.cv);
    }
    pthread_mutex_unlock(&rq.mu);
}

uint32_t nvn_counters_reports_pending(void) { return rps[rec].n; }

void nvn_counters_abandon(void)
{
    pthread_mutex_lock(&rq.mu);
    rps[rec].n = rps[rec].nprobe = 0;
    __atomic_fetch_and(&report_slots_live, ~(1u << rec), __ATOMIC_RELEASE);
    __atomic_store_n(&rps[rec].report_hi, 0, __ATOMIC_RELEASE);
    rps[rec].queued = false;
    rps[rec].claimed = false;
    rps[rec].done = false;
    qs[rec].pending = qs[rec].ended = 0;
    pthread_mutex_unlock(&rq.mu);
}

/** The live byte mask of a 16-byte report. rq.mu held. */
static unsigned report_bytes(const event *e, uint64_t guest, uint64_t size)
{
    if (!e->report || guest >= e->addr + 16 || e->addr >= guest + size)
        return 0;
    unsigned first = guest > e->addr ? (unsigned)(guest - e->addr) : 0;
    unsigned end = guest + size < e->addr + 16 ? (unsigned)(guest + size - e->addr) : 16;
    return ((1u << end) - (1u << first)) & ~e->skip;
}

void nvn_counters_overwrite(uint64_t guest, uint64_t size)
{
    /* Mapped flushes may run alongside replay. Unrelated writes need no lock. */
    uint32_t first = 0;
    while (first < NVN_SLOTS && (guest >= __atomic_load_n(&rps[first].report_hi, __ATOMIC_ACQUIRE) ||
                                 guest + size <= __atomic_load_n(&rps[first].report_lo, __ATOMIC_ACQUIRE)))
        first++;
    if (first == NVN_SLOTS)
        return;
    pthread_mutex_lock(&rq.mu);
    /* A publisher that took its mask already must finish this one store. Never wait
     * for a query, a device fence, or the completion of an unrelated report. */
    while (rq.publishing && report_bytes(rq.publishing, guest, size))
        pthread_cond_wait(&rq.cv, &rq.mu);
    for (uint32_t s = first; s < NVN_SLOTS; s++) {
        if (guest >= rps[s].report_hi || guest + size <= rps[s].report_lo ||
            (s != rec && (!rps[s].queued || rps[s].done)))
            continue;
        for (uint32_t i = 0; i < rps[s].n; i++) {
            event *e = &rps[s].ev[i];
            e->skip |= report_bytes(e, guest, size);
        }
    }
    pthread_mutex_unlock(&rq.mu);
}

/** Pending address probes prevent forwarding a value that might have been overwritten. */
static bool probed(uint32_t s, uint32_t i)
{
    return rps[s].nprobe && i < rps[s].probe[rps[s].nprobe - 1].before;
}

/** The immediate is final also for a counter reset with no intervening draw queries. */
static bool payload_known(uint32_t s, uint32_t i)
{
    if (probed(s, i))
        return false;
    const event *e = &rps[s].ev[i];
    if (e->type == 0 || e->type == NVN_COUNTER_TIMESTAMP_TOP || e->type >= NVN_COUNTERS || !e->valid)
        return true;
    for (uint32_t j = i; j-- > 0;)
        if (!rps[s].ev[j].report && rps[s].ev[j].st == e->st && rps[s].ev[j].type == e->type)
            return rps[s].ev[j].slot == e->slot;
    return false;
}

/** Enqueue masks earlier reports too, so at most one event owns each byte. Only
 * unknown bytes actually consumed by this read can force their producer to run. */
bool nvn_counters_forward(replay *r, uint64_t guest, unsigned n, uint8_t *dst, unsigned *mask)
{
    uint64_t through = 0;
    *mask = 0;
    if (n > 16)
        return false;
    pthread_mutex_lock(&rq.mu);
    for (uint32_t s = 0; s < NVN_SLOTS; s++) {
        if (s != rec && (!rps[s].queued || rps[s].done))
            continue;
        uint64_t seq = rps[s].queued ? rps[s].seq : UINT64_MAX;
        for (uint32_t i = 0; i < rps[s].n; i++) {
            const event *e = &rps[s].ev[i];
            unsigned live = report_bytes(e, guest, n);
            if (!live)
                continue;
            unsigned known = payload_known(s, i) ? live & 255u : 0;
            if (known != live && seq > through)
                through = seq;
            for (; known; known &= known - 1) {
                unsigned j = (unsigned)__builtin_ctz(known), k = (unsigned)(e->addr + j - guest);
                dst[k] = (uint8_t)((uint64_t)e->immediate >> (8 * j));
                *mask |= 1u << k;
            }
        }
    }
    pthread_mutex_unlock(&rq.mu);
    if (through == UINT64_MAX) {
        if (!nvn_vk_submit(r))
            return false;
        through = nvn_vk_submitted();
    }
    return !through || nvn_vk_settle_through(through);
}

/** Supply entire words for a device counter read. A mixed word reads just the
 * missing bytes; a whole unreported word stays a device-to-device copy. */
bool nvn_counters_read_words(replay *r, uint64_t guest, unsigned n, uint32_t *words, unsigned *mask)
{
    unsigned bytes;
    uint8_t *dst = (uint8_t *)words;
    *mask = 0;
    if (n > 4 || !nvn_counters_forward(r, guest, 4 * n, dst, &bytes))
        return false;
    for (unsigned i = 0; i < n; i++) {
        if (!(bytes & (15u << (4 * i))))
            continue;
        *mask |= 1u << i;
        for (unsigned j = 4 * i; j < 4 * i + 4; j++) {
            if (bytes & (1u << j))
                continue;
            if (!nvn_vk_reading_guest(guest + j, 1))
                return false;
            dst[j] = *nvn_rd("report neighbor", r->mem, guest + j, 1);
        }
    }
    return true;
}

/** A submitted producer may publish independently. Attach probes only to the
 * recording slot, with a single complete GPU mapping per report. Otherwise use
 * the ordinary overlap path. Do not hold rq.mu over pool or device operations. */
bool nvn_counters_probe_prepare(nvn_store_probe *p, uint64_t addr, uint64_t delta)
{
    struct rslot *s = &rps[rec];
    for (uint32_t i = 0; i < NVN_SLOTS; i++)
        if (i != rec && __atomic_load_n(&rps[i].report_hi, __ATOMIC_ACQUIRE))
            return false;
    void *buf;
    uint64_t off;
    if (!s->n || s->nprobe == sizeof s->probe / sizeof s->probe[0] || !nvn_guest_buffer(addr, 8, &buf, &off) || off % 4)
        return false;
    for (uint32_t i = 0; i < s->n; i++) {
        event *e = &s->ev[i];
        if (!e->report || probed(rec, i))
            continue;
        uint64_t lo, hi, last;
        if (nvn_pool_gpu_spans(e->addr, e->addr + 16, &lo, &hi, 1, &last) != 1 || hi - lo != 16)
            return false;
        e->probe_gpu = lo;
    }
    if (!s->addresses.buf && !nvn_vk_readback_new(&s->addresses, 8 * (sizeof s->probe / sizeof s->probe[0])))
        return false;
    *p = (nvn_store_probe){ .buf = (VkBuffer)buf, .off = off, .delta = delta, .batch = nvn_vk_submitted() };
    return true;
}

bool nvn_counters_probe_record(replay *r, const nvn_store_probe *p)
{
    if (!p->buf)
        return true;
    /* Staging may have split the batch. Its reports must finish before this dispatch. */
    if (p->batch != nvn_vk_submitted())
        return nvn_vk_settle_through(p->batch + 1);
    if (!nvn_vk_begin(r))
        return false;
    struct rslot *s = &rps[rec];
    VkBufferCopy copy = { p->off, 8 * s->nprobe, 8 };
    nvn_vk_barrier(g.cb);
    VK(vkCmdCopyBuffer)(g.cb, p->buf, s->addresses.buf, 1, &copy);
    nvn_vk_barrier(g.cb);
    pthread_mutex_lock(&rq.mu);
    s->probe[s->nprobe].delta = p->delta;
    s->probe[s->nprobe++].before = s->n;
    pthread_mutex_unlock(&rq.mu);
    return true;
}

bool nvn_counters_have_reports(void)
{
    return __atomic_load_n(&report_slots_live, __ATOMIC_ACQUIRE) != 0;
}

/** A shader range is a bound, not a coverage mask. Transfer a live report word
 * to the command stream before the shader, so the device itself reconciles the
 * result: even a conditional, partial or same-value store leaves exactly the
 * right bytes for the ordinary direct/mirror readback. Never clear a reservation
 * for a binding alone. No reports recorded after this draw are in the list yet.
 *
 * Query values, calibrated timestamps and mixed words cannot be encoded as
 * immediate GPU updates. Only on such an intersection finish the producer first,
 * before staging the draw (which also refreshes its mirror inputs). */
bool nvn_counters_store_span(replay *r, uint64_t guest, uint64_t size, uint32_t stride, uint32_t extent)
{
    if (!size)
        return true;
    if (NVN_OWNER("order a shader store after a report"))
        return false;
    for (;;) {
        uint64_t addr = 0, through = 0;
        uint32_t value = 0;
        bool seed = false;
        pthread_mutex_lock(&rq.mu);
        for (uint32_t s = 0; s < NVN_SLOTS && !through; s++) {
            if (guest >= rps[s].report_hi || guest + size <= rps[s].report_lo ||
                (s != rec && (!rps[s].queued || rps[s].done)))
                continue;
            for (uint32_t i = 0; i < rps[s].n; i++) {
                const event *e = &rps[s].ev[i];
                unsigned live = report_bytes(e, guest, size);
                /* An XFB stride includes padding, not a store of every byte. */
                if (stride && extent && extent < stride)
                    for (unsigned bits = live; bits; bits &= bits - 1) {
                        unsigned j = (unsigned)__builtin_ctz(bits);
                        if ((e->addr + j - guest) % stride >= extent)
                            live &= ~(1u << j);
                    }
                if (!live)
                    continue;
                through = rps[s].queued ? rps[s].seq : UINT64_MAX;
                unsigned off = (unsigned)__builtin_ctz(live) & ~3u;
                addr = e->addr + off;
                seed = !(live & 0xff00) && !(e->skip & (15u << off)) && payload_known(s, i);
                value = off ? 0 : e->immediate;
                break;
            }
        }
        pthread_mutex_unlock(&rq.mu);
        if (!through)
            return true;
        void *buf;
        uint64_t offset;
        if (!seed || nvn_replay_writes_on() || !nvn_guest_buffer(addr, 4, &buf, &offset) || offset % 4) {
            if (through == UINT64_MAX)
                return nvn_vk_flush(r);
            if (!nvn_vk_settle_through(through))
                return false;
            continue;
        }
        bool mirror = nvn_mirror_buffer(buf);
        if ((mirror && !nvn_mirror_sync(r, false)) || !nvn_vk_begin(r))
            return false;
        nvn_vk_barrier(g.cb);
        VK(vkCmdUpdateBuffer)(g.cb, (VkBuffer)buf, offset, 4, &value);
        nvn_vk_barrier(g.cb);
        if (mirror)
            nvn_mirror_written_guest(addr, 4);
        nvn_notify_write(addr, 4, NVN_WRITE_DEVICE, NULL);
    }
}

bool nvn_counters_report_due(uint64_t guest, uint64_t size)
{
    return nvn_range_read_guard ? !nvn_worker_read(guest, size) : nvn_counters_overlap(guest, size);
}

bool nvn_counters_overlap(uint64_t guest, uint64_t size)
{
    /* A range's timestamps and values reach rps only at join. Resets have no output. */
    if (t_cc)
        for (uint32_t i = 0; i < t_cc->n; i++) {
            const event *e = &t_cc->ev[i];
            if (e->report && e->addr < guest + size && guest < e->addr + 16)
                return true;
        }
    bool due = false;
    /* A lost device completes nothing: no report is due, and the stop that follows reads no batch state. */
    if (nvn_vk_lost_text())
        return false;
    pthread_mutex_lock(&rq.mu);
    for (uint32_t s = 0; s < NVN_SLOTS && !due; s++) {
        /* Include the recording slot and unpublished reports, even during completion. */
        if (s != rec && (!rps[s].queued || rps[s].done))
            continue;
        for (uint32_t i = 0; i < rps[s].n && i < EVENTS && !due; i++)
            due = report_bytes(&rps[s].ev[i], guest, size) != 0;
    }
    pthread_mutex_unlock(&rq.mu);
    return due;
}

int nvn_counters_known(uint64_t guest, uint64_t *value)
{
    int out = 0;
    *value = 0;
    if (!nvn_worker_read(guest, 8))
        return -1;
    pthread_mutex_lock(&rq.mu);
    /* The slots in stream order: the batches in flight by timeline value, then the one recorded into. */
    uint32_t order[NVN_SLOTS], n = 0;
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        if (s != rec && rps[s].queued && !rps[s].done) {
            uint32_t k = n++;
            while (k && rps[order[k - 1]].value > rps[s].value) {
                order[k] = order[k - 1];
                k--;
            }
            order[k] = s;
        }
    order[n++] = rec;
    for (uint32_t o = 0; o < n; o++) {
        uint32_t s = order[o];
        for (uint32_t i = 0; i < rps[s].n; i++) {
            const event *e = &rps[s].ev[i];
            if (!report_bytes(e, guest, 8))
                continue;
            if (e->addr != guest || (e->skip & 255)) {
                /* A report over part of the word, or whose time word is this one: not a value known now. */
                out = -1;
                continue;
            }
            bool fixed = payload_known(s, i);
            *value = e->immediate;
            out = fixed ? 1 : -1;
        }
    }
    pthread_mutex_unlock(&rq.mu);
    return out;
}

int nvn_counters_pending_report(uint64_t guest, uint32_t *type, int32_t *slots)
{
    int found = 0;
    *type = 0;
    *slots = -1;
    pthread_mutex_lock(&rq.mu);
    for (uint32_t s = 0; s < NVN_SLOTS; s++) {
        if (s != rec && (!rps[s].queued || rps[s].done))
            continue;
        for (uint32_t i = 0; i < rps[s].n; i++) {
            const event *e = &rps[s].ev[i];
            if (!e->report || e->addr != guest || (e->skip & 255) || probed(s, i))
                continue;
            found = 1;
            *type = e->type;
            *slots = -1;
            for (uint32_t j = i; j-- > 0;)
                if (!rps[s].ev[j].report && rps[s].ev[j].st == e->st && rps[s].ev[j].type == e->type) {
                    *slots = (int32_t)(e->slot - rps[s].ev[j].slot);
                    break;
                }
        }
    }
    pthread_mutex_unlock(&rq.mu);
    return found;
}

void nvn_counters_slot(uint32_t slot)
{
    pthread_mutex_lock(&rq.mu);
    rec = slot;
    pthread_mutex_unlock(&rq.mu);
}

void nvn_counters_batch_begin(VkCommandBuffer cb)
{
    cdev.last.valid = false;
    cdev.used[rec] = 0;
    qs[rec].ended = 0;
    if (!qs[rec].dirty)
        return;
    VK(vkCmdResetQueryPool)(cb, qs[rec].occ, 0, qs[rec].dirty);
    VK(vkCmdResetQueryPool)(cb, qs[rec].stats, 0, qs[rec].dirty);
    if (qs[rec].xfb)
        VK(vkCmdResetQueryPool)(cb, qs[rec].xfb, 0, qs[rec].dirty);
    qs[rec].dirty = 0;
}

/** @brief One logical CPU write at the already resolved VM address. */
static void report_write(const replay *r, uint64_t at, uint64_t value)
{
    uint8_t b[16];
    rl_st64(b, 0, value);
    rl_st64(b, 8, nvn_gpu_ticks(rl_guest_clock_ns()));
    uint64_t cut = nvn_deferred_write_begin();
    if (nvn_replay_writes_on())
        nvn_replay_write(NVN_RW_REPORT, (nvn_guest_view){ 0 }, at, b, sizeof b);
    else
        nvn_copy((nvn_guest_view){ 0 }, at, b, sizeof b);
    nvn_deferred_write_end();
    nvn_deferred_publish(cut, r->submit, r->pos, at, value, rl_ld64(b, 8), 0);
}

/** @brief Queue one four-word report or, without timestamp queries, write it after the preceding work. */
static int emit_report(replay *r, event e, bool counted)
{
    e.submit = r->submit;
    e.pos = r->pos;
    /* Resolve before any reservation, including the skip mask of older reports.
     * All queued ranges and both publication paths use this absolute address. */
    if (!nvn_guest_range(nvn_guest(r->mem), e.addr, 16, &e.addr))
        return RL_OK;
    if (e.type == NVN_COUNTER_SAMPLES_PASSED && occ_cpu()) {
        if (t_cc) {
            cc_fail(NVN_CC_REPORT);
            return nvn_vk_range_fail("a replay range's counter report is written at once (replayed in place)");
        }
        cc_would |= 1u << NVN_CC_REPORT;
        report_write(r, e.addr, occ_value());
        return RL_OK;
    }
    if (t_cc) {
        /* a range's report is deferred, or the range is replayed in place (a report written now writes guest memory) */
        if (e.addr % 8 == 0 && (!counted || t_cc->occ) && deferrable(r)) {
            add_event(e);
            return RL_OK;
        }
        cc_fail(NVN_CC_REPORT);
        return nvn_vk_range_fail("a replay range's counter report is written at once (replayed in place)");
    }
    if (e.addr % 8 == 0 && (!counted || pools()) && deferrable(r)) {
        add_event(e);
        if (hos_fixed() && !nvn_vk_flush(r))
            return nvn_vk_stop(r, "the host device failed a submit");
        return RL_OK;
    }
    cc_would |= 1u << NVN_CC_REPORT;
    uint64_t value = e.immediate;
    if (counted && e.valid) {
        int rc = harvest(r);
        if (rc != RL_OK)
            return rc;
        value = e.st->counter_acc[e.type];
    }
    if (!nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed a submit");
    report_write(r, e.addr, value);
    return RL_OK;
}

/**
 * @brief Both drivers emit SET_REPORT_SEMAPHORE with the 32-bit immediate as payload and a four-word report
 * (D = 0xf002 on NVN1, 0xf006 on NVN2, bit 28 clear). The value replaces the count, not the timestamp.
 */
int nvn_counters_report_value(replay *r, uint32_t value, uint64_t addr)
{
    event e = { .st = r->st, .addr = nvn_gpu_guest(addr), .type = NVN_COUNTERS, .report = true, .immediate = value };
    return emit_report(r, e, false);
}

int nvn_counters_report(replay *r, uint32_t type, uint64_t addr)
{
    nvn_gfx *st = r->st;
    if (type < NVN_COUNTERS)
        __atomic_fetch_add(&reports_by_type[type], 1, __ATOMIC_RELAXED);
    if (type == NVN_COUNTER_ZCULL) {
        if (t_cc)
            return nvn_vk_range_fail("ZCull receipts require serial replay");
        const uint32_t words[4] = { 0 };
        uint64_t at = nvn_gpu_guest(addr);
        nvn_guest_view view = nvn_guest(r->mem);
        if (!nvn_guest_access(view, at, sizeof words, RL_VM_W))
            return nvn_vk_stop(r, "invalid destination for a ZCull receipt");
        if (!nvn_vk_flush(r) || !nvn_vk_reading_guest(at, sizeof words))
            return nvn_vk_stop(r, "the host device failed a submit");
        nvn_span_touch(at, sizeof words);
        uint64_t cut = nvn_deferred_write_begin();
        nvn_replay_write(NVN_RW_REPORT, view, at, words, sizeof words);
        nvn_deferred_write_end();
        nvn_deferred_publish(cut, r->submit, r->pos, at, 0, 0, 0);
        return RL_OK;
    }
    bool counted = type != 0 && type != NVN_COUNTER_TIMESTAMP_TOP;
    if (counted) {
        if (type >= NVN_COUNTERS)
            return nvn_vk_stop(r, "nvnCommandBufferReportCounter of counter type %u, which the layer does not count",
                               type);
        if (!(st->counter_valid & 1u << type) && st->drew_uncounted)
            return nvn_vk_stop(r, "nvnCommandBufferReportCounter of counter type %u, which no reset began and a "
                                  "draw has run since the queue started",
                               type);
        if (st->counter_list & 1u << type)
            return nvn_vk_stop(r, "nvnCommandBufferReportCounter of counter type %u after a draw of a line loop, quads, "
                                  "a quad strip or a polygon, which the host draws as a list: how the console's GPU "
                                  "counts their vertices and primitives is not measured",
                               type);
        if (type == 14 && (st->counter_inexact & (1u << type)))
            return nvn_vk_stop(r, "cannot report transform feedback primitives written without stream queries");
        if (st->counter_valid & 1u << type && st->counter_inexact & 1u << type)
            return nvn_vk_stop(r, "nvnCommandBufferReportCounter of counter type %u after a tessellated draw, whose "
                                  "tessellation primitives the host device does not count",
                               type);
    }
    uint64_t at = nvn_gpu_guest(addr);
    event e = { .st = st, .addr = at, .type = type, .report = true, .valid = (st->counter_valid >> type & 1u) != 0 };
    return emit_report(r, e, counted);
}

int nvn_counters_prepare(replay *r)
{
    if (t_cc) {
        /* the join refuses a range whose queries the batch has no room for */
        if (r->st->counting && t_cc->pending >= BATCH) {
            cc_fail(NVN_CC_ROOM);
            return nvn_vk_range_fail("a replay range's queries fill the batch's pool (replayed in place)");
        }
        return RL_OK;
    }
    if (!r->st->counting || qs[rec].pending < BATCH)
        return RL_OK;
    /* A full query pool goes with its batch: the submit moves recording to the next slot's pools, and the batch's
     * completion adds its draws before any later batch's (claim_or_wait), so no wait is needed here. */
    cc_would |= 1u << NVN_CC_ROOM;
    if (!hos_fixed() && deferrable(r))
        return nvn_vk_submit(r) ? RL_OK : nvn_vk_stop(r, "the host device failed a submit");
    return harvest(r);
}

/**
 * @brief The query pair left open across draws: every draw of one queue with the same stages adds to the same pair,
 * because a counter is a sum over draws and is read only at a report or a reset, where the pair is closed.
 */
static struct {
    bool open, tess;
    uint32_t geom;
    uint32_t slot;
    nvn_gfx *owner;
} oq;

void nvn_counters_close_query(void)
{
    if (t_cc) {
        struct nvn_counters_ctx *c = t_cc;
        if (!c->oq.open)
            return;
        c->oq.open = false;
        if (c->has_xfb[c->oq.slot])
            VK(vkCmdEndQuery)(g.cb, c->xfb, c->oq.slot);
        if (c->has_stats[c->oq.slot])
            VK(vkCmdEndQuery)(g.cb, c->stats, c->oq.slot);
        VK(vkCmdEndQuery)(g.cb, c->occ, c->oq.slot);
        return;
    }
    if (!oq.open)
        return;
    oq.open = false;
    if (qs[rec].has_xfb[oq.slot])
        VK(vkCmdEndQuery)(g.cb, qs[rec].xfb, oq.slot);
    if (qs[rec].has_stats[oq.slot])
        VK(vkCmdEndQuery)(g.cb, qs[rec].stats, oq.slot);
    VK(vkCmdEndQuery)(g.cb, qs[rec].occ, oq.slot);
    if (oq.slot == qs[rec].ended)
        qs[rec].ended++;
}

void nvn_counters_list_draw(nvn_gfx *st) { st->counter_list |= STATS_TYPES & ((1u << NVN_COUNTERS) - 1u); }

/** @brief nvn_counters_begin_draw on a range prepared off the replay thread: its queries, numbered within the range. */
static uint32_t cc_begin_draw(nvn_gfx *st, uint32_t gs_instances, bool has_tessellation, bool xfb)
{
    struct nvn_counters_ctx *c = t_cc;
    if (xfb && !c->xfb) {
        /* the stream query pool is made on the replay thread: the range is replayed there */
        cc_fail(NVN_CC_POOL);
        return UINT32_MAX;
    }
    if (c->oq.open && c->oq.owner == st && c->oq.geom == gs_instances && c->oq.tess == has_tessellation &&
        c->has_xfb[c->oq.slot] == xfb)
        return c->oq.slot;
    nvn_counters_close_query();
    if (c->pending == BATCH) {
        cc_fail(NVN_CC_ROOM);
        return UINT32_MAX;
    }
    uint32_t slot = c->pending++;
    c->owner[slot] = st;
    c->geom[slot] = gs_instances;
    c->tess[slot] = (uint8_t)has_tessellation;
    c->has_stats[slot] = (st->counter_valid & STATS_TYPES) != 0;
    VK(vkCmdBeginQuery)(g.cb, c->occ, slot, g.occlusion_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    if (c->has_stats[slot])
        VK(vkCmdBeginQuery)(g.cb, c->stats, slot, 0);
    c->has_xfb[slot] = xfb;
    if (xfb)
        VK(vkCmdBeginQuery)(g.cb, c->xfb, slot, 0);
    c->oq.open = true;
    c->oq.geom = gs_instances;
    c->oq.tess = has_tessellation;
    c->oq.slot = slot;
    c->oq.owner = st;
    return slot;
}

nvn_counters_ctx *nvn_counters_ctx_new(void) { return calloc(1, sizeof(nvn_counters_ctx)); }

void nvn_counters_ctx_free(nvn_counters_ctx *c) { free(c); }

bool nvn_counters_ctx_start(nvn_counters_ctx *c)
{
    c->pending = c->n = 0;
    c->failed = false;
    memset(&c->oq, 0, sizeof c->oq);
    c->rec = rec;
    c->occ = qs[rec].occ;
    c->stats = qs[rec].stats;
    c->xfb = qs[rec].xfb;
    c->ts = rps[rec].pool;
    /* a range starts with the replay's query pair closed (nvn_vk.c's range start closes it) */
    return !oq.open;
}

void nvn_counters_ctx_use(nvn_counters_ctx *c) { t_cc = c; }

bool nvn_counters_ctx_failed(const nvn_counters_ctx *c) { return c->failed; }

static bool prepare_queries(nvn_counters_ctx *c, nvn_rec_seg *seg)
{
    if (c->failed || c->rec != rec || oq.open || (c->pending && c->occ != qs[rec].occ) ||
        (c->n && c->ts != rps[rec].pool))
        return false;
    uint32_t base = qs[rec].pending, nb = rps[rec].n;
    /* the room serial replay leaves: a submit before a draw at BATCH queries, before an event at EVENTS events */
    if ((c->pending && base + c->pending >= BATCH) || (c->n && nb + c->n >= EVENTS)) {
        __atomic_fetch_add(&cc_fails[NVN_CC_ROOM], 1, __ATOMIC_RELAXED);
        return false;
    }
    if (c->pending) {
        nvn_rec_seg_rebase_query(seg, c->occ, base);
        nvn_rec_seg_rebase_query(seg, c->stats, base);
        if (c->xfb)
            nvn_rec_seg_rebase_query(seg, c->xfb, base);
    }
    if (c->n)
        nvn_rec_seg_rebase_query(seg, c->ts, nb);
    return true;
}

/* Report events require the readback queue lock and capture state. They are
 * not admitted draw commands; do not silently widen the commit protocol. */
bool nvn_counters_prepare_draws(nvn_counters_ctx *c, nvn_rec_seg *seg)
{
    return !c->n && prepare_queries(c, seg);
}

void nvn_counters_publish_draws(nvn_counters_ctx *c, const nvn_gfx *from, nvn_gfx *to)
{
    uint32_t base = qs[rec].pending;
    for (uint32_t i = 0; i < c->pending; i++) {
        uint32_t s = base + i;
        qs[rec].owner[s] = c->owner[i] == from ? to : c->owner[i];
        qs[rec].geom[s] = c->geom[i];
        qs[rec].tess[s] = c->tess[i];
        qs[rec].has_stats[s] = c->has_stats[i];
        qs[rec].has_xfb[s] = c->has_xfb[i];
    }
    qs[rec].pending = base + c->pending;
    if (base == qs[rec].ended)
        qs[rec].ended += c->pending - (uint32_t)c->oq.open;
    if (c->oq.open) {
        oq.open = true;
        oq.tess = c->oq.tess;
        oq.geom = c->oq.geom;
        oq.slot = base + c->oq.slot;
        oq.owner = c->oq.owner == from ? to : c->oq.owner;
    }
}

bool nvn_counters_ctx_join(nvn_counters_ctx *c, nvn_rec_seg *seg, const nvn_gfx *from, nvn_gfx *to)
{
    if (!prepare_queries(c, seg))
        return false;
    uint32_t base = qs[rec].pending;
    nvn_counters_publish_draws(c, from, to);
    for (uint32_t i = 0; i < c->n; i++) {
        event e = c->ev[i];
        e.st = e.st == from ? to : e.st;
        e.slot += base;
        publish_event(e);
    }
    return true;
}

uint32_t nvn_counters_begin_draw(nvn_gfx *st, uint32_t gs_instances, bool has_tessellation, bool native_xfb)
{
    if (st->counting && occ_cpu() && st->counter_valid == 1u << NVN_COUNTER_SAMPLES_PASSED)
        return UINT32_MAX;
    if (!st->counting) {
        st->drew_uncounted = true;
        return UINT32_MAX;
    }
    if (t_cc ? !t_cc->occ : !pools())
        return t_cc ? (cc_fail(NVN_CC_POOL), UINT32_MAX) : UINT32_MAX;
    /* Discard can bypass clipping. A GS still counts its input and output even without clipping. */
    if (has_tessellation && !gs_instances && st->rasterizer_discard)
        st->counter_inexact |= 1u << 9 | 1u << 13;
    bool xfb = native_xfb && (st->counter_valid & (1u << 14));
    if (t_cc)
        return cc_begin_draw(st, gs_instances, has_tessellation, xfb);
    if (xfb && !feedback_pool()) {
        st->counter_inexact |= 1u << 14;
        xfb = false;
    }
    if (oq.open && oq.owner == st && oq.geom == gs_instances && oq.tess == has_tessellation &&
        qs[rec].has_xfb[oq.slot] == xfb)
        return oq.slot;
    nvn_counters_close_query();
    uint32_t slot = qs[rec].pending++;
    qs[rec].owner[slot] = st;
    qs[rec].geom[slot] = gs_instances;
    qs[rec].tess[slot] = has_tessellation;
    /* A pipeline statistics query only while the queue has a counter it feeds (one reset since the queue began): a
     * statistics counter starts at its reset, which closes the open pair, so every draw after it is counted. */
    qs[rec].has_stats[slot] = (st->counter_valid & STATS_TYPES) != 0;
    VK(vkCmdBeginQuery)(g.cb, qs[rec].occ, slot, g.occlusion_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    if (qs[rec].has_stats[slot])
        VK(vkCmdBeginQuery)(g.cb, qs[rec].stats, slot, 0);
    qs[rec].has_xfb[slot] = xfb;
    if (xfb)
        VK(vkCmdBeginQuery)(g.cb, qs[rec].xfb, slot, 0);
    oq.open = true;
    oq.geom = gs_instances;
    oq.tess = has_tessellation;
    oq.slot = slot;
    oq.owner = st;
    return slot;
}

void nvn_counters_end(uint32_t slot) { (void)slot; }

int nvn_counters_stamp_check(replay *r)
{
    static uint8_t mem[64];
    const uint8_t *was = r->mem;
    r->mem = mem;
    int rc = nvn_counters_report(r, 0, 0);
    r->mem = was;
    return rc;
}

int nvn_counters_async_check(const uint8_t *mem, uint64_t addr)
{
    if (!g.timeline_ok)
        return 0;
    nvn_lock();
    staging big;
    const uint64_t bytes = 64ull << 20;
    int rc = 0;
    if (!nvn_vk_staging_new(&big, bytes)) {
        nvn_unlock();
        return 1;
    }
    /* The batch is held on the device by a semaphore the host signals, so what happens before and after the device
     * runs it is decided by the check, not by how fast a loaded host or device gets there. */
    VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
    VkSemaphore gate = 0;
    if (VK(vkCreateSemaphore)(g.dev, &sci, NULL, &gate) != VK_SUCCESS) {
        nvn_vk_staging_free(&big);
        nvn_unlock();
        return 14;
    }
    nvn_fill(nvn_guest(mem), addr, 0xaa, 32);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r = { .mem = mem, .st = &st };
    nvn_vk_begin(&r);
    if (nvn_counters_report(&r, 0, addr) != RL_OK)
        rc = 2;
    for (uint32_t i = 0; i < 8; i++) {
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, bytes, i);
        nvn_vk_barrier(g.cb);
    }
    if (!rc && nvn_counters_report(&r, NVN_COUNTER_TIMESTAMP_TOP, addr + 16) != RL_OK)
        rc = 3;
    if (!rc && rl_ld64(mem, addr + 8) != 0xaaaaaaaaaaaaaaaaull)
        rc = 4;
    uint32_t sub = rec;
    nvn_vk_hold_next_submit(gate, 1);
    if (!rc && !nvn_vk_submit(&r))
        rc = 5;
    /* Submitted, not run: no report may land while the device is held. */
    if (!rc && (rl_ld64(mem, addr + 8) != 0xaaaaaaaaaaaaaaaaull || rl_ld64(mem, addr + 24) != 0xaaaaaaaaaaaaaaaaull))
        rc = 6;
    VkSemaphoreSignalInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = gate, .value = 1 };
    if (!rc && VK(vkSignalSemaphore)(g.dev, &si) != VK_SUCCESS)
        rc = 15;
    /* Released: both land with no wait on the batch, from the reports thread. The bound only ends a hang. */
    uint64_t limit = rl_guest_clock_ns() + 60000000000ull;
    while (!rc && __atomic_load_n((const uint64_t *)(mem + addr + 24), __ATOMIC_ACQUIRE) == 0xaaaaaaaaaaaaaaaaull)
        if (rl_guest_clock_ns() > limit)
            rc = 16;
    if (!rc && !nvn_vk_settle())
        rc = 7;
    uint64_t ta = rl_ld64(mem, addr + 8), tb = rl_ld64(mem, addr + 24);
    if (!rc && (rl_ld64(mem, addr) != 0 || rl_ld64(mem, addr + 16) != 0))
        rc = 8;
    else if (!rc && (ta == 0xaaaaaaaaaaaaaaaaull || tb <= ta))
        rc = 9;
    /* Units: the interval between the two reports, in the console's 19.2 MHz ticks, is the device's own timestamp
     * interval (the fallback, with no calibrated pair, maps each back from the batch's end, which keeps the
     * interval), to the rounding of each report down to a tick (52 ns) and the nanoseconds between. */
    if (!rc) {
        double want = (double)(rps[sub].last_ts[1] - rps[sub].last_ts[0]) * g.timestamp_period_ns;
        double got = (double)(nvn_gpu_ns(tb) - nvn_gpu_ns(ta));
        if (got - want > 110.0 || want - got > 110.0)
            rc = 12;
    }
    if (rc == 5 || rc == 6 || rc == 15) {
        VkSemaphoreSignalInfo release = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = gate, .value = 1 };
        VK(vkSignalSemaphore)(g.dev, &release);
        nvn_vk_settle();
    }
    VK(vkDestroySemaphore)(g.dev, gate, NULL);
    nvn_vk_staging_free(&big);
    nvn_unlock();
    return rc;
}

int nvn_counters_many_check(const uint8_t *mem, uint64_t addr)
{
    nvn_lock();
    int rc = 0;
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .mem = mem, .st = &st };
    const uint32_t n = 3 * EVENTS + 7;
    nvn_fill(nvn_guest(mem), addr, 0xaa, 16ull * n);
    uint64_t s0 = nvn_vk_submitted();
    for (uint32_t i = 0; i < n && !rc; i++)
        if (nvn_counters_report(&r, NVN_COUNTER_TIMESTAMP_TOP, addr + 16ull * i) != RL_OK)
            rc = 1;
    /* The full lists went with their batches: at least three submits, and the replay still records the last list. */
    if (!rc && (nvn_vk_submitted() < s0 + 3 || !nvn_vk_recording()))
        rc = 2;
    if (!rc && !nvn_vk_flush(&r))
        rc = 3;
    uint64_t last = 0;
    for (uint32_t i = 0; i < n && !rc; i++) {
        uint64_t v = rl_ld64(mem, addr + 16ull * i), t = rl_ld64(mem, addr + 16ull * i + 8);
        if (v != 0 || t == 0xaaaaaaaaaaaaaaaaull || t < last)
            rc = 4;
        last = t;
    }
    nvn_unlock();
    return rc;
}


/** @brief Makes the ring and the pipeline the first time; false when the device cannot. */
static bool cond_ready(void)
{
    if (cdev.tried)
        return cdev.ok;
    cdev.tried = true;
    if (!g.cond_render)
        return false;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = (VkDeviceSize)COND_BYTES * COND_ENTRIES * NVN_SLOTS,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | (VkBufferUsageFlags)0x200 };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &cdev.buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, cdev.buf, &req);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, host | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, host);
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    void *map = NULL;
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &cdev.mem) != VK_SUCCESS)
        return false;
    if (VK(vkBindBufferMemory)(g.dev, cdev.buf, cdev.mem, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, cdev.mem, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS)
        return false;
    cdev.map = map;
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = cdev.buf };
    cdev.addr = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof nvn_cond_spv,
                                    .pCode = nvn_cond_spv };
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 24 };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pr };
    if (VK(vkCreateShaderModule)(g.dev, &mi, NULL, &cdev.mod) != VK_SUCCESS ||
        VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &cdev.layout) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                  .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                  .module = cdev.mod,
                                                  .pName = "main" },
                                       .layout = cdev.layout };
    if (VK(vkCreateComputePipelines)(g.dev, NULL, 1, &ci, NULL, &cdev.pipe) != VK_SUCCESS)
        return false;
    cdev.ok = true;
    return true;
}

/** @brief Records the predicate of entry e: the n results already in it (from byte 8) against other. */
static void cond_compute(uint32_t e, uint32_t n, uint64_t other, bool equal)
{
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
    /* Conditional rendering's earlier reads of a predicate word this overwrites (stage 0x40000) come first too. */
    VK(vkCmdPipelineBarrier)(g.cb,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 (VkPipelineStageFlags)0x40000,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    uint64_t at = cdev.addr + (uint64_t)e * COND_BYTES;
    uint32_t pc[6] = { (uint32_t)at, (uint32_t)(at >> 32), (uint32_t)other, (uint32_t)(other >> 32), n, equal };
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, cdev.pipe);
    nvn_cmd_push(cdev.layout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof pc, pc);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    /* The predicate is read by conditional rendering (stage 0x40000, access 0x100000). */
    VkMemoryBarrier rb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                           .dstAccessMask = (VkAccessFlags)0x100000 | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             (VkPipelineStageFlags)0x40000 | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &rb, 0, NULL, 0, NULL);
}

/** @brief A free entry of the slot recorded into, or UINT32_MAX. */
static uint32_t cond_entry(void)
{
    if (cdev.used[rec] == COND_ENTRIES)
        return UINT32_MAX;
    return rec * COND_ENTRIES + cdev.used[rec]++;
}

int nvn_counters_cond_why;

/**
 * @brief The query slots [*from, *to) that report ev[i] of batch slot sl sums: from its queue's reset of the same
 * type in that batch, all of that queue, at most COND_SLOTS. rq.mu held.
 */
static bool report_slots(uint32_t sl, int i, uint32_t *from, uint32_t *to)
{
    const struct rslot *s = &rps[sl];
    const event *e = &s->ev[i];
    if (e->type != 1 || !e->valid)
        return false;
    for (int j = i; j-- > 0;)
        if (!s->ev[j].report && s->ev[j].st == e->st && s->ev[j].type == e->type) {
            *from = s->ev[j].slot;
            *to = e->slot;
            if (*to > qs[sl].ended) {
                nvn_vk_missing_signal("query pool", (uintptr_t)qs[sl].occ, "query", *to - 1, qs[sl].ended);
                return false;
            }
            for (uint32_t q = *from; q < *to; q++)
                if (qs[sl].owner[q] != e->st)
                    return false;
            return *to > *from && *to - *from <= COND_SLOTS;
        }
    return false;
}

/**
 * @brief The last report over guest address at in batch slot sl: 1 with *i its index when it is at at exactly, -1
 * when one overlaps it otherwise, 0 when there is none. rq.mu held.
 */
static int report_at(uint32_t sl, uint64_t at, int *i)
{
    const struct rslot *s = &rps[sl];
    for (uint32_t k = s->n; k-- > 0;) {
        const event *e = &s->ev[k];
        if (!report_bytes(e, at, 8))
            continue;
        *i = (int)k;
        return e->addr == at && !(e->skip & 255) && !probed(sl, k) ? 1 : -1;
    }
    return 0;
}

/**
 * @brief Opens a batch to record into when none is: a conditional render is checked before its draw opens one, and
 * right after a flush the command buffer is the one just submitted. Logs the first time it was needed.
 */
static bool cond_recording(void)
{
    if (nvn_vk_recording())
        return true;
    static bool said;
    if (!said) {
        said = true;
        rl_log(RL_LOG_INFO, "nvn", "a conditional render's device check opened a batch (none was being recorded)");
    }
    return nvn_vk_begin(NULL);
}

bool nvn_counters_cond_gpu(uint64_t at, uint64_t other, bool equal, VkBuffer *buf, uint64_t *off)
{
    nvn_counters_cond_why = 1;
    if (hos_fixed() || !cond_ready() || !cond_recording())
        return false;
    pthread_mutex_lock(&rq.mu);
    /* The newest report over the address: in the batch recorded, else in the newest batch still in flight whose
     * completion has not begun (its pools are reset only in the slot's next batch, after this one on the queue). */
    int i = -1, found = report_at(rec, at, &i);
    uint32_t sl = rec;
    if (!found) {
        nvn_counters_cond_why = 2;
        uint64_t newest = 0;
        for (uint32_t o = 0; o < NVN_SLOTS; o++)
            if (o != rec && rps[o].queued && !rps[o].done && rps[o].n && rps[o].value > newest) {
                int k = -1, f = report_at(o, at, &k);
                if (f) {
                    newest = rps[o].value;
                    found = rps[o].claimed ? 0 : f;
                    sl = o;
                    i = k;
                }
            }
    }
    uint32_t from = 0, to = 0;
    bool ok = found == 1;
    if (found < 0)
        nvn_counters_cond_why = 3;
    else if (ok && !(ok = report_slots(sl, i, &from, &to)))
        nvn_counters_cond_why = rps[sl].ev[i].type == 1 && rps[sl].ev[i].valid ? 5 : 4;
    uint32_t events = rps[sl].n;
    pthread_mutex_unlock(&rq.mu);
    if (!ok)
        return false;
    nvn_counters_cond_why = 6;
    if (cdev.last.valid && cdev.last.slot == rec && cdev.last.src == sl && cdev.last.events == events &&
        cdev.last.at == at && cdev.last.other == other && cdev.last.equal == equal) {
        *buf = cdev.buf;
        *off = (uint64_t)cdev.last.entry * COND_BYTES;
        nvn_counters_cond_why = 0;
        return true;
    }
    uint32_t e = cond_entry();
    if (e == UINT32_MAX)
        return false;
    nvn_counters_cond_why = 0;
    nvn_vk_end_rendering();
    VK(vkCmdCopyQueryPoolResults)(g.cb, qs[sl].occ, from, to - from, cdev.buf, (VkDeviceSize)e * COND_BYTES + 8, 8,
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    cond_compute(e, to - from, other, equal);
    cdev.last.valid = true;
    cdev.last.slot = rec;
    cdev.last.src = sl;
    cdev.last.events = events;
    cdev.last.at = at;
    cdev.last.other = other;
    cdev.last.equal = equal;
    cdev.last.entry = e;
    *buf = cdev.buf;
    *off = (uint64_t)e * COND_BYTES;
    return true;
}

bool nvn_counters_cond_mem(uint64_t at, bool equal, VkBuffer *buf, uint64_t *off)
{
    void *pool;
    uint64_t poff;
    if (hos_fixed() || !cond_ready() || !nvn_guest_buffer(at, 32, &pool, &poff) || nvn_mirror_buffer(pool) ||
        !cond_recording())
        return false;
    uint32_t e = cond_entry();
    if (e == UINT32_MAX)
        return false;
    nvn_vk_end_rendering();
    /* after what the batches before wrote there, in queue order */
    nvn_vk_barrier(g.cb);
    VkBufferCopy cp[2] = { { poff, (VkDeviceSize)e * COND_BYTES + 8, 8 }, { poff + 16, (VkDeviceSize)e * COND_BYTES + 16, 8 } };
    VK(vkCmdCopyBuffer)(g.cb, (VkBuffer)pool, cdev.buf, 2, cp);
    cond_compute(e, 1u | 0x80000000u, 0, equal);
    cdev.last.valid = false;
    *buf = cdev.buf;
    *off = (uint64_t)e * COND_BYTES;
    return true;
}

int nvn_counters_cond_mem_check(const uint8_t *mem, uint64_t at)
{
    if (!g.cond_render)
        return -1;
    nvn_lock();
    int rc = 0;
    replay r = { .mem = mem };
    void *pool;
    uint64_t poff;
    if (!nvn_vk_settle() || !nvn_guest_buffer(at, 32, &pool, &poff))
        rc = 1;
    /* The pair as guest memory holds it, both ways, with a difference in the high half only. */
    static const struct {
        uint64_t a, b;
    } cases[] = { { 0, 0 }, { 7, 7 }, { 7, 8 }, { 1ull << 32, 0 }, { 0xffffffff00000001ull, 0xffffffff00000001ull } };
    for (uint32_t i = 0; i < 2 * sizeof cases / sizeof cases[0] && !rc; i++) {
        bool equal = i & 1;
        nvn_st64(nvn_guest(mem), at, cases[i / 2].a);
        nvn_st64(nvn_guest(mem), at + 16, cases[i / 2].b);
        VkBuffer buf;
        uint64_t off;
        if (!nvn_vk_begin(&r) || !nvn_counters_cond_mem(at, equal, &buf, &off) || !nvn_vk_flush(&r))
            rc = 2;
        else if (nvn_counters_cond_word(off) != (uint32_t)((cases[i / 2].a == cases[i / 2].b) == equal))
            rc = 10 + (int)i;
    }
    /* What the device wrote there earlier in the queue is what it compares: the CPU's bytes say equal, the fill
     * before the predicate makes the first counter differ. */
    if (!rc) {
        nvn_st64(nvn_guest(mem), at, 5);
        nvn_st64(nvn_guest(mem), at + 16, 5);
        VkBuffer buf;
        uint64_t off = 0;
        if (!nvn_vk_begin(&r))
            rc = 3;
        if (!rc) {
            VK(vkCmdFillBuffer)(g.cb, (VkBuffer)pool, poff, 8, 0x01010101u);
            if (!nvn_counters_cond_mem(at, true, &buf, &off) || !nvn_vk_flush(&r))
                rc = 4;
            else if (nvn_counters_cond_word(off) != 0)
                rc = 5;
        }
    }
    /* Right after a flush no batch is recorded: the check opens one, never recording into the batch just submitted. */
    if (!rc) {
        nvn_st64(nvn_guest(mem), at, 9);
        nvn_st64(nvn_guest(mem), at + 16, 9);
        VkBuffer buf;
        uint64_t off = 0;
        if (!nvn_vk_begin(&r) || !nvn_vk_flush(&r) || nvn_vk_recording())
            rc = 6;
        else if (!nvn_counters_cond_mem(at, true, &buf, &off) || !nvn_vk_recording())
            rc = 7;
        else if (!nvn_vk_flush(&r))
            rc = 8;
        else if (nvn_counters_cond_word(off) != 1)
            rc = 9;
    }
    nvn_vk_settle();
    nvn_unlock();
    return rc;
}

uint32_t nvn_counters_cond_word(uint64_t off)
{
    uint32_t word;
    return cdev.map && nvn_vk_read_bytes(&word, (const uint8_t *)cdev.map + off, sizeof word) ? word : UINT32_MAX;
}

int nvn_counters_cond_gpu_check(replay *r, const uint64_t *values, uint32_t n, uint64_t other, bool equal,
                                uint32_t *pred)
{
    if (!cond_ready())
        return 1;
    if (n > COND_SLOTS || !nvn_vk_begin(r))
        return 2;
    uint32_t e = cond_entry();
    if (e == UINT32_MAX)
        return 3;
    nvn_vk_end_rendering();
    VK(vkCmdFillBuffer)(g.cb, cdev.buf, (VkDeviceSize)e * COND_BYTES, 4, 0xdeadbeefu);
    if (n)
        VK(vkCmdUpdateBuffer)(g.cb, cdev.buf, (VkDeviceSize)e * COND_BYTES + 8, 8ull * n, values);
    cond_compute(e, n, other, equal);
    cdev.last.valid = false;
    if (!nvn_vk_flush(r))
        return 4;
    *pred = nvn_counters_cond_word((uint64_t)e * COND_BYTES);
    return 0;
}

static bool saw_wait;

static VkResult reject_query_wait(VkDevice dev, VkQueryPool pool, uint32_t first, uint32_t count,
                                  size_t bytes, void *data, VkDeviceSize stride, VkQueryResultFlags flags)
{
    (void)dev;
    (void)pool;
    (void)first;
    (void)count;
    (void)bytes;
    (void)data;
    (void)stride;
    saw_wait = (flags & VK_QUERY_RESULT_WAIT_BIT) != 0;
    return VK_NOT_READY;
}

int nvn_counters_cond_gpu_exact_check(const uint8_t *mem, uint64_t addr)
{
    if (!g.cond_render || !g.query_ok)
        return -1;
    nvn_lock();
    int rc = 0;
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .mem = mem, .st = &st };
    void (*saved)(void) = g.fns.f[VKG_vkGetQueryPoolResults];
    saw_wait = false;
    g.fns.f[VKG_vkGetQueryPoolResults] = (void (*)(void))reject_query_wait;
    qs[rec].pending = 1;
    complete(rec);
    qs[rec].dirty = 0;
    g.fns.f[VKG_vkGetQueryPoolResults] = saved;
    if (saw_wait) {
        nvn_unlock();
        return 34;
    }
    if (!nvn_vk_begin(&r) || nvn_counters_reset(&r, 1) != RL_OK ||
        nvn_counters_begin(&st, false, false) != 0 || nvn_counters_report(&r, 1, addr) != RL_OK)
        rc = 30;
    if (!rc) {
        event *report = &rps[rec].ev[rps[rec].n - 1];
        report->slot = 2;
        qs[rec].owner[1] = &st;
        VkBuffer buf;
        uint64_t offset;
        if (nvn_counters_cond_gpu(addr, 0, true, &buf, &offset)) {
            nvn_unlock();
            return 31;
        }
        const char *why = nvn_vk_lost_text();
        if (!why || !strstr(why, "query pool 0x") || !strstr(why, "query 1"))
            rc = 32;
        report->slot = 1;
        nvn_vk_test_clear_lost();
        if (!nvn_vk_flush(&r))
            rc = 33;
    }
    /* The predicate is the console's comparison of two 64-bit counters: a sum that carries into the high half is
     * neither 0 nor its low half. */
    static const struct {
        uint64_t v[2];
        uint32_t n;
        uint64_t other;
        bool equal;
        uint32_t want;
    } cases[] = {
        { { 0, 0 }, 0, 0, true, 1 },
        { { 5, 0 }, 1, 5, true, 1 },
        { { 5, 0 }, 1, 5, false, 0 },
        { { 5, 0 }, 1, 0, true, 0 },
        { { 0xffffffffu, 1 }, 2, 0, true, 0 },
        { { 0xffffffffu, 1 }, 2, 1ull << 32, true, 1 },
        { { 1ull << 32, 0 }, 1, 0, false, 1 },
        { { 1ull << 32, 0 }, 1, 0, true, 0 },
        { { 3, 4 }, 2, 7, false, 0 },
    };
    for (uint32_t i = 0; i < sizeof cases / sizeof cases[0] && !rc; i++) {
        uint32_t pred = 0;
        int k = nvn_counters_cond_gpu_check(&r, cases[i].v, cases[i].n, cases[i].other, cases[i].equal, &pred);
        if (k || pred != cases[i].want)
            rc = 10 + (int)i;
    }
    /* Through the conditional render: a samples-passed report after a counted span with no samples, against 0. The
     * device decides with the batch left open, and its predicate is the waiting path's decision both ways. */
    for (uint32_t mode = NVN_RENDER_IF_EQUAL; mode <= NVN_RENDER_IF_NOT_EQUAL && !rc; mode++) {
        if (!nvn_vk_begin(&r) || nvn_counters_reset(&r, 1) != RL_OK) {
            rc = 1;
            break;
        }
        if (nvn_counters_begin(&st, false, false) == UINT32_MAX || nvn_counters_report(&r, 1, addr) != RL_OK) {
            rc = 2;
            break;
        }
        nvn_st64(nvn_guest(mem), addr + 16, 0);
        st.render_mode = mode;
        st.render_addr = addr;
        bool run = false;
        if (nvn_draw_render_enabled_gpu(&r, &run) != RL_OK || !run || !st.cond_buf || !nvn_vk_recording()) {
            rc = 3;
            break;
        }
        uint64_t off = st.cond_off;
        if (!nvn_vk_flush(&r)) {
            rc = 4;
            break;
        }
        uint32_t want = (rl_ld64(mem, addr) == 0) == (mode == NVN_RENDER_IF_EQUAL);
        if (nvn_counters_cond_word(off) != want)
            rc = 5 + (int)mode;
    }
    /* A report of batch N decides a draw in batch N+1 while N is on the device (no wait), from N's own query pool;
     * a newer report over the same address, in a batch that went too, is the one read. */
    pthread_mutex_lock(&rq.mu);
    rq.hold = true;
    pthread_mutex_unlock(&rq.mu);
    bool run = false;
    uint64_t at = addr + 32;
    nvn_st64(nvn_guest(mem), at + 16, 0);
    st.render_mode = NVN_RENDER_IF_EQUAL;
    st.render_addr = at;
    if (!rc && (!nvn_vk_begin(&r) || nvn_counters_reset(&r, 1) != RL_OK ||
                nvn_counters_begin(&st, false, false) == UINT32_MAX || nvn_counters_report(&r, 1, at) != RL_OK))
        rc = 20;
    if (!rc && (nvn_draw_render_enabled_gpu(&r, &run) != RL_OK || !run || !st.cond_buf))
        rc = 21;
    uint64_t off = st.cond_off;
    if (!rc && (!nvn_vk_submit(&r) || !nvn_vk_begin(&r)))
        rc = 22;
    if (!rc && (nvn_draw_render_enabled_gpu(&r, &run) != RL_OK || !run || !st.cond_buf ||
                !nvn_counters_report_due(at, 16)))
        rc = 23;
    uint32_t newer = rec;
    if (!rc && (nvn_counters_reset(&r, 1) != RL_OK || nvn_counters_begin(&st, false, false) == UINT32_MAX ||
                nvn_counters_report(&r, 1, at) != RL_OK || !nvn_vk_submit(&r) || !nvn_vk_begin(&r)))
        rc = 24;
    /* The newer report decides (staged, or waited for): never the predicate made from the older one. Checked by the
     * batch the predicate was copied from, not by its offset: when the older batch finished before this one began,
     * its slot records this one and hands out its first entry again, at the older predicate's offset. */
    if (!rc && (nvn_draw_render_enabled_gpu(&r, &run) != RL_OK || !run ||
                (st.cond_buf && (!cdev.last.valid || cdev.last.src != newer))))
        rc = 25;
    /* A report in batch N with no condition read in N: its staged results decide a draw in N+1 with no wait. */
    at = addr + 64;
    nvn_st64(nvn_guest(mem), at + 16, 0);
    st.render_addr = at;
    if (!rc && (!nvn_vk_begin(&r) || nvn_counters_reset(&r, 1) != RL_OK ||
                nvn_counters_begin(&st, false, false) == UINT32_MAX || nvn_counters_report(&r, 1, at) != RL_OK ||
                !nvn_vk_submit(&r) || !nvn_vk_begin(&r)))
        rc = 26;
    if (!rc && (nvn_draw_render_enabled_gpu(&r, &run) != RL_OK || !run || !st.cond_buf ||
                !nvn_counters_report_due(at, 16)))
        rc = 27;
    off = st.cond_off;
    pthread_mutex_lock(&rq.mu);
    rq.hold = false;
    pthread_cond_broadcast(&rq.cv);
    pthread_mutex_unlock(&rq.mu);
    if (!rc && (!nvn_vk_flush(&r) || nvn_counters_cond_word(off) != (rl_ld64(mem, at) == 0)))
        rc = 28;
    st.cond_buf = NULL;
    if (!nvn_vk_settle() && !rc)
        rc = 9;
    nvn_unlock();
    return rc;
}

int nvn_counters_cond_check(const uint8_t *mem, uint64_t addr)
{
    nvn_lock();
    int rc = 0;
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .mem = mem, .st = &st };
    /* A report recorded in the open batch writes 0 over 0xaa..: the check before it ran sees that 0. A timestamp
     * report's value is 0 whatever the device does, so it is taken with no wait (the batch stays open, the memory
     * keeps its old bytes until the completion); with RELIFT_NVN_COND_KNOWN=0 the check waits for the report. */
    bool known = nvn_draw_cond_known_on();
    nvn_fill(nvn_guest(mem), addr, 0xaa, 32);
    nvn_st64(nvn_guest(mem), addr + 16, 0);
    nvn_vk_begin(&r);
    if (nvn_counters_report(&r, 0, addr) != RL_OK)
        rc = 1;
    st.render_mode = NVN_RENDER_IF_EQUAL;
    st.render_addr = addr;
    bool run = false;
    if (!rc && (nvn_draw_render_enabled(&r, &run) != RL_OK || !run ||
                (known ? !nvn_vk_recording() || rl_ld64(mem, addr) == 0 : rl_ld64(mem, addr) != 0)))
        rc = 2;
    if (!rc && known && !nvn_vk_flush(&r))
        rc = 9;
    if (!rc && rl_ld64(mem, addr) != 0)
        rc = 10;
    /* Nothing recorded writes the second pair: the check reads memory as it is and leaves the batch open. */
    nvn_st64(nvn_guest(mem), addr + 64, 5);
    nvn_st64(nvn_guest(mem), addr + 80, 6);
    if (!rc && !nvn_vk_begin(&r))
        rc = 3;
    st.render_mode = NVN_RENDER_IF_NOT_EQUAL;
    st.render_addr = addr + 64;
    if (!rc && (nvn_draw_render_enabled(&r, &run) != RL_OK || !run || !nvn_vk_recording()))
        rc = 4;
    st.render_mode = NVN_RENDER_IF_EQUAL;
    if (!rc && (nvn_draw_render_enabled(&r, &run) != RL_OK || run || !nvn_vk_recording()))
        rc = 5;
    /* A report due into the pair's second value: known (no wait) or waited for. */
    if (!rc && nvn_counters_report(&r, 0, addr + 80) != RL_OK)
        rc = 6;
    nvn_st64(nvn_guest(mem), addr + 64, 0);
    if (!rc && (nvn_draw_render_enabled(&r, &run) != RL_OK || !run || nvn_vk_recording() != known))
        rc = 7;
    /* A samples-passed report after draws (a value only the device knows) is waited for either way. */
    if (!rc && g.query_ok && nvn_vk_begin(&r) && nvn_counters_reset(&r, 1) == RL_OK) {
        uint32_t q = nvn_counters_begin(&st, false, false);
        if (q == UINT32_MAX || nvn_counters_report(&r, 1, addr + 128) != RL_OK)
            rc = 11;
        nvn_st64(nvn_guest(mem), addr + 144, 0);
        st.render_addr = addr + 128;
        if (!rc && (nvn_draw_render_enabled(&r, &run) != RL_OK || nvn_vk_recording()))
            rc = 12;
        if (!rc && run != (rl_ld64(mem, addr + 128) == 0))
            rc = 13;
    }
    if (!nvn_vk_settle() && !rc)
        rc = 8;
    nvn_unlock();
    return rc;
}

int nvn_counters_lost_check(rl_ctx *c, const uint8_t *mem, uint64_t addr)
{
    nvn_lock();
    int rc = 0;
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = mem, .st = &st };
    nvn_fill(nvn_guest(mem), addr, 0xaa, 32);
    nvn_vk_test_clear_lost();
    /* A report recorded, then a submit the device refuses: the batch is lost with its report. */
    if (!nvn_vk_begin(&r) || nvn_counters_report(&r, 0, addr) != RL_OK)
        rc = 1;
    nvn_vk_test_fail_submit(1);
    if (!rc && nvn_vk_submit(&r))
        rc = 2;
    if (!rc && !nvn_vk_lost_text())
        rc = 3;
    /* Nothing of the failed batch is due, and a conditional render over its report stops instead of reading it. */
    if (!rc && (nvn_counters_report_due(addr, 32) || nvn_counters_reports_pending()))
        rc = 4;
    st.render_mode = NVN_RENDER_IF_EQUAL;
    st.render_addr = addr;
    bool run = true;
    if (!rc && (nvn_draw_render_enabled(&r, &run) == RL_OK || run))
        rc = 5;
    if (!rc && (nvn_draw_render_enabled_gpu(&r, &run) == RL_OK || run))
        rc = 6;
    nvn_vk_test_clear_lost();
    nvn_unlock();
    return rc;
}

int nvn_counters_order_check(const uint8_t *mem, uint64_t addr)
{
    static const int stat_of[NVN_COUNTERS] = { -1, -2, 0, 1, 2, 8, 9, 3, 7, -1, 4, 5, 6, -3, -1 };
    static uint64_t occ[3], stats[3][STATS];
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    uint64_t absolute;
    if (!nvn_guest_range(nvn_guest(mem), addr, 256 + 16 * NVN_COUNTERS, &absolute))
        return -1;
    rps[rec].n = 0;
    for (uint32_t d = 0; d < 3; d++) {
        occ[d] = 1000 + d;
        for (uint32_t k = 0; k < STATS; k++)
            stats[d][k] = 100 * (d + 1) + k;
        qs[rec].owner[d] = &st;
        /* Five TES primitives, each sent through four GS instances. */
        qs[rec].geom[d] = d == 1 ? 4 : 0;
        if (d == 1)
            stats[d][3] = 20;
        qs[rec].feedback[d][0] = d == 1 ? 7 : 0;
        qs[rec].feedback[d][1] = d == 1 ? 20 : 0;
        /* Last draw: one patch expands to twelve primitives, not twelve TES invocations. */
        qs[rec].tess[d] = d != 0;
        if (d == 2) {
            stats[d][1] = 1;
            stats[d][5] = 12;
        }
    }
    for (uint32_t t = 1; t < NVN_COUNTERS; t++)
        rps[rec].ev[rps[rec].n++] = (event){ .st = &st, .type = t, .slot = 0 };
    for (uint32_t t = 0; t < NVN_COUNTERS; t++)
        rps[rec].ev[rps[rec].n++] = (event){ .st = &st, .addr = absolute + 16 * t, .type = t, .slot = 1, .report = true, .valid = t != 0 };
    rps[rec].ev[rps[rec].n++] = (event){ .st = &st, .type = 3, .slot = 2 };
    for (uint32_t t = 0; t < NVN_COUNTERS; t++)
        rps[rec].ev[rps[rec].n++] = (event){ .st = &st, .addr = absolute + 256 + 16 * t, .type = t, .slot = 3, .report = true, .valid = t != 0 };
    walk(rec, occ, stats, NULL, 3, rps[rec].n, 77000000);
    rps[rec].n = 0;
    for (uint32_t r = 0; r < 2; r++)
        for (uint32_t t = 0; t < NVN_COUNTERS; t++) {
            uint64_t want = 0;
            uint32_t first = r == 1 && t == 3 ? 2 : 0, last = r == 0 ? 1 : 3;
            for (uint32_t dr = first; dr < last; dr++) {
                int k = stat_of[t];
                if (k >= 0)
                    want += stats[dr][k];
                else if (k == -2)
                    want += occ[dr];
                else if (k == -3)
                    want += dr == 1 ? stats[dr][4] : dr == 2 ? 12 : stats[dr][1];
                else if (t == 9 && dr != 0)
                    want += dr == 1 ? 5 : 12;
                else if (t == 14 && dr == 1)
                    want += 7;
            }
            uint64_t got = rl_ld64(mem, addr + 256 * r + 16 * t), when = rl_ld64(mem, addr + 256 * r + 16 * t + 8);
            if (got != want || when != nvn_gpu_ticks(77000000))
                return 1 + (int)(r * NVN_COUNTERS + t);
        }
    return 0;
}

#ifdef RL_CHECKS
static void *complete_first_slot(void *unused)
{
    (void)unused;
    complete(0);
    return NULL;
}

bool nvn_counters_test_predicate_completion(uint64_t at)
{
    cdev.last.valid = true;
    cdev.last.slot = 0;
    cdev.last.at = at;
    nvn_counters_slot(1);
    nvn_counters_batch_begin(NULL);
    pthread_t thread;
    if (pthread_create(&thread, NULL, complete_first_slot, NULL))
        return false;
    publish_event((event){ .report = true, .addr = at });
    pthread_join(thread, NULL);
    nvn_counters_abandon();
    return !cdev.last.valid;
}

bool nvn_counters_test_predicate_capacity(void)
{
    for (uint32_t i = 0; i <= COND_ENTRIES; i++) {
        nvn_counters_batch_begin(NULL);
        if (cond_entry() == UINT32_MAX || nvn_counters_need_submit())
            return false;
        nvn_counters_submitted(0);
        nvn_counters_settle(rec);
    }
    return true;
}

bool nvn_counters_test_predicate_reuse(void)
{
    nvn_counters_batch_begin(NULL);
    cdev.last.slot = rec;
    cdev.last.entry = cond_entry();
    cdev.last.valid = true;
    nvn_counters_submitted(0);
    nvn_counters_settle(rec);
    nvn_counters_batch_begin(NULL);
    return !cdev.last.valid && cond_entry() == cdev.last.entry;
}

/* Force the reports thread to complete a previously submitted batch between
 * a range snapshot and its publication, without changing the replay stream. */
bool nvn_counters_test_hold(bool hold)
{
    bool completed = false;
    pthread_mutex_lock(&rq.mu);
    rq.hold = hold;
    if (!hold) {
        pthread_cond_broadcast(&rq.cv);
        for (uint32_t i = 0; i < NVN_SLOTS; i++) {
            if (!rps[i].queued || !rps[i].n || !rps[i].value || !rq.started)
                continue;
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 5;
            while (!rps[i].done && !pthread_cond_timedwait(&rq.cv, &rq.mu, &until))
                ;
            completed = rps[i].done;
            break;
        }
    }
    pthread_mutex_unlock(&rq.mu);
    return completed;
}
#endif

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_counters(void)
{
    uint64_t h = 0;
    SNAP(cc_fails);
    return h;
}
#endif
