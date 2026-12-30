#include "nvn_memory.h"
/**
 * @file nvn_pipe.c
 * @brief Pipelines and the persistent pipeline cache (see nvn_pipe.h).
 *
 * The cache file is "RLPLC002", the identity it was made for (device and
 * driver UUIDs, driver version, vendor and device ids, the SHA-256 of the
 * build's shader table index), the SHA-256 of the driver's cache data, and
 * that data. Any difference discards the file.
 *
 * What the driver compiles of a program (its stage libraries, compute
 * pipelines and whole pipelines) is kept in the cache of its group, the
 * programs whose keys start with the same byte: a file per group under
 * programs/ ("RLPLP002", the device and driver identity, the SHA-256 of the
 * data, its size and the data). During the warm-up a group's cache stays
 * open once a make opened it; at the warm-up's end every group is written
 * and destroyed, and after it a group a make opened is written (when the
 * driver added to it) and destroyed once no make has used it for 5 s. The
 * driver then holds only the groups in use in play: one cache of every program Ocarina warms held 6.7 GB of host
 * memory for the whole run. A file per program instead would repeat about
 * 2 MB the driver puts in every cache (measured on the RTX 3090), 80 GB for
 * Ocarina's 41,000 programs. The file above keeps the rest: linked pipelines
 * and the vertex input and fragment output libraries.
 */
#include "nvn_module.h"
#include <relift/thread_name.h>
#include "nvn_pipe.h"

#include <relift/datacheck.h>
#include <relift/settings.h>
#include <relift/warmup.h>

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <unistd.h>

#define CACHE_MAGIC "RLPLC002"
#define CACHE_IDENTITY 112u
#define CACHE_HEAD (8u + 64u + CACHE_IDENTITY + 8u)
#define SAVE_INTERVAL_NS (60ull * 1000000000ull)
/** @brief How soon after a pipeline compiled during play the keys and cache are written again. */
#define SAVE_AFTER_LATE_NS (2ull * 1000000000ull)

/** @brief One made thing (a library or a pipeline) in a table keyed by bytes. */
typedef struct entry {
    uint8_t *key;
    size_t len;
    uint32_t hash;
    VkPipeline p;
    /** @brief 0 while a thread is making it, 1 made, 2 the driver refused, 3 made for the driver's cache and destroyed. */
    int state;
    /** @brief A draw needs the handle a cache-only warm-up is building. */
    bool wanted;
    /** @brief A draw has requested this stage key, regardless of which thread built it. */
    bool drawn;
} entry;

typedef struct table {
    entry **slot;
    uint32_t cap, n;
} table;


static struct {
    VkPipelineLayout layout, clayout, mlayout;
    VkPipelineCache cache;
    bool gpl, warmed, dirty, cache_ctl;
    pthread_mutex_t lock;
    pthread_cond_t cv;
    table vi, pr, fs, fo, full, comp, mcomp, gcomp;
    uint64_t made, made_ns, late, late_ns, saved_ns, loaded;
    /** @brief When the last pipeline was compiled after warm-up (0: none since the last save), and the saver thread. */
    uint64_t late_at;
    bool saver;
    pthread_mutex_t save_lock;
    nvn_pipe_rec *old, *fresh;
    uint32_t nold, nfresh, capfresh;
    /** @brief Reservations for extra runtime-kind fragment handles from recorded draws. */
    uint32_t fallbacks;
    /** @brief Additional live handles reserved by new guest registrations, never the full table walk. */
    uint32_t registered;
    table seen;
    uint8_t identity[CACHE_IDENTITY];
} P = { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .save_lock = PTHREAD_MUTEX_INITIALIZER };

void nvn_spec_sort(uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals)
{
    for (uint32_t i = 1; i < *n; i++) {
        VkSpecializationMapEntry e = map[i];
        uint32_t v = vals[i], j = i;
        while (j && map[j - 1].constantID > e.constantID) {
            map[j] = map[j - 1];
            vals[j] = vals[j - 1];
            j--;
        }
        map[j] = e;
        vals[j] = v;
    }
    uint32_t out = 0;
    for (uint32_t i = 0; i < *n; i++) {
        if (out && map[out - 1].constantID == map[i].constantID)
            continue;
        map[out] = map[i];
        vals[out++] = vals[i];
    }
    for (uint32_t i = 0; i < out; i++)
        map[i] = (VkSpecializationMapEntry){ map[i].constantID, 4 * i, 4 };
    *n = out;
}

void nvn_pipe_set_layouts(VkPipelineLayout graphics, VkPipelineLayout compute)
{
    P.layout = graphics;
    P.clayout = compute;
}

void nvn_pipe_set_mesh_layout(VkPipelineLayout mesh) { P.mlayout = mesh; }

bool nvn_pipe_uses_libraries(void) { return P.gpl; }

/** @brief A hash of n bytes for the in-memory tables, eight bytes a step (keys are a few hundred bytes). */
static uint32_t hash_bytes(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, b + i, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    uint64_t w = 0;
    memcpy(&w, b + i, n - i);
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 29;
    return (uint32_t)h ^ (uint32_t)(h >> 32);
}

/** @brief Why the calling thread's last make failed (nvn_pipe_why). */
static _Thread_local char t_why[160];

/** @brief The entry for key in t; P.lock held. NULL when there is none. */
static entry *find_locked(table *t, const void *key, size_t len, uint32_t h)
{
    if (!t->cap)
        return NULL;
    for (uint32_t i = h & (t->cap - 1);; i = (i + 1) & (t->cap - 1)) {
        entry *e = t->slot[i];
        if (!e)
            return NULL;
        if (e->hash == h && e->len == len && !memcmp(e->key, key, len))
            return e;
    }
}

/** @brief Adds e to t; P.lock held. False when memory runs out. */
static bool add_locked(table *t, entry *e)
{
    if ((t->n + 1) * 2 > t->cap) {
        uint32_t cap = t->cap ? t->cap * 2 : 256;
        entry **slot = calloc(cap, sizeof *slot);
        if (!slot)
            return false;
        for (uint32_t i = 0; i < t->cap; i++)
            if (t->slot[i]) {
                uint32_t j = t->slot[i]->hash & (cap - 1);
                while (slot[j])
                    j = (j + 1) & (cap - 1);
                slot[j] = t->slot[i];
            }
        free(t->slot);
        t->slot = slot;
        t->cap = cap;
    }
    uint32_t j = e->hash & (t->cap - 1);
    while (t->slot[j])
        j = (j + 1) & (t->cap - 1);
    t->slot[j] = e;
    t->n++;
    return true;
}

/** @brief The pipeline made for key in t, or NULL when nobody has, or somebody is making it now; never waits. */
static VkPipeline peek(table *t, const void *key, size_t len, bool *record_draw)
{
    uint32_t h = hash_bytes(key, len);
    pthread_mutex_lock(&P.lock);
    entry *e = find_locked(t, key, len, h);
    VkPipeline p = e && e->state == 1 ? e->p : NULL;
    if (!nvn_vk_range_worker() && record_draw && (!e || !e->drawn)) {
        *record_draw = true;
        if (e)
            e->drawn = true;
    }
    pthread_mutex_unlock(&P.lock);
    return p;
}

/** @brief The warm-up thread is making a library only for the driver's cache: it is destroyed once made. */
static _Thread_local bool t_release;
/** @brief The library the calling thread made for the cache and destroyed, or found already so. */
static _Thread_local bool t_released;

/**
 * @brief Claims a missing entry (*mine) or waits for its maker. Returns NULL on
 * allocation failure, a range miss or a cache-only hit without a live handle.
 * Demand can reclaim a cache-only entry and write e->p immediately after unlock.
 * A range worker only looks up ready entries and never waits for a make.
 */
static entry *claim(table *t, const void *key, size_t len, bool *mine)
{
    uint32_t h = hash_bytes(key, len);
    pthread_mutex_lock(&P.lock);
    entry *e = find_locked(t, key, len, h);
    *mine = false;
    /* a thread preparing a range takes only a made pipeline: it never claims, makes or waits for one, so a make it
     * could not finish is never recorded as failed for the replay thread */
    if (nvn_vk_range_worker()) {
        bool ready = e && e->state == 1;
        pthread_mutex_unlock(&P.lock);
        if (!ready)
            NVN_OWNER("a pipeline to make");
        return ready ? e : NULL;
    }
    uint32_t held = 0;
    if (!e) {
        e = calloc(1, sizeof *e);
        uint8_t *k = malloc(len);
        if (e && k) {
            memcpy(k, key, len);
            e->key = k;
            e->len = len;
            e->hash = h;
        }
        if (!e || !k || !add_locked(t, e)) {
            free(e);
            free(k);
            pthread_mutex_unlock(&P.lock);
            return NULL;
        }
        *mine = true;
    } else {
        /* A warm-up worker holds a place at the compile gate; the thread making e may need one to finish it. */
        if (e->state == 0)
            held = nvn_gate_pause();
        while (e->state == 0)
            pthread_cond_wait(&P.cv, &P.lock);
        if (e->state == 3) {
            /* the warm-up destroyed it: a warm-up has it in the cache already; a draw makes it again from the cache */
            if (t_release) {
                t_released = true;
                e = NULL;
            } else {
                e->state = 0;
                *mine = true;
            }
        } else if (e->state == 2)
            snprintf(t_why, sizeof t_why, "an earlier make of the same pipeline or library failed");
    }
    pthread_mutex_unlock(&P.lock);
    nvn_gate_resume(held);
    return e;
}


/** @brief Counts every change a draw's pipeline can depend on: an entry finished, or the warm-up ended. */
static _Atomic uint64_t g_gen;

static void finish(entry *e, VkPipeline p)
{
    pthread_mutex_lock(&P.lock);
    e->p = p;
    atomic_fetch_add_explicit(&g_gen, 1, memory_order_release);
    e->state = p ? 1 : 2;
    pthread_cond_broadcast(&P.cv);
    pthread_mutex_unlock(&P.lock);
}

/** @brief nvn_pipe_claim_check's two threads: the one making the entry, and the warm-up worker that wants it. */
static struct {
    table t;
    entry *made;
    _Atomic int step;
} cc;

static void *cc_worker(void *arg)
{
    rl_thread_name("relift-compile");
    (void)arg;
    nvn_gate_enter();
    atomic_store(&cc.step, 2);
    bool mine;
    entry *e = claim(&cc.t, "k", 1, &mine);
    atomic_store(&cc.step, e && !mine && e->state == 1 ? 4 : 5);
    nvn_gate_leave();
    return NULL;
}

static void *cc_maker(void *arg)
{
    rl_thread_name("relift-pipeline");
    (void)arg;
    while (atomic_load(&cc.step) < 2)
        rl_sleep_ns(1000000);
    rl_sleep_ns(50000000);
    nvn_gate_enter();
    finish(cc.made, (VkPipeline)(uintptr_t)1);
    atomic_store(&cc.step, 3);
    nvn_gate_leave();
    return NULL;
}

/** @brief Tests gate progress, then a duplicate cache hit followed by demand
 * rebuilding the library before the duplicate can read its result. */
int nvn_pipe_claim_check(uint32_t limit_ms)
{
    memset(&cc, 0, sizeof cc);
    bool mine;
    cc.made = claim(&cc.t, "k", 1, &mine);
    if (!cc.made || !mine)
        return 1;
    atomic_store(&cc.step, 1);
    pthread_t a, b;
    if (pthread_create(&a, NULL, cc_worker, NULL) || pthread_create(&b, NULL, cc_maker, NULL))
        return 2;
    for (uint32_t ms = 0; ms < limit_ms && atomic_load(&cc.step) < 4; ms++)
        rl_sleep_ns(1000000);
    int step = atomic_load(&cc.step);
    if (step < 4)
        return 10 + step;
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    if (step != 4)
        return 3;

    uint32_t key = 0;
    entry *cached = claim(&cc.t, &key, sizeof key, &mine);
    if (!cached || !mine)
        return 4;
    pthread_mutex_lock(&P.lock);
    cached->state = 3;
    pthread_mutex_unlock(&P.lock);
    t_release = true;
    t_released = false;
    entry *duplicate = claim(&cc.t, &key, sizeof key, &mine);
    bool hit = t_released && !mine;
    t_release = t_released = false;
    entry *demanded = claim(&cc.t, &key, sizeof key, &mine);
    if (!hit || demanded != cached || !mine)
        return 5;
    finish(demanded, (VkPipeline)(uintptr_t)2);
    if (duplicate)
        return 6;
    return claim(&cc.t, &key, sizeof key, &mine) == demanded && !mine ? 0 : 7;
}

/** @brief nvn_pipe_range_claim_check's range worker: claims key "w" (never made) and key "k" (being made). */
static struct {
    table t;
    nvn_rctx *rc;
    entry *absent, *making;
    const char *why;
} rcc;

static void *rcc_worker(void *arg)
{
    (void)arg;
    nvn_vk_rctx_use(rcc.rc);
    bool mine;
    rcc.absent = claim(&rcc.t, "w", 1, &mine);
    rcc.making = claim(&rcc.t, "k", 1, &mine);
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_failed(rcc.rc, &rcc.why);
    return NULL;
}

int nvn_pipe_range_claim_check(void)
{
    memset(&rcc.t, 0, sizeof rcc.t);
    bool mine;
    entry *k = claim(&rcc.t, "k", 1, &mine);
    if (!k || !mine)
        return 1;
    if (!(rcc.rc = nvn_vk_rctx_new()))
        return 2;
    nvn_vk_rctx_copy(rcc.rc, NULL);
    pthread_t th;
    if (pthread_create(&th, NULL, rcc_worker, NULL))
        return 3;
    pthread_join(th, NULL);
    nvn_vk_rctx_free(rcc.rc);
    /* the worker got neither (it did not wait for "k") and failed its range */
    if (rcc.absent || rcc.making || !rcc.why)
        return 4;
    /* nothing was left claimed or failed for the replay thread: it makes "w" itself */
    entry *w = claim(&rcc.t, "w", 1, &mine);
    if (!w || !mine)
        return 5;
    finish(w, (VkPipeline)(uintptr_t)1);
    finish(k, (VkPipeline)(uintptr_t)2);
    return w->state == 1 && k->state == 1 ? 0 : 6;
}

static bool record_known(table *t, const nvn_pipe_rec *rec);

static struct {
    table t;
    nvn_rctx *rc;
    nvn_pipe_rec seen, fresh;
    bool seen_new, fresh_new;
    const char *why_seen, *why_fresh;
} rrc;

static void *rrc_worker(void *arg)
{
    (void)arg;
    nvn_vk_rctx_use(rrc.rc);
    rrc.seen_new = record_known(&rrc.t, &rrc.seen);
    nvn_vk_rctx_failed(rrc.rc, &rrc.why_seen);
    rrc.fresh_new = record_known(&rrc.t, &rrc.fresh);
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_failed(rrc.rc, &rrc.why_fresh);
    return NULL;
}

int nvn_pipe_range_record_check(void)
{
    memset(&rrc, 0, sizeof rrc);
    rrc.seen.kind = NVN_REC_GRAPHICS;
    rrc.fresh.kind = NVN_REC_COMPUTE;
    bool mine;
    entry *e = claim(&rrc.t, &rrc.seen, sizeof rrc.seen, &mine);
    if (!e || !mine)
        return 1;
    finish(e, NULL);
    if (!(rrc.rc = nvn_vk_rctx_new()))
        return 2;
    nvn_vk_rctx_copy(rrc.rc, NULL);
    pthread_t th;
    if (pthread_create(&th, NULL, rrc_worker, NULL))
        return 3;
    pthread_join(th, NULL);
    nvn_vk_rctx_free(rrc.rc);
    if (rrc.seen_new || rrc.why_seen)
        return 4;
    if (rrc.fresh_new || !rrc.why_fresh)
        return 5;
    return find_locked(&rrc.t, &rrc.fresh, sizeof rrc.fresh, hash_bytes(&rrc.fresh, sizeof rrc.fresh)) ? 6 : 0;
}

/** @brief The calling thread makes the warm-up's own items, which the compile screen counts itself. */
static _Thread_local bool t_quiet;
/** @brief Whether the last create_graphics of this thread was a late compile (for stage_key_log). */
static _Thread_local bool t_late_last;
/**
 * @brief The draw asked for a new stage key. Record demand, not which thread won the race to compile it.
 */
static _Thread_local bool t_record_draw;


const char *nvn_pipe_why(void) { return t_why[0] ? t_why : "no reason was noted"; }

/** @brief Notes why a make failed, for nvn_pipe_why. */
static void note_why(const char *what, VkResult vr)
{
    snprintf(t_why, sizeof t_why, "the driver returned %d making the %s", (int)vr, what);
}

void nvn_pipe_screen_quiet(void) { t_quiet = true; }

bool nvn_pipe_is_warm_worker(void) { return t_quiet; }

/** @brief A compile the calling thread waits for is queued: the compile screen counts it. */
static void screen_queue(void)
{
    if (!t_quiet)
        rl_warmup_queue(1);
}

/** @brief That compile is done; a pass that has run long enough with no window gets one opened. */
static void screen_done(bool failed)
{
    if (t_quiet)
        return;
    rl_warmup_done(1, failed ? 1u : 0u);
    if (rl_warmup_window_due())
        (void)nvn_vk_window_early();
}

/** @brief VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR, which the generated headers do not carry. */
#define PIPELINE_CAPTURE_STATISTICS 0x40u

/** @brief Creates a graphics pipeline, timing it and counting it as late when it compiles after warm-up. */
/** @brief The result of the calling thread's last driver pipeline create (nvn_pipe_last_result). */
static _Thread_local VkResult t_last_result = VK_SUCCESS;

int nvn_pipe_last_result(void) { return (int)t_last_result; }

/** @brief One program's cache (see the file comment), open for one make. */
typedef struct prog_cache {
    uint32_t group;
    bool held;
} prog_cache;

static VkPipelineCache prog_open(nvn_shader_id id, prog_cache *pc);
static void prog_close(prog_cache *pc);
static void groups_close(void);
static void groups_write(void);
static void groups_close_idle(uint64_t now);

static VkResult create_graphics(VkGraphicsPipelineCreateInfo *ci, const char *what, VkPipeline *out,
                                VkPipelineCache cache)
{
    nvn_vk_range_hazard(NVN_HZ_PIPELINE);
    bool probe = P.warmed && P.cache_ctl;
    uint64_t t0 = rl_clock_ns();
    VkPipelineCreateFlags flags = ci->flags;
    if (probe)
        ci->flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    else
        screen_queue();
    if (!probe)
        nvn_gate_enter();
    VkResult vr = VK(vkCreateGraphicsPipelines)(g.dev, cache, 1, ci, NULL, out);
    if (!probe)
        nvn_gate_leave();
    bool compiled = false;
    if (vr == VK_PIPELINE_COMPILE_REQUIRED) {
        ci->flags = flags;
        screen_queue();
        nvn_gate_enter();
        t0 = rl_clock_ns();
        vr = VK(vkCreateGraphicsPipelines)(g.dev, cache, 1, ci, NULL, out);
        nvn_gate_leave();
        compiled = true;
    }
    /* Late: a compile after the warm-up that a draw waits for; the warm-up's own workers are not late. */
    bool late = compiled && !t_quiet;
    t_late_last = late;
    uint64_t dt = rl_clock_ns() - t0;
    t_last_result = vr;
    if (compiled || !probe)
        screen_done(vr != VK_SUCCESS);
    pthread_mutex_lock(&P.lock);
    if (compiled || !probe) {
        P.made++;
        P.made_ns += dt;
        P.dirty = true;
    }
    if (late) {
        P.late++;
        P.late_ns += dt;
        P.late_at = rl_clock_ns();
    }
    pthread_mutex_unlock(&P.lock);
    if (vr != VK_SUCCESS) {
        note_why(what, vr);
        rl_log(RL_LOG_ERROR, "nvn", "%sthe driver refused the %s: VkResult %d after %.1f ms", late ? "late compile: " : "",
               what, (int)vr, dt / 1e6);
    } else if (late || rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "%s%s created in %.1f ms", late ? "late compile: " : "", what, dt / 1e6);
    return vr;
}

/** @brief The dynamic states of every pipeline (dyn_states adds the optional ones). */
static const VkDynamicState dynamic_states[] = {
    VK_DYNAMIC_STATE_VIEWPORT,
    VK_DYNAMIC_STATE_SCISSOR,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
    VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
    VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_DEPTH_BIAS,
    VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_LINE_WIDTH,
    VK_DYNAMIC_STATE_CULL_MODE,
    VK_DYNAMIC_STATE_FRONT_FACE,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
    VK_DYNAMIC_STATE_STENCIL_OP,
    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
    VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
};
#define BASE_DYNAMIC (sizeof dynamic_states / sizeof dynamic_states[0])
/** @brief VK_DYNAMIC_STATE_VIEWPORT_SHADING_RATE_PALETTE_NV. */
#define DYNAMIC_SHADING_RATE_PALETTE ((VkDynamicState)1000164004)

void nvn_pipe_set_dynamic(VkCommandBuffer cb, const nvn_pipe_key *k)
{
    /* Each state is set when it differs from the value the command buffer last had: most draws change none of them. */
    uint32_t v[4];
    if (g.dynamic_a2c) {
        v[0] = nvn_a2c_native(k->alpha_to_coverage);
        if (nvn_dyn_changed(NVN_DYN_A2C, v, sizeof v[0]))
            VK(vkCmdSetAlphaToCoverageEnableEXT)(cb, v[0]);
    }
    if (g.dynamic_depth_clamp) {
        v[0] = k->depth_clamp == 1;
        if (nvn_dyn_changed(NVN_DYN_DEPTH_CLAMP, v, sizeof v[0]))
            VK(vkCmdSetDepthClampEnableEXT)(cb, v[0]);
    }
    v[0] = (uint32_t)k->cull;
    if (nvn_dyn_changed(NVN_DYN_CULL_MODE, v, sizeof v[0]))
        VK(vkCmdSetCullMode)(cb, k->cull);
    v[0] = (uint32_t)k->front;
    if (nvn_dyn_changed(NVN_DYN_FRONT_FACE, v, sizeof v[0]))
        VK(vkCmdSetFrontFace)(cb, (VkFrontFace)k->front);
    v[0] = (uint32_t)k->depth_test;
    if (nvn_dyn_changed(NVN_DYN_DEPTH_TEST, v, sizeof v[0]))
        VK(vkCmdSetDepthTestEnable)(cb, k->depth_test);
    v[0] = (uint32_t)k->depth_write;
    if (nvn_dyn_changed(NVN_DYN_DEPTH_WRITE, v, sizeof v[0]))
        VK(vkCmdSetDepthWriteEnable)(cb, k->depth_write);
    v[0] = (uint32_t)k->depth_func;
    if (nvn_dyn_changed(NVN_DYN_DEPTH_COMPARE, v, sizeof v[0]))
        VK(vkCmdSetDepthCompareOp)(cb, (VkCompareOp)k->depth_func);
    v[0] = (uint32_t)k->stencil_test;
    if (nvn_dyn_changed(NVN_DYN_STENCIL_TEST, v, sizeof v[0]))
        VK(vkCmdSetStencilTestEnable)(cb, k->stencil_test);
    v[0] = (uint32_t)k->front_ops.failOp;
    v[1] = (uint32_t)k->front_ops.passOp;
    v[2] = (uint32_t)k->front_ops.depthFailOp;
    v[3] = (uint32_t)k->front_ops.compareOp;
    if (nvn_dyn_changed(NVN_DYN_STENCIL_OP_FRONT, v, sizeof v))
        VK(vkCmdSetStencilOp)(cb, VK_STENCIL_FACE_FRONT_BIT, k->front_ops.failOp, k->front_ops.passOp,
                              k->front_ops.depthFailOp, k->front_ops.compareOp);
    v[0] = (uint32_t)k->back_ops.failOp;
    v[1] = (uint32_t)k->back_ops.passOp;
    v[2] = (uint32_t)k->back_ops.depthFailOp;
    v[3] = (uint32_t)k->back_ops.compareOp;
    if (nvn_dyn_changed(NVN_DYN_STENCIL_OP_BACK, v, sizeof v))
        VK(vkCmdSetStencilOp)(cb, VK_STENCIL_FACE_BACK_BIT, k->back_ops.failOp, k->back_ops.passOp,
                              k->back_ops.depthFailOp, k->back_ops.compareOp);
    v[0] = (uint32_t)k->bias_enable;
    if (nvn_dyn_changed(NVN_DYN_DEPTH_BIAS_ENABLE, v, sizeof v[0]))
        VK(vkCmdSetDepthBiasEnable)(cb, k->bias_enable);
    v[0] = (uint32_t)k->rasterizer_discard;
    if (nvn_dyn_changed(NVN_DYN_RASTERIZER_DISCARD, v, sizeof v[0]))
        VK(vkCmdSetRasterizerDiscardEnable)(cb, k->rasterizer_discard);
}

static const VkShaderStageFlagBits stage_bits[NVN_STAGES] = { VK_SHADER_STAGE_VERTEX_BIT,
                                                              VK_SHADER_STAGE_FRAGMENT_BIT,
                                                              VK_SHADER_STAGE_GEOMETRY_BIT,
                                                              VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
                                                              VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                                                              0,
                                                              VK_SHADER_STAGE_TASK_BIT_EXT,
                                                              VK_SHADER_STAGE_MESH_BIT_EXT };

/** @brief The create infos that several libraries and the monolithic pipeline share. */
typedef struct state {
    VkPipelineShaderStageCreateInfo stages[NVN_STAGES];
    VkSpecializationInfo si[NVN_STAGES];
    uint32_t ns;
    /** @brief The stages whose module handles fill_state acquired until release_modules. */
    nvn_shader_id held[NVN_STAGES];
    VkPipelineVertexInputStateCreateInfo vi;
    nvn_divisor_state rates;
    VkPipelineInputAssemblyStateCreateInfo ia;
    VkPipelineTessellationStateCreateInfo ts;
    int swizzle_axes[16 * 4];
    VkShaderModule swizzled, spans;
    struct {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        uint32_t viewportCount;
        const int *pViewportSwizzles;
    } swizzle;
    struct {
        VkStructureType sType;
        const void *pNext;
        VkBool32 negativeOneToOne;
    } clip;
    VkPipelineViewportStateCreateInfo vp;
    struct {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        int conservativeRasterizationMode;
        float extraPrimitiveOverestimationSize;
    } conservative;
    struct {
        VkStructureType sType;
        const void *pNext;
        int provokingVertexMode;
    } provoking;
    struct {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        VkBool32 depthClipEnable;
    } depth_clip;
    VkSampleMask sample_mask;
    VkSampleLocationEXT locations[16];
    VkPipelineSampleLocationsStateCreateInfoEXT sl;
    /** @brief VkPipelineCoverageModulationStateCreateInfoNV (VK_NV_framebuffer_mixed_samples). */
    struct {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        int coverageModulationMode;
        VkBool32 coverageModulationTableEnable;
        uint32_t coverageModulationTableCount;
        const float *pCoverageModulationTable;
    } cm;
    float cm_table[16];
    /** @brief VkPipelineCoverageReductionStateCreateInfoNV (VK_NV_coverage_reduction_mode). */
    struct {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        int coverageReductionMode;
    } cr;
    /** @brief VkPipelineCoverageToColorStateCreateInfoNV (VK_NV_fragment_coverage_to_color). */
    struct {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        VkBool32 coverageToColorEnable;
        uint32_t coverageToColorLocation;
    } c2c;
    /** @brief VkAttachmentSampleCountInfoAMD (the color and depth sample counts of mixed samples). */
    struct {
        VkStructureType sType;
        const void *pNext;
        uint32_t colorAttachmentCount;
        const VkSampleCountFlagBits *pColorAttachmentSamples;
        VkSampleCountFlagBits depthStencilAttachmentSamples;
    } counts;
    VkSampleCountFlagBits color_counts[MAX_RT];
    VkPipelineRasterizationStateCreateInfo rs;
    VkPipelineMultisampleStateCreateInfo ms;
    VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendStateCreateInfo cb;
    VkPipelineDynamicStateCreateInfo dy;
    VkDynamicState dyn[BASE_DYNAMIC + 4];
    struct {
        VkStructureType sType;
        const void *pNext;
        VkBool32 shadingRateImageEnable;
        uint32_t viewportCount;
        const void *pShadingRatePalettes;
    } sri;
    VkPipelineRenderingCreateInfo ri, ri_view;
} state;

/**
 * @brief The dynamic states of s: the base ones, the depth bounds range when bounds (the fragment library holds the
 * test) and the shading-rate palette when palette (the pre-raster library holds the viewport state).
 */
static void dyn_states(state *s, bool bounds, bool palette)
{
    memcpy(s->dyn, dynamic_states, sizeof dynamic_states);
    if (!s->vp.viewportCount) {
        s->dyn[0] = VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT;
        s->dyn[1] = VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT;
    }
    uint32_t n = BASE_DYNAMIC;
    if (g.dynamic_a2c)
        s->dyn[n++] = VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT;
    if (g.dynamic_depth_clamp)
        s->dyn[n++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
    if (bounds)
        s->dyn[n++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;
    if (palette)
        s->dyn[n++] = DYNAMIC_SHADING_RATE_PALETTE;
    s->dy = (VkPipelineDynamicStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                .dynamicStateCount = n,
                                                .pDynamicStates = s->dyn };
}

/** @brief Drops the module handles s holds: the modules are destroyed when no other pipeline creation holds them. */
static void release_modules(state *s)
{
    if (s->spans)
        VK(vkDestroyShaderModule)(g.dev, s->spans, NULL);
    if (s->swizzled)
        VK(vkDestroyShaderModule)(g.dev, s->swizzled, NULL);
    for (uint32_t i = 0; i < NVN_STAGES; i++)
        if (s->held[i]) {
            nvn_module_release(s->held[i]);
            s->held[i] = 0;
        }
}

bool nvn_pipe_dynamic_count(const nvn_pipe_key *k)
{
    /* The NV palette and swizzle chains carry an array sized to the viewport
     * count. Emulated swizzles also change the final shader itself. */
    if (!g.multi_viewport || k->shading_rate || k->last_viewport >= 16 ||
        k->viewport_swizzle != NVN_VIEWPORT_SWIZZLE_IDENTITY)
        return false;
    for (unsigned i = 0; i < k->last_viewport; i++)
        if (k->extra_swizzles[i] != NVN_VIEWPORT_SWIZZLE_IDENTITY)
            return false;
    return true;
}

/** @brief Fills s for k, holding the module handle of every stage; false (nothing held) when one cannot be made. */
bool nvn_vertex_input(const nvn_pipe_key *k, nvn_divisor_state *rates, VkPipelineVertexInputStateCreateInfo *vi)
{
    if (k->nbind > NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS || k->nattr > NVN_VERTEX_ATTRIBS)
        return false;
    rates->sType = (VkStructureType)1000190001;
    rates->pNext = NULL;
    rates->count = 0;
    rates->entries = rates->data;
    for (uint32_t i = 0; i < k->nbind; ++i) {
        const nvn_vertex_binding *b = &k->bind[i];
        rates->bindings[i] = (VkVertexInputBindingDescription){ b->binding, b->stride,
            b->divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX };
        if (b->divisor > 1) {
            if (b->divisor > g.max_vertex_divisor)
                return false;
            rates->data[rates->count].binding = b->binding;
            rates->data[rates->count++].divisor = b->divisor;
        }
    }
    *vi = (VkPipelineVertexInputStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .pNext = rates->count ? rates : NULL, .vertexBindingDescriptionCount = k->nbind,
        .pVertexBindingDescriptions = rates->bindings, .vertexAttributeDescriptionCount = k->nattr,
        .pVertexAttributeDescriptions = k->attr };
    return true;
}

static bool fill_state(state *s, const nvn_pipe_key *k)
{
    memset(s->held, 0, sizeof s->held);
    s->swizzled = s->spans = NULL;
    if (!nvn_vertex_input(k, &s->rates, &s->vi))
        return false;
    for (uint32_t i = 0; i < NVN_STAGES; ++i)
        if (k->mods[i] && (g.subgroup_rejected & stage_bits[i])) {
            rl_log(RL_LOG_ERROR, "nvn", "required subgroup %u exceeds the invocation budget for stage 0x%x",
                   g.subgroup.width, stage_bits[i]);
            return false;
        }
    if (k->last_viewport >= 16 || (k->last_viewport && !g.multi_viewport))
        return false;
    uint32_t count = k->last_viewport + 1u, axes[16];
    bool swizzled = false;
    for (uint32_t i = 0; i < count; i++) {
        axes[i] = i ? k->extra_swizzles[i - 1] : k->viewport_swizzle;
        swizzled |= axes[i] != NVN_VIEWPORT_SWIZZLE_IDENTITY;
        for (unsigned j = 0; j < 4; j++)
            s->swizzle_axes[4 * i + j] = (int)(axes[i] >> (4 * j) & 7u);
    }
    uint32_t last = k->mods[7] ? 7 : k->mods[2] ? 2 : k->mods[4] ? 4 : 0;
    VkShaderModule handle[NVN_STAGES] = { NULL };
    for (uint32_t i = 0; i < NVN_STAGES; i++)
        if (k->mods[i] && stage_bits[i]) {
            if (i == last && swizzled && !g.viewport_swizzle)
                handle[i] = s->swizzled = nvn_module_swizzled(k->mods[i], axes, count);
            else
                handle[i] = nvn_module_acquire(k->mods[i]);
            if (!handle[i]) {
                release_modules(s);
                return false;
            }
            if (handle[i] != s->swizzled)
                s->held[i] = k->mods[i];
        }
    s->ns = 0;
    if (nvn_subpixel_active(k)) {
        s->spans = nvn_subpixel_shader(k);
        if (!s->spans) {
            release_modules(s);
            return false;
        }
        s->si[2] = (VkSpecializationInfo){ 4, k->spec_map[2], 4 * sizeof(uint32_t), k->spec[2] };
        s->stages[s->ns++] = nvn_pipe_stage((nvn_subgroup_policy){ 0 }, stage_bits[2], s->spans, &s->si[2]);
    }
    for (uint32_t i = 0; i < NVN_STAGES; i++)
        if (k->mods[i] && stage_bits[i]) {
            s->si[i] = (VkSpecializationInfo){ k->nspec[i], k->spec_map[i], 4u * k->nspec[i], k->spec[i] };
            s->stages[s->ns++] = nvn_pipe_stage(g.subgroup, stage_bits[i], handle[i], k->nspec[i] ? &s->si[i] : NULL);
        }
    s->ia = (VkPipelineInputAssemblyStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                      .topology = (VkPrimitiveTopology)k->topology,
                                                      .primitiveRestartEnable = k->primitive_restart };
    s->ts = (VkPipelineTessellationStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
                                                     .patchControlPoints = k->patch_points ? k->patch_points : 1 };
    swizzled &= g.viewport_swizzle;
    s->swizzle.sType = (VkStructureType)1000098000;
    s->swizzle.pNext = NULL;
    s->swizzle.flags = 0;
    s->swizzle.viewportCount = count;
    s->swizzle.pViewportSwizzles = s->swizzle_axes;
    s->clip.sType = (VkStructureType)1000355001;
    s->clip.pNext = swizzled ? &s->swizzle : NULL;
    s->clip.negativeOneToOne = VK_TRUE;
    s->vp = (VkPipelineViewportStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                 .pNext = k->negative_one_to_one ? (const void *)&s->clip
                                                          : swizzled             ? (const void *)&s->swizzle
                                                                                 : NULL,
                                                 .viewportCount = count,
                                                 .scissorCount = count };
    if (nvn_pipe_dynamic_count(k))
        s->vp.viewportCount = s->vp.scissorCount = 0;
    s->sri.sType = (VkStructureType)1000164000;
    s->sri.pNext = s->vp.pNext;
    s->sri.shadingRateImageEnable = VK_TRUE;
    s->sri.viewportCount = count;
    s->sri.pShadingRatePalettes = NULL;
    if (k->shading_rate == 1)
        s->vp.pNext = &s->sri;
    s->conservative.sType = (VkStructureType)1000101001;
    s->conservative.pNext = NULL;
    s->conservative.flags = 0;
    s->conservative.conservativeRasterizationMode = 1;
    s->conservative.extraPrimitiveOverestimationSize = 0.25f * (float)k->conservative_dilate;
    s->provoking.sType = (VkStructureType)1000254001;
    s->provoking.pNext = k->conservative_raster ? &s->conservative : NULL;
    s->provoking.provokingVertexMode = 1;
    s->rs = (VkPipelineRasterizationStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                      .pNext = k->provoking_last ? (const void *)&s->provoking
                                                               : k->conservative_raster ? (const void *)&s->conservative
                                                                                        : NULL,
                                                      .polygonMode = (VkPolygonMode)k->polygon,
                                                      .cullMode = VK_CULL_MODE_NONE,
                                                      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
                                                      .depthClampEnable = k->depth_clamp == 1,
                                                      .lineWidth = 1.0f };
    if (k->depth_clamp == 2) {
        s->depth_clip.sType = (VkStructureType)1000102001;
        s->depth_clip.pNext = s->rs.pNext;
        s->depth_clip.flags = 0;
        s->depth_clip.depthClipEnable = VK_FALSE;
        s->rs.pNext = &s->depth_clip;
    }
    s->sample_mask = k->sample_mask;
    s->ms = (VkPipelineMultisampleStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                     .rasterizationSamples = k->samples ? (VkSampleCountFlagBits)k->samples
                                                                                        : VK_SAMPLE_COUNT_1_BIT,
                                                     .sampleShadingEnable = k->sample_shading != 0,
                                                     .minSampleShading = 1.0f,
                                                     .alphaToCoverageEnable = nvn_a2c_native(k->alpha_to_coverage),
                                                     .pSampleMask = &s->sample_mask };
    if (k->has_locations) {
        s->sl = (VkPipelineSampleLocationsStateCreateInfoEXT){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT,
            .sampleLocationsEnable = VK_TRUE,
            .sampleLocationsInfo = nvn_pipe_locations(k, s->locations),
        };
        s->ms.pNext = &s->sl;
    }
    if (k->raster_samples) {
        s->ms.rasterizationSamples = (VkSampleCountFlagBits)k->raster_samples;
        memset(&s->cm, 0, sizeof s->cm);
        s->cm.sType = (VkStructureType)1000152000; /* VK_STRUCTURE_TYPE_PIPELINE_COVERAGE_MODULATION_STATE_CREATE_INFO_NV */
        s->cm.pNext = s->ms.pNext;
        s->cm.coverageModulationMode = (int)k->coverage_modulation;
        if (k->modulation_count) {
            for (uint32_t i = 0; i < k->modulation_count && i < 16; i++)
                s->cm_table[i] = (float)k->modulation_table[i] / 16.0f;
            s->cm.coverageModulationTableEnable = VK_TRUE;
            s->cm.coverageModulationTableCount = k->modulation_count;
            s->cm.pCoverageModulationTable = s->cm_table;
        }
        s->ms.pNext = &s->cm;
        if (k->coverage_truncate) {
            memset(&s->cr, 0, sizeof s->cr);
            s->cr.sType = (VkStructureType)1000250001; /* VK_STRUCTURE_TYPE_PIPELINE_COVERAGE_REDUCTION_STATE_CREATE_INFO_NV */
            s->cr.pNext = s->ms.pNext;
            s->cr.coverageReductionMode = 1; /* VK_COVERAGE_REDUCTION_MODE_TRUNCATE_NV */
            s->ms.pNext = &s->cr;
        }
    }
    if (k->coverage_to_color) {
        memset(&s->c2c, 0, sizeof s->c2c);
        s->c2c.sType = (VkStructureType)1000149000; /* VK_STRUCTURE_TYPE_PIPELINE_COVERAGE_TO_COLOR_STATE_CREATE_INFO_NV */
        s->c2c.pNext = s->ms.pNext;
        s->c2c.coverageToColorEnable = VK_TRUE;
        s->c2c.coverageToColorLocation = k->coverage_to_color >> 1;
        s->ms.pNext = &s->c2c;
    }
    s->ds = (VkPipelineDepthStencilStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                     .depthBoundsTestEnable = k->depth_bounds != 0,
                                                     .minDepthBounds = 0.0f,
                                                     .maxDepthBounds = 1.0f };
    s->cb = (VkPipelineColorBlendStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                   .attachmentCount = k->ncolor,
                                                   .pAttachments = k->blend };
    dyn_states(s, k->depth_bounds, k->shading_rate == 1);
    s->ri = (VkPipelineRenderingCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                             .colorAttachmentCount = k->ncolor,
                                             .pColorAttachmentFormats = k->color,
                                             .depthAttachmentFormat = k->depth,
                                             .stencilAttachmentFormat = k->stencil };
    if (k->raster_samples) {
        for (uint32_t i = 0; i < k->ncolor && i < MAX_RT; i++)
            s->color_counts[i] = k->samples ? (VkSampleCountFlagBits)k->samples : VK_SAMPLE_COUNT_1_BIT;
        memset(&s->counts, 0, sizeof s->counts);
        s->counts.sType = (VkStructureType)1000044008; /* VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_AMD */
        s->counts.colorAttachmentCount = k->ncolor;
        s->counts.pColorAttachmentSamples = s->color_counts;
        s->counts.depthStencilAttachmentSamples = (VkSampleCountFlagBits)k->raster_samples;
        s->ri.pNext = &s->counts;
    }
    s->ri_view = (VkPipelineRenderingCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    return true;
}

/** @brief The key bytes of each library kind: what the driver compiles in. */
typedef struct vi_key {
    uint32_t topology, primitive_restart, nattr, nbind;
    VkVertexInputAttributeDescription attr[NVN_VERTEX_ATTRIBS];
    nvn_vertex_binding bind[NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS];
} vi_key;

typedef struct stage_key {
    nvn_shader_id m;
    uint32_t nspec;
    VkSpecializationMapEntry map[NVN_MAX_SPECS];
    uint32_t val[NVN_MAX_SPECS];
    uint32_t polygon, depth_clamp, conservative, negative_one_to_one, conservative_dilate, viewport_swizzle, provoking_last, sample_mask;
    uint16_t last_viewport, extra_swizzles[15];
    /** @brief The fragment stage's library holds the depth bounds test (its depth-stencil state). */
    uint32_t depth_bounds;
    /** @brief The pre-raster stage's library has the shading-rate image on (its viewport state). */
    uint32_t shading_rate;
    uint32_t samples, alpha_to_coverage, sample_shading, has_locations, raster_samples,
        coverage_modulation, coverage_to_color, coverage_truncate, modulation_count;
    uint8_t locations[16], modulation_table[16];
} stage_key;

typedef struct fo_key {
    uint32_t ncolor;
    VkFormat color[MAX_RT], depth, stencil;
    VkPipelineColorBlendAttachmentState blend[MAX_RT];
    uint32_t sample_mask, samples, alpha_to_coverage, sample_shading, has_locations, raster_samples,
        coverage_modulation, coverage_to_color, coverage_truncate, modulation_count;
    uint8_t locations[16], modulation_table[16];
} fo_key;

static void vi_of(const nvn_pipe_key *k, vi_key *o)
{
    memset(o, 0, sizeof *o);
    o->topology = k->topology;
    o->primitive_restart = k->primitive_restart;
    o->nattr = k->nattr;
    o->nbind = k->nbind;
    memcpy(o->attr, k->attr, k->nattr * sizeof o->attr[0]);
    memcpy(o->bind, k->bind, k->nbind * sizeof o->bind[0]);
}

static void stage_of(const nvn_pipe_key *k, uint32_t s, stage_key *o)
{
    memset(o, 0, sizeof *o);
    o->m = k->mods[s];
    o->nspec = k->nspec[s];
    o->sample_mask = s == 1 ? k->sample_mask : 0;
    o->depth_bounds = s == 1 ? k->depth_bounds : 0;
    o->shading_rate = s == 0 ? k->shading_rate : 0;
    o->samples = s == 1 ? k->samples : 0;
    o->alpha_to_coverage = s == 1 && !g.dynamic_a2c ? k->alpha_to_coverage : 0;
    o->sample_shading = s == 1 ? k->sample_shading : 0;
    o->has_locations = s == 1 ? k->has_locations : 0;
    o->raster_samples = s == 1 ? k->raster_samples : 0;
    o->coverage_modulation = s == 1 ? k->coverage_modulation : 0;
    o->coverage_to_color = s == 1 ? k->coverage_to_color : 0;
    o->coverage_truncate = s == 1 ? k->coverage_truncate : 0;
    o->modulation_count = s == 1 ? k->modulation_count : 0;
    if (s == 1) {
        memcpy(o->locations, k->locations, sizeof o->locations);
        memcpy(o->modulation_table, k->modulation_table, sizeof o->modulation_table);
    }
    memcpy(o->map, k->spec_map[s], k->nspec[s] * sizeof o->map[0]);
    memcpy(o->val, k->spec[s], k->nspec[s] * sizeof o->val[0]);
    nvn_spec_sort(&o->nspec, o->map, o->val);
    if (s == 0) {
        o->polygon = k->polygon;
        o->depth_clamp = g.dynamic_depth_clamp && k->depth_clamp != 2 ? 0 : k->depth_clamp;
        o->conservative = k->conservative_raster;
        o->negative_one_to_one = k->negative_one_to_one;
        o->conservative_dilate = k->conservative_dilate;
        o->viewport_swizzle = k->viewport_swizzle;
        if (!nvn_pipe_dynamic_count(k)) {
            o->last_viewport = k->last_viewport;
            memcpy(o->extra_swizzles, k->extra_swizzles, sizeof o->extra_swizzles);
        }
        o->provoking_last = k->provoking_last;
    }
}

static void fo_of(const nvn_pipe_key *k, fo_key *o)
{
    memset(o, 0, sizeof *o);
    o->ncolor = k->ncolor;
    memcpy(o->color, k->color, k->ncolor * sizeof o->color[0]);
    o->depth = k->depth;
    o->stencil = k->stencil;
    o->sample_mask = k->sample_mask;
    o->samples = k->samples;
    o->alpha_to_coverage = g.dynamic_a2c ? 0 : k->alpha_to_coverage;
    o->sample_shading = k->sample_shading;
    o->has_locations = k->has_locations;
    o->raster_samples = k->raster_samples;
    o->coverage_modulation = k->coverage_modulation;
    o->coverage_to_color = k->coverage_to_color;
    o->coverage_truncate = k->coverage_truncate;
    o->modulation_count = k->modulation_count;
    memcpy(o->locations, k->locations, sizeof o->locations);
    memcpy(o->modulation_table, k->modulation_table, sizeof o->modulation_table);
    memcpy(o->blend, k->blend, k->ncolor * sizeof o->blend[0]);
}

/** @brief The fragment program whose library the compile check records statistics of (nvn_pipe_stats_for), or NULL. */
static const char *g_stats_fragment;

void nvn_pipe_stats_for(const char *fs_key) { g_stats_fragment = fs_key; }

/**
 * @brief RELIFT_PIPE_KEYS=1 logs the key of every stage library this launch makes, and a late compile's key always, in
 * one line: the module, the specialization constants (id=value), and the state the library bakes in. A warm-up that
 * leaves late compiles shows in the diff of the two sets.
 */
static void stage_key_log(const char *what, const stage_key *sk, bool late)
{
    const char *e = getenv("RELIFT_PIPE_KEYS");
    bool on = e && *e && *e != '0';
    if (!on && !late)
        return;
    char buf[2048];
    int n = snprintf(buf, sizeof buf, "module %llx spec", (unsigned long long)sk->m);
    for (uint32_t i = 0; i < sk->nspec && n < (int)sizeof buf - 24; i++)
        n += snprintf(buf + n, sizeof buf - (size_t)n, " %x=%x", sk->map[i].constantID, sk->val[i]);
    if (on && n > 0 && (size_t)n < sizeof buf) {
        n += snprintf(buf + n, sizeof buf - (size_t)n,
                      " state polygon=%x sample_mask=%x depth_clamp=%x conservative=%x negative_one_to_one=%x"
                      " conservative_dilate=%x viewport_swizzle=%x provoking_last=%x last_viewport=%x depth_bounds=%x"
                      " shading_rate=%x samples=%x alpha_to_coverage=%x sample_shading=%x has_locations=%x"
                      " raster_samples=%x coverage_modulation=%x coverage_to_color=%x coverage_truncate=%x"
                      " modulation_count=%x source=%s",
                      sk->polygon, sk->sample_mask, sk->depth_clamp, sk->conservative, sk->negative_one_to_one,
                      sk->conservative_dilate, sk->viewport_swizzle, sk->provoking_last, sk->last_viewport,
                      sk->depth_bounds, sk->shading_rate, sk->samples, sk->alpha_to_coverage, sk->sample_shading,
                      sk->has_locations, sk->raster_samples, sk->coverage_modulation, sk->coverage_to_color,
                      sk->coverage_truncate, sk->modulation_count, t_quiet || t_release ? "warm" : "live");
        for (uint32_t i = 0; i < 16 && n > 0 && n < (int)sizeof buf - 64; i++) {
            if (i < 15 && sk->extra_swizzles[i])
                n += snprintf(buf + n, sizeof buf - (size_t)n, " swizzle%u=%x", i + 1, sk->extra_swizzles[i]);
            if (sk->locations[i] || sk->modulation_table[i])
                n += snprintf(buf + n, sizeof buf - (size_t)n, " location%u=%x modulation%u=%x", i, sk->locations[i],
                              i, sk->modulation_table[i]);
        }
    }
    rl_log(RL_LOG_INFO, "nvn", "pipe-key %s %s%s hash=%08x", what, late ? "LATE " : "", buf,
           hash_bytes(sk, sizeof *sk));
}

/** @brief The library of kind bits for k (flags is one VkGraphicsPipelineLibraryFlagBitsEXT), made or waited for. */
static VkPipeline library(table *t, const void *key, size_t len, VkGraphicsPipelineLibraryFlagsEXT part, const nvn_pipe_key *k,
                          const char *what)
{
    bool mine;
    entry *e = claim(t, key, len, &mine);
    if (!e)
        return NULL;
    if (!mine || nvn_vk_range_worker())
        return e->p;
    bool stages = part == VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT ||
                  part == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    nvn_pipe_key blank;
    const nvn_pipe_key *use = k;
    if (!stages) {
        blank = *k;
        memset(blank.mods, 0, sizeof blank.mods);
        use = &blank;
    }
    state s;
    if (!fill_state(&s, use)) {
        finish(e, NULL);
        return NULL;
    }
    dyn_states(&s, part == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT && k->depth_bounds,
               part == VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT && k->shading_rate == 1);
    VkGraphicsPipelineLibraryCreateInfoEXT lib = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                   .flags = part };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &lib,
                                        .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR,
                                        .layout = P.layout };
    if (part == VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT) {
        ci.pVertexInputState = &s.vi;
        ci.pInputAssemblyState = &s.ia;
    } else if (part == VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT) {
        lib.pNext = &s.ri_view;
        ci.stageCount = 1;
        ci.pStages = s.stages;
        ci.pViewportState = &s.vp;
        ci.pRasterizationState = &s.rs;
        ci.pDynamicState = &s.dy;
    } else if (part == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT) {
        lib.pNext = &s.ri_view;
        VkPipelineShaderStageCreateInfo *fs = NULL;
        for (uint32_t i = 0; i < s.ns; i++)
            if (s.stages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT)
                fs = &s.stages[i];
        ci.stageCount = fs ? 1 : 0;
        ci.pStages = fs;
        ci.pDepthStencilState = &s.ds;
        ci.pMultisampleState = &s.ms;
        ci.pDynamicState = &s.dy;
    } else {
        lib.pNext = &s.ri;
        ci.pColorBlendState = &s.cb;
        ci.pMultisampleState = &s.ms;
        ci.pDynamicState = &s.dy;
    }
    const char *stat_fs = g_stats_fragment;
    bool stats = g.pipe_exec && stat_fs && part == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    if (stats)
        ci.flags |= PIPELINE_CAPTURE_STATISTICS;
    prog_cache pc;
    VkPipelineCache cache = stages ? prog_open(part == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT ? use->mods[1]
                                                                                                        : use->mods[0],
                                               &pc)
                                   : P.cache;
    VkPipeline p = NULL;
    if (create_graphics(&ci, what, &p, cache) != VK_SUCCESS)
        p = NULL;
    if (stages)
        prog_close(&pc);
    release_modules(&s);
    if (stages)
        stage_key_log(what, (const stage_key *)key, t_late_last);
    if (stats && p)
        nvn_pipe_stats_log(p, NULL, stat_fs);
    if (p && t_release &&
        (part == VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT ||
         part == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT)) {
        pthread_mutex_lock(&P.lock);
        bool release = !e->wanted;
        if (release) {
            e->state = 3;
            pthread_cond_broadcast(&P.cv);
        }
        pthread_mutex_unlock(&P.lock);
        if (release) {
            VK(vkDestroyPipeline)(g.dev, p, NULL);
            t_released = true;
            return NULL;
        }
    }
    finish(e, p);
    return p;
}

/** @brief Form the runtime key. A draw already using it still needs the compiler on a miss. */
static bool runtime_kinds(uint32_t n, const VkSpecializationMapEntry *map, uint32_t *vals, bool include_generic)
{
    bool any = false;
    for (uint32_t i = 0; i < n; i++)
        if (map[i].constantID >= NVN_FETCH_KIND_SPEC && map[i].constantID < NVN_FETCH_KIND_SPEC + 0x100u &&
            (include_generic || vals[i] != NVN_KIND_AT_RUN_TIME)) {
            vals[i] = NVN_KIND_AT_RUN_TIME;
            any = true;
        }
    return any;
}

bool nvn_spec_at_run_time(uint32_t n, const VkSpecializationMapEntry *map, uint32_t *vals)
{
    return runtime_kinds(n, map, vals, false);
}

/** @brief A library or compute pipeline of exact texture kinds the exact-kind worker is to make. */
typedef struct exact_job {
    int what;
    nvn_pipe_key k;
    stage_key sk;
    table *t;
    VkPipelineLayout layout;
} exact_job;

/** @brief A draw that has neither library ready. Owned by its waiting caller. */
typedef struct demand {
    struct demand *next;
    const nvn_pipe_key *key;
    uint32_t stage;
    VkPipeline result;
    char why[sizeof t_why];
    bool done;
} demand;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cv;
    demand *urgent;
    exact_job *q;
    uint32_t n, cap;
    unsigned started;
} X = { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static VkPipeline vertex_library(const nvn_pipe_key *k);
static VkPipeline fragment_library(const nvn_pipe_key *k);
static VkPipeline compute_in(table *t, VkPipelineLayout layout, nvn_shader_id m, uint32_t n,
                             const VkSpecializationMapEntry *map, const uint32_t *vals);

/** @brief The exact-kind worker: makes the queued libraries and compute pipelines, newest first, off the game's threads. */
static void *exact_main(void *arg)
{
    rl_thread_name("relift-exact");
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&X.lock);
        while (!X.n && !X.urgent)
            pthread_cond_wait(&X.cv, &X.lock);
        if (X.urgent) {
            demand *d = X.urgent;
            X.urgent = d->next;
            pthread_mutex_unlock(&X.lock);
            t_why[0] = 0;
            VkPipeline p = d->stage ? fragment_library(d->key) : vertex_library(d->key);
            if (!p)
                memcpy(d->why, t_why, sizeof d->why);
            pthread_mutex_lock(&X.lock);
            d->result = p;
            d->done = true;
            pthread_cond_broadcast(&X.cv);
            pthread_mutex_unlock(&X.lock);
            continue;
        }
        exact_job *j = malloc(sizeof *j);
        if (j)
            *j = X.q[--X.n];
        pthread_mutex_unlock(&X.lock);
        if (!j)
            continue;
        if (j->what == 0)
            vertex_library(&j->k);
        else if (j->what == 1)
            fragment_library(&j->k);
        else
            compute_in(j->t, j->layout, j->sk.m, j->sk.nspec, j->sk.map, j->sk.val);
        free(j);
    }
    return NULL;
}

/** @brief Allow one independent specialization alongside a slow make. The shared compile gate
 * still bounds driver memory. Keep a lone worker usable and retry failed starts. X.lock held. */
static bool exact_start(void)
{
    while (X.started < 2) {
        pthread_t t;
        if (pthread_create(&t, NULL, exact_main, NULL) != 0)
            break;
        pthread_detach(t);
        X.started++;
    }
    return X.started != 0;
}

/** @brief Queues j for the exact-kind worker, starting it the first time. */
static void exact_queue(const exact_job *j)
{
    pthread_mutex_lock(&X.lock);
    if (X.n == X.cap) {
        uint32_t cap = X.cap ? X.cap * 2 : 16;
        exact_job *q = realloc(X.q, cap * sizeof *q);
        if (!q) {
            pthread_mutex_unlock(&X.lock);
            return;
        }
        X.q = q;
        X.cap = cap;
    }
    if (exact_start()) {
        X.q[X.n++] = *j;
        pthread_cond_broadcast(&X.cv);
    }
    pthread_mutex_unlock(&X.lock);
}

static VkPipeline vertex_library(const nvn_pipe_key *k)
{
    nvn_pipe_key v = *k;
    v.mods[1] = 0;
    stage_key sk;
    stage_of(&v, 0, &sk);
    return library(&P.pr, &sk, sizeof sk, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, k,
                   "pre-raster library");
}

static VkPipeline fragment_library(const nvn_pipe_key *k)
{
    nvn_pipe_key f = *k;
    f.mods[0] = 0;
    stage_key sk;
    stage_of(&f, 1, &sk);
    return library(&P.fs, &sk, sizeof sk, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, &f, "fragment library");
}

bool nvn_pipe_warm_registered(const nvn_pipe_key *k, uint32_t stage)
{
    if (!P.gpl)
        return false;
    stage_key sk;
    stage_of(k, stage, &sk);
    uint32_t hash = hash_bytes(&sk, sizeof sk);
    pthread_mutex_lock(&P.lock);
    entry *e = find_locked(stage ? &P.fs : &P.pr, &sk, sizeof sk, hash);
    bool ready = e && e->state == 1;
    /* One reservation per new registration. A duplicate racing a make may
     * cost a slot but cannot exceed the bound or evict an in-use handle. */
    bool keep = !ready && P.registered < 128;
    if (keep)
        P.registered++;
    pthread_mutex_unlock(&P.lock);
    if (ready)
        return true;
    if (keep)
        return nvn_pipe_register_stage(k, stage);
    return stage ? nvn_pipe_cache_fragment(k) : nvn_pipe_warm_vertex(k);
}

bool nvn_pipe_register_stage(const nvn_pipe_key *k, uint32_t stage)
{
    return P.gpl && (stage ? fragment_library(k) : vertex_library(k)) != NULL;
}

bool nvn_pipe_warm_vertex(const nvn_pipe_key *k)
{
    if (!P.gpl)
        return false;
    t_release = true;
    t_released = false;
    bool ok = vertex_library(k) != NULL || t_released;
    t_release = t_released = false;
    return ok;
}

bool nvn_pipe_warm_fragment(const nvn_pipe_key *k)
{
    /* The generic handle, not just the driver's cache entry, is what lets a draw
     * proceed while its texture specialization is being compiled. */
    for (uint32_t i = 0; i < k->nspec[1]; i++) {
        uint32_t id = k->spec_map[1][i].constantID;
        if (P.gpl && id >= NVN_FETCH_KIND_SPEC && id < NVN_FETCH_KIND_SPEC + 0x100u &&
            k->spec[1][i] == NVN_KIND_AT_RUN_TIME) {
            stage_key sk;
            stage_of(k, 1, &sk);
            uint32_t hash = hash_bytes(&sk, sizeof sk);
            pthread_mutex_lock(&P.lock);
            entry *e = find_locked(&P.fs, &sk, sizeof sk, hash);
            bool ready = e && e->state == 1;
            /* Reserve before dropping the lock. Concurrent duplicates may spend two
             * slots but can never grow beyond the cap. No eviction of in-use handles. */
            bool keep = !ready && P.fallbacks < 128;
            if (keep)
                P.fallbacks++;
            pthread_mutex_unlock(&P.lock);
            if (ready)
                return true;
            if (keep)
                return fragment_library(k) != NULL;
            break;
        }
    }
    return nvn_pipe_cache_fragment(k);
}

bool nvn_pipe_cache_fragment(const nvn_pipe_key *k)
{
    if (!P.gpl)
        return false;
    t_release = true;
    t_released = false;
    bool ok = fragment_library(k) != NULL || t_released;
    t_release = t_released = false;
    return ok;
}

/** @brief The monolithic pipeline for k, which a device without libraries makes at the draw. */
static VkPipeline monolithic(const nvn_pipe_key *k)
{
    state s;
    if (!fill_state(&s, k))
        return NULL;
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &s.ri,
                                        .stageCount = s.ns,
                                        .pStages = s.stages,
                                        .pVertexInputState = k->mesh_mode == 1 ? NULL : &s.vi,
                                        .pInputAssemblyState = k->mesh_mode == 1 ? NULL : &s.ia,
                                        .pTessellationState = k->mods[3] ? &s.ts : NULL,
                                        .pViewportState = &s.vp,
                                        .pRasterizationState = &s.rs,
                                        .pMultisampleState = &s.ms,
                                        .pDepthStencilState = &s.ds,
                                        .pColorBlendState = &s.cb,
                                        .pDynamicState = &s.dy,
                                        .layout = k->mesh_mode == 2 ? P.mlayout : P.layout };
    /* VkPipelineFragmentShadingRateStateCreateInfoKHR: keep the 1x1 pipeline rate,
     * then replace it with the attachment rate. No dynamic NV palette state. */
    struct {
        VkStructureType sType;
        const void *pNext;
        VkExtent2D size;
        uint32_t combiners[2];
    } fsr = { (VkStructureType)1000226001, ci.pNext, { 1, 1 }, { 0, 1 } };
    if (k->shading_rate == 2) {
        ci.pNext = &fsr;
        ci.flags |= (VkPipelineCreateFlags)0x00200000; /* RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR */
    }
    if (g.pipe_exec && k->capture_stats)
        ci.flags |= PIPELINE_CAPTURE_STATISTICS;
    prog_cache pc;
    VkPipelineCache cache = prog_open(k->mods[NVN_STAGE_MESH] ? k->mods[NVN_STAGE_MESH] : k->mods[0], &pc);
    VkPipeline p = NULL;
    if (create_graphics(&ci, k->mesh_mode ? "mesh pipeline" : "pipeline", &p, cache) != VK_SUCCESS)
        p = NULL;
    prog_close(&pc);
    release_modules(&s);
    return p;
}

bool nvn_pipe_save_due(uint64_t now, uint64_t saved, uint64_t late_at, bool dirty)
{
    if (!dirty)
        return false;
    return now - saved > SAVE_INTERVAL_NS || (late_at && now - late_at > SAVE_AFTER_LATE_NS);
}

/** @brief The saver thread: writes the keys and the cache once nvn_pipe_save_due says so, off the game's threads. */
static void *saver_main(void *arg)
{
    rl_thread_name("relift-save");
    (void)arg;
    for (;;) {
        rl_sleep_ns(250000000ull);
        groups_close_idle(rl_clock_ns());
        pthread_mutex_lock(&P.lock);
        bool due = nvn_pipe_save_due(rl_clock_ns(), P.saved_ns, P.late_at, P.dirty);
        pthread_mutex_unlock(&P.lock);
        if (due)
            nvn_pipe_save();
    }
    return NULL;
}

static void maybe_save(void)
{
    if (__atomic_load_n(&P.saver, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&P.lock);
    bool start = !P.saver;
    P.saver = true;
    pthread_mutex_unlock(&P.lock);
    if (!start)
        return;
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &attr, saver_main, NULL) != 0)
        rl_log(RL_LOG_WARN, "nvn", "cannot start the pipeline cache saver: pipelines are saved at exit only");
    pthread_attr_destroy(&attr);
    rl_at_process_exit(nvn_pipe_save);
}

/** @brief A key with geometry or tessellation programs, which the pre-raster library (the vertex program alone) leaves out. */
static bool extra_stages(const nvn_pipe_key *k)
{
    return k->mods[2] || k->mods[3] || k->mods[4] || nvn_subpixel_active(k);
}

bool nvn_pipe_stats_on(void)
{
    const char *e = getenv("RELIFT_PIPE_STATS");
    /* off is only "0": a list of program keys may begin with a key that starts with 0 */
    return e && *e && strcmp(e, "0") != 0;
}

bool nvn_pipe_stats_wants(const char *fs_key)
{
    const char *e = getenv("RELIFT_PIPE_STATS");
    if (!nvn_pipe_stats_on() || !fs_key)
        return false;
    if (!strcmp(e, "1"))
        return true;
    for (const char *p = e; *p;) {
        size_t n = strcspn(p, ",");
        if (n && !strncmp(fs_key, p, n))
            return true;
        p += n + (p[n] == ',');
    }
    return false;
}

/** @brief The Vulkan structs of VK_KHR_pipeline_executable_properties, which the generated headers may not carry. */
typedef struct exe_info {
    VkStructureType sType;
    const void *pNext;
    VkPipeline pipeline;
    uint32_t index;
} exe_info;

typedef struct exe_props {
    VkStructureType sType;
    void *pNext;
    uint32_t stages;
    char name[256];
    char description[256];
    uint32_t subgroupSize;
} exe_props;

typedef struct exe_stat {
    VkStructureType sType;
    void *pNext;
    char name[256];
    char description[256];
    uint32_t format;
    uint64_t value;
} exe_stat;

void nvn_pipe_stats_log(VkPipeline p, const char *vs, const char *fs)
{
    if (nvn_vk_range_worker())
        return;
    typedef VkResult (*props_fn)(VkDevice, const void *, uint32_t *, exe_props *);
    typedef VkResult (*stats_fn)(VkDevice, const exe_info *, uint32_t *, exe_stat *);
    static props_fn pf;
    static stats_fn sf;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static VkPipeline seen[8192];
    static uint32_t nseen;
    if (!g.pipe_exec || !p)
        return;
    pthread_mutex_lock(&mu);
    for (uint32_t i = 0; i < nseen; i++)
        if (seen[i] == p) {
            pthread_mutex_unlock(&mu);
            return;
        }
    if (nseen < 8192)
        seen[nseen++] = p;
    if (!pf) {
        PFN_vkVoidFunction a = VK(vkGetDeviceProcAddr)(g.dev, "vkGetPipelineExecutablePropertiesKHR");
        PFN_vkVoidFunction b = VK(vkGetDeviceProcAddr)(g.dev, "vkGetPipelineExecutableStatisticsKHR");
        memcpy(&pf, &a, sizeof pf);
        memcpy(&sf, &b, sizeof sf);
    }
    if (pf && sf) {
        struct {
            VkStructureType sType;
            const void *pNext;
            VkPipeline pipeline;
        } pi = { (VkStructureType)1000269001, NULL, p };
        uint32_t n = 0;
        exe_props ex[8];
        memset(ex, 0, sizeof ex);
        for (int i = 0; i < 8; i++)
            ex[i].sType = (VkStructureType)1000269003;
        if (pf(g.dev, &pi, &n, NULL) == VK_SUCCESS && n && n <= 8 && pf(g.dev, &pi, &n, ex) >= VK_SUCCESS)
            for (uint32_t e = 0; e < n; e++) {
                exe_info ei = { (VkStructureType)1000269002, NULL, p, e };
                uint32_t ns = 0;
                static exe_stat st[64];
                memset(st, 0, sizeof st);
                for (int i = 0; i < 64; i++)
                    st[i].sType = (VkStructureType)1000269004;
                if (sf(g.dev, &ei, &ns, NULL) != VK_SUCCESS || !ns)
                    continue;
                ns = ns > 64 ? 64 : ns;
                if (sf(g.dev, &ei, &ns, st) < VK_SUCCESS)
                    continue;
                char line[4096];
                int o = snprintf(line, sizeof line, "pipestat vs %s fs %s exe '%s' subgroup %u:", vs ? vs : "-",
                                 fs ? fs : "-", ex[e].name, ex[e].subgroupSize);
                for (uint32_t i = 0; i < ns && o < (int)sizeof line - 80; i++)
                    o += snprintf(line + o, sizeof line - (size_t)o, " [%s]=%llu", st[i].name,
                                  (unsigned long long)st[i].value);
                rl_log(RL_LOG_INFO, "nvn", "%s", line);
            }
    }
    pthread_mutex_unlock(&mu);
}

/**
 * @brief The last pipelines nvn_pipe_graphics gave a thread, by key: a draw whose key is one of them, with nothing made
 * or finished since, gets its pipeline without the hashes of the library keys and the table walks (a scene draws
 * hundreds of times a present with a few keys).
 */
#define GFX_MEMO 16u
static _Thread_local struct {
    VkPipeline p;
    uint64_t gen;
    uint32_t len;
    /** @brief The key packed (pack_key): only its first len bytes are read. */
    uint8_t pk[sizeof(nvn_pipe_key)];
} t_gfx_memo[GFX_MEMO];

static VkPipeline graphics_made(const nvn_pipe_key *k);

/**
 * @brief k without what its counts leave unused, into out; returns the length. A key is made from zeros (the draw
 * clears it first) and its arrays are filled only up to their counts, so two keys are equal exactly when their packed
 * forms are, and comparing the packed form reads a few cache lines instead of the whole key's 105.
 */
static uint32_t pack_key(const nvn_pipe_key *k, uint8_t *out)
{
    uint32_t n = 0;
#define PUT(src, bytes)                                                                                                \
    do {                                                                                                               \
        memcpy(out + n, (src), (bytes));                                                                               \
        n += (uint32_t)(bytes);                                                                                        \
    } while (0)
    PUT(k, offsetof(nvn_pipe_key, attr));
    PUT(k->attr, (k->nattr < NVN_VERTEX_ATTRIBS ? k->nattr : NVN_VERTEX_ATTRIBS) * sizeof k->attr[0]);
    uint32_t nb = k->nbind < NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS ? k->nbind : NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS;
    PUT(k->bind, nb * sizeof k->bind[0]);
    PUT(&k->nint, sizeof k->nint);
    PUT(k->ints, (k->nint < NVN_VERTEX_ATTRIBS ? k->nint : NVN_VERTEX_ATTRIBS) * sizeof k->ints[0]);
    PUT(&k->ncolor, offsetof(nvn_pipe_key, spec_map) - offsetof(nvn_pipe_key, ncolor));
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        uint32_t c = k->nspec[s] < NVN_MAX_SPECS ? k->nspec[s] : NVN_MAX_SPECS;
        PUT(k->spec_map[s], c * sizeof k->spec_map[s][0]);
        PUT(k->spec[s], c * sizeof k->spec[s][0]);
    }
    PUT(&k->last_viewport, sizeof k->last_viewport + sizeof k->extra_swizzles);
#undef PUT
    return n;
}

/** @brief RELIFT_NVN_PACKED_KEY=1: the pipeline memo compares packed keys (pack_key); =check also compares whole keys and logs a difference. */
static int packed_key_mode(void)
{
    static int mode = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_PACKED_KEY", &mode, &is_ab);
}

/** @brief For RELIFT_NVN_PACKED_KEY=check: the whole key each memo entry was made from. */
static _Thread_local nvn_pipe_key *t_gfx_full;

VkPipeline nvn_pipe_graphics(const nvn_pipe_key *k)
{
    /* Keep the recorded draw's run-time variants resident, including the links. A new texture kind can
     * affect either stage independently. The driver cache alone is not a ready library for draw_variant. */
    if (t_quiet && P.gpl && !k->mesh_mode && !extra_stages(k) && !k->capture_stats && k->shading_rate != 2) {
        nvn_pipe_key rt = *k;
        bool vertex = nvn_spec_at_run_time(rt.nspec[0], rt.spec_map[0], rt.spec[0]);
        if (vertex && !graphics_made(&rt))
            return NULL;
        if (nvn_spec_at_run_time(rt.nspec[1], rt.spec_map[1], rt.spec[1])) {
            if (!graphics_made(&rt))
                return NULL;
            if (vertex) {
                memcpy(rt.spec[0], k->spec[0], sizeof rt.spec[0]);
                if (!graphics_made(&rt))
                    return NULL;
            }
        }
    }
    uint64_t gen = atomic_load_explicit(&g_gen, memory_order_acquire);
    uintptr_t m = (uintptr_t)k->mods[0] * 31u + (uintptr_t)k->mods[1];
    uint32_t i = (uint32_t)((m >> 4) ^ (m >> 9)) % GFX_MEMO;
    int mode = packed_key_mode();
    if (!mode) {
        static _Thread_local struct {
            nvn_pipe_key k;
            VkPipeline p;
            uint64_t gen;
        } *whole;
        if (!whole && !(whole = calloc(GFX_MEMO, sizeof *whole)))
            return graphics_made(k);
        if (whole[i].p && whole[i].gen == gen && !memcmp(&whole[i].k, k, sizeof *k))
            return whole[i].p;
        VkPipeline p = graphics_made(k);
        if (p && !k->capture_stats && atomic_load_explicit(&g_gen, memory_order_acquire) == gen) {
            whole[i].k = *k;
            whole[i].p = p;
            whole[i].gen = gen;
        }
        return p;
    }
    uint8_t pk[sizeof(nvn_pipe_key)];
    uint32_t len = pack_key(k, pk);
    if (mode == 2 && !t_gfx_full)
        t_gfx_full = calloc(GFX_MEMO, sizeof *t_gfx_full);
    if (t_gfx_memo[i].p && t_gfx_memo[i].gen == gen && t_gfx_memo[i].len == len && !memcmp(t_gfx_memo[i].pk, pk, len)) {
        if (mode == 2 && t_gfx_full && memcmp(&t_gfx_full[i], k, sizeof *k))
            NVN_OWNER_LOG(RL_LOG_WARN, "nvn", "packed pipeline key equal but whole key differs (memo %u)", i);
        return t_gfx_memo[i].p;
    }
    VkPipeline p = graphics_made(k);
    if (p && !k->capture_stats && atomic_load_explicit(&g_gen, memory_order_acquire) == gen) {
        memcpy(t_gfx_memo[i].pk, pk, len);
        t_gfx_memo[i].len = len;
        t_gfx_memo[i].p = p;
        t_gfx_memo[i].gen = gen;
        if (mode == 2 && t_gfx_full)
            t_gfx_full[i] = *k;
    }
    return p;
}

uint32_t nvn_pipe_pack(const nvn_pipe_key *k, uint8_t *out) { return pack_key(k, out); }

void nvn_pipe_unpack(const uint8_t *pk, nvn_pipe_key *k)
{
    memset(k, 0, sizeof *k);
    uint32_t n = 0;
#define GET(dst, bytes)                                                                                                \
    do {                                                                                                               \
        memcpy((dst), pk + n, (bytes));                                                                                \
        n += (uint32_t)(bytes);                                                                                        \
    } while (0)
    GET(k, offsetof(nvn_pipe_key, attr));
    GET(k->attr, (k->nattr < NVN_VERTEX_ATTRIBS ? k->nattr : NVN_VERTEX_ATTRIBS) * sizeof k->attr[0]);
    uint32_t nb = k->nbind < NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS ? k->nbind : NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS;
    GET(k->bind, nb * sizeof k->bind[0]);
    GET(&k->nint, sizeof k->nint);
    GET(k->ints, (k->nint < NVN_VERTEX_ATTRIBS ? k->nint : NVN_VERTEX_ATTRIBS) * sizeof k->ints[0]);
    GET(&k->ncolor, offsetof(nvn_pipe_key, spec_map) - offsetof(nvn_pipe_key, ncolor));
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        uint32_t c = k->nspec[s] < NVN_MAX_SPECS ? k->nspec[s] : NVN_MAX_SPECS;
        GET(k->spec_map[s], c * sizeof k->spec_map[s][0]);
        GET(k->spec[s], c * sizeof k->spec[s][0]);
    }
#undef GET
}

VkPipeline nvn_pipe_graphics_packed(const uint8_t *pk, uint32_t len, const char *const keys[5])
{
    uint64_t gen = atomic_load_explicit(&g_gen, memory_order_acquire);
    nvn_shader_id mods[2];
    memcpy(mods, pk + offsetof(nvn_pipe_key, mods), sizeof mods);
    uintptr_t m = (uintptr_t)mods[0] * 31u + (uintptr_t)mods[1];
    uint32_t i = (uint32_t)((m >> 4) ^ (m >> 9)) % GFX_MEMO;
    static _Thread_local nvn_pipe_key *k;
    if (!k && !(k = malloc(sizeof *k)))
        return NULL;
    if (t_gfx_memo[i].p && t_gfx_memo[i].gen == gen && t_gfx_memo[i].len == len && !memcmp(t_gfx_memo[i].pk, pk, len)) {
        /* nvn_pipe_record_graphics returns at once for a repeated draw, unless the key has stages
         * the libraries do not cover: only then does it need the whole key */
        if (P.gpl) {
            nvn_pipe_key head;
            memcpy(&head, pk, offsetof(nvn_pipe_key, attr));
            if (!head.mods[2] && !head.mods[3] && !head.mods[4]) {
                t_record_draw = false;
                return t_gfx_memo[i].p;
            }
        }
        nvn_pipe_unpack(pk, k);
        nvn_pipe_record_graphics(keys, k);
        return t_gfx_memo[i].p;
    }
    nvn_pipe_unpack(pk, k);
    VkPipeline p = graphics_made(k);
    if (p && !k->capture_stats && atomic_load_explicit(&g_gen, memory_order_acquire) == gen) {
        memcpy(t_gfx_memo[i].pk, pk, len);
        t_gfx_memo[i].len = len;
        t_gfx_memo[i].p = p;
        t_gfx_memo[i].gen = gen;
    }
    if (p)
        nvn_pipe_record_graphics(keys, k);
    return p;
}

/**
 * @brief Select the one library a draw needs. Never race a cold generic build on
 * replay against the same shader's exact specialization. A resident generic
 * library covers a missing exact one immediately. If neither is ready, join a
 * pending make or reuse a warmed key before starting a cold exact make.
 */
static VkPipeline draw_variant(const nvn_pipe_key *k, uint32_t stage, const stage_key *sk, nvn_pipe_key *rt,
                               const char **path)
{
    table *t = stage ? &P.fs : &P.pr;
    stage_key generic;
    rt->mods[1 - stage] = 0;
    stage_of(rt, stage, &generic);
    uint32_t eh = hash_bytes(sk, sizeof *sk), gh = hash_bytes(&generic, sizeof generic);
    pthread_mutex_lock(&P.lock);
    entry *exact = find_locked(t, sk, sizeof *sk, eh);
    entry *fallback = find_locked(t, &generic, sizeof generic, gh);
    VkPipeline ready = exact && exact->p ? exact->p : fallback ? fallback->p : NULL;
    if (nvn_vk_range_worker()) {
        pthread_mutex_unlock(&P.lock);
        if (!ready)
            NVN_OWNER("a shader variant to make");
        return ready;
    }
    bool specialize = ready && !exact;
    bool use_generic = fallback && fallback->state != 2 && (!exact || exact->state == 2);
    entry *chosen = use_generic ? fallback : exact;
    *path = ready ? (exact && exact->p ? "ready" : "generic") : (use_generic ? "warm" : "demand");
    if (!ready && chosen && chosen->state == 0)
        chosen->wanted = true;
    pthread_mutex_unlock(&P.lock);
    if (ready) {
        if (specialize) {
            exact_job j = { .what = (int)stage, .k = *k };
            exact_queue(&j);
        }
        return ready;
    }

    /* No shader can draw yet. Give demand priority over speculative jobs and
     * release a warm-up gate slot before waiting for the compiler. */
    demand d = { .key = use_generic ? rt : k, .stage = stage };
    uint32_t held = nvn_gate_pause();
    pthread_mutex_lock(&X.lock);
    if (exact_start()) {
        d.next = X.urgent;
        X.urgent = &d;
        pthread_cond_broadcast(&X.cv);
        while (!d.done)
            pthread_cond_wait(&X.cv, &X.lock);
    }
    pthread_mutex_unlock(&X.lock);
    nvn_gate_resume(held);
    if (!d.done) /* Resource exhaustion: no compiler exists to wait for. */
        return stage ? fragment_library(k) : vertex_library(k);
    if (!d.result)
        snprintf(t_why, sizeof t_why, "%s", d.why[0] ? d.why : "the compiler could not make the shader library");
    return d.result;
}

static VkPipeline graphics_made(const nvn_pipe_key *k)
{
    if (!nvn_vk_range_worker())
        maybe_save();
    if (!P.gpl || k->mesh_mode || extra_stages(k) || k->capture_stats || k->shading_rate == 2) {
        bool mine;
        entry *e = claim(&P.full, k, sizeof *k, &mine);
        if (!e || !mine || nvn_vk_range_worker())
            return e ? e->p : NULL;
        VkPipeline p = monolithic(k);
        finish(e, p);
        return p;
    }
    VkPipeline libs[4];
    vi_key vk;
    vi_of(k, &vk);
    fo_key fk;
    fo_of(k, &fk);
    libs[0] = library(&P.vi, &vk, sizeof vk, VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT, k,
                      "vertex input library");
    for (uint32_t s = 0; s < 2; s++) {
        nvn_pipe_key part = *k;
        part.mods[1 - s] = 0;
        stage_key sk;
        stage_of(&part, s, &sk);
        VkPipeline have = peek(s ? &P.fs : &P.pr, &sk, sizeof sk, t_quiet ? NULL : &t_record_draw);
        if (have) {
            libs[1 + s] = have;
            continue;
        }
        uint64_t start = rl_clock_ns();
        const char *path = "direct";
        nvn_pipe_key rt = *k;
        if (!t_quiet && runtime_kinds(rt.nspec[s], rt.spec_map[s], rt.spec[s], true))
            libs[1 + s] = draw_variant(k, s, &sk, &rt, &path);
        else
            libs[1 + s] = s ? fragment_library(k) : vertex_library(k);
        if (!nvn_vk_range_worker() && !t_quiet)
            nvn_vk_tline_variant(start, s, sk.m, hash_bytes(&sk, sizeof sk), path, k->alpha_to_coverage);
    }
    libs[3] = library(&P.fo, &fk, sizeof fk, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT, k,
                      "fragment output library");
    if (!libs[0] || !libs[1] || !libs[2] || !libs[3])
        return NULL;
    bool mine;
    entry *e = claim(&P.full, libs, sizeof libs, &mine);
    if (!e || !mine || nvn_vk_range_worker())
        return e ? e->p : NULL;
    VkPipelineLibraryCreateInfoKHR li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR,
                                          .libraryCount = 4,
                                          .pLibraries = libs };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &li,
                                        .layout = P.layout };
    VkPipeline p = NULL;
    if (create_graphics(&ci, "linked pipeline", &p, P.cache) != VK_SUCCESS)
        p = NULL;
    finish(e, p);
    return p;
}

/** @brief The compute pipeline of m with n specialization constants in layout, kept in t. */
static VkPipeline compute_in(table *t, VkPipelineLayout layout, nvn_shader_id m, uint32_t n,
                             const VkSpecializationMapEntry *map, const uint32_t *vals)
{
    if (g.subgroup_rejected & VK_SHADER_STAGE_COMPUTE_BIT) {
        NVN_OWNER_LOG(RL_LOG_ERROR, "nvn", "required compute subgroup %u exceeds the invocation budget",
                      g.subgroup.width);
        return NULL;
    }
    if (!nvn_vk_range_worker())
        maybe_save();
    stage_key sk;
    memset(&sk, 0, sizeof sk);
    sk.m = m;
    sk.nspec = n;
    memcpy(sk.map, map, n * sizeof sk.map[0]);
    memcpy(sk.val, vals, n * sizeof sk.val[0]);
    bool mine;
    entry *e = claim(t, &sk, sizeof sk, &mine);
    if (!e || !mine || nvn_vk_range_worker())
        return e ? e->p : NULL;
    VkShaderModule handle = nvn_module_acquire(m);
    if (!handle) {
        finish(e, NULL);
        return NULL;
    }
    VkSpecializationInfo si = { n, map, 4u * n, vals };
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = nvn_pipe_stage(g.subgroup, VK_SHADER_STAGE_COMPUTE_BIT, handle, &si),
                                       .layout = layout };
    /* RELIFT_PIPE_STATS: the driver's statistics of compute pipelines too (logged at their first dispatch) */
    bool cstats = g.pipe_exec;
    bool probe = P.warmed && P.cache_ctl && !cstats;
    uint64_t t0 = rl_clock_ns();
    if (cstats)
        ci.flags |= PIPELINE_CAPTURE_STATISTICS;
    if (probe)
        ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    else
        screen_queue();
    VkPipeline p = NULL;
    prog_cache pc;
    VkPipelineCache cache = prog_open(m, &pc);
    if (!probe)
        nvn_gate_enter();
    VkResult vr = VK(vkCreateComputePipelines)(g.dev, cache, 1, &ci, NULL, &p);
    if (!probe)
        nvn_gate_leave();
    bool compiled = false;
    if (vr == VK_PIPELINE_COMPILE_REQUIRED) {
        ci.flags = 0;
        screen_queue();
        nvn_gate_enter();
        t0 = rl_clock_ns();
        vr = VK(vkCreateComputePipelines)(g.dev, cache, 1, &ci, NULL, &p);
        nvn_gate_leave();
        compiled = true;
    }
    prog_close(&pc);
    nvn_module_release(m);
    bool late = compiled && !t_quiet;
    uint64_t dt = rl_clock_ns() - t0;
    t_last_result = vr;
    if (compiled || !probe)
        screen_done(vr != VK_SUCCESS);
    pthread_mutex_lock(&P.lock);
    if (compiled || !probe) {
        P.made++;
        P.made_ns += dt;
        P.dirty = true;
    }
    if (late) {
        P.late++;
        P.late_ns += dt;
        P.late_at = rl_clock_ns();
    }
    pthread_mutex_unlock(&P.lock);
    if (late || rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "%scompute pipeline created in %.1f ms", late ? "late compile: " : "", dt / 1e6);
    stage_key_log("compute pipeline", &sk, late);
    if (vr != VK_SUCCESS) {
        note_why("compute pipeline", vr);
        p = NULL;
    }
    finish(e, p);
    return p;
}

/**
 * @brief The compute pipeline of m in t: the exact one when it is made; while it is not (after warm-up), the one that
 * reads its texture kinds at run time, with the exact one queued for the exact-kind worker.
 */
static VkPipeline compute_exact_or_run_time(table *t, VkPipelineLayout layout, nvn_shader_id m, uint32_t n,
                                            const VkSpecializationMapEntry *map, const uint32_t *vals)
{
    stage_key sk;
    memset(&sk, 0, sizeof sk);
    sk.m = m;
    sk.nspec = n;
    memcpy(sk.map, map, n * sizeof sk.map[0]);
    memcpy(sk.val, vals, n * sizeof sk.val[0]);
    VkPipeline have = peek(t, &sk, sizeof sk, NULL);
    if (have)
        return have;
    uint32_t rt[NVN_MAX_SPECS];
    memcpy(rt, vals, n * sizeof rt[0]);
    if (!nvn_spec_at_run_time(n, map, rt))
        return compute_in(t, layout, m, n, map, vals);
    /* A recorded workgroup and shared size need their own fallback. The program default may have
     * different values, and a dispatch cannot pause to compile this partner on the replay thread. */
    if (t_quiet && !compute_in(t, layout, m, n, map, rt))
        return NULL;
    if (t_quiet || !P.warmed)
        return compute_in(t, layout, m, n, map, vals);
    exact_job j = { .what = 2, .sk = sk, .t = t, .layout = layout };
    exact_queue(&j);
    return compute_in(t, layout, m, n, map, rt);
}

VkPipeline nvn_pipe_compute(nvn_shader_id m, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals)
{
    return compute_exact_or_run_time(&P.comp, P.clayout, m, n, map, vals);
}

VkPipeline nvn_pipe_mesh_compute(nvn_shader_id m, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals)
{
    return compute_in(&P.mcomp, P.mlayout, m, n, map, vals);
}

VkPipeline nvn_pipe_gs_compute(nvn_shader_id m, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals)
{
    return compute_in(&P.gcomp, P.layout, m, n, map, vals);
}

static bool record_known(table *t, const nvn_pipe_rec *rec)
{
    pthread_mutex_lock(&P.lock);
    entry *e = find_locked(t, rec, sizeof *rec, hash_bytes(rec, sizeof *rec));
    pthread_mutex_unlock(&P.lock);
    if (!e)
        NVN_OWNER("a pipeline record to make");
    return false;
}

/** @brief Adds rec to the records of this launch unless one with the same bytes is there; true when it was new. */
static bool record(const nvn_pipe_rec *rec)
{
    /* A record seen stays seen for the launch, and a scene repeats a few hundred of them per present: the thread's last
     * ones are compared by bytes before the table is asked. */
    static _Thread_local nvn_pipe_rec recent[32];
    static _Thread_local uint32_t next;
    for (uint32_t i = 0; i < 32; i++)
        if (!memcmp(&recent[i], rec, sizeof *rec))
            return false;
    if (nvn_vk_range_worker())
        return record_known(&P.seen, rec);
    bool mine;
    entry *e = claim(&P.seen, rec, sizeof *rec, &mine);
    if (e)
        recent[next++ % 32] = *rec;
    if (!e || !mine)
        return false;
    finish(e, NULL);
    pthread_mutex_lock(&P.lock);
    if (P.nfresh == P.capfresh) {
        uint32_t cap = P.capfresh ? P.capfresh * 2 : 256;
        nvn_pipe_rec *r = realloc(P.fresh, cap * sizeof *r);
        if (!r) {
            pthread_mutex_unlock(&P.lock);
            return false;
        }
        P.fresh = r;
        P.capfresh = cap;
    }
    P.fresh[P.nfresh++] = *rec;
    P.dirty = true;
    pthread_mutex_unlock(&P.lock);
    return true;
}

bool nvn_pipe_record_program(const char *key, uint32_t stage, const uint32_t wg[3])
{
    if (stage != NVN_STAGE_COMPUTE && !P.gpl)
        return false;
    nvn_pipe_rec rec;
    memset(&rec, 0, sizeof rec);
    rec.kind = NVN_REC_PROGRAM;
    memcpy(rec.keys[5], key, 65);
    rec.k.topology = stage;
    memcpy(rec.k.spec[0], wg, 3 * sizeof wg[0]);
    return record(&rec);
}

void nvn_pipe_record_graphics(const char *const keys[5], const nvn_pipe_key *k)
{
    /* Record a whole draw on first use of either stage, including a cache hit on a worker's variant. */
    bool first = t_record_draw;
    t_record_draw = false;
    if (P.gpl && !extra_stages(k) && !first)
        return;
    nvn_pipe_rec rec;
    memset(&rec, 0, sizeof rec);
    rec.kind = NVN_REC_GRAPHICS;
    for (uint32_t i = 0; i < 5; i++)
        if (keys[i])
            memcpy(rec.keys[i], keys[i], 65);
    rec.k = *k;
    memset(rec.k.mods, 0, sizeof rec.k.mods);
    record(&rec);
}

void nvn_pipe_record_compute(const char *key, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals)
{
    /* RELIFT_NVN_TRIM: the thread's compute records already made, by their program key and constants: a record is
     * the same bytes when these are (the rest of it is zeros), and record() adds a record once per launch. */
    static _Thread_local struct {
        char key[65];
        uint32_t n;
        VkSpecializationMapEntry map[NVN_MAX_SPECS];
        uint32_t vals[NVN_MAX_SPECS];
    } done[128];
    uint32_t slot = 0;
    bool trim = nvn_trim_mode() == 1 && n <= NVN_MAX_SPECS;
    if (trim) {
        uint64_t h = 0xcbf29ce484222325ull;
        for (const char *c = key; *c; c++)
            h = (h ^ (uint8_t)*c) * 0x100000001b3ull;
        for (uint32_t i = 0; i < n; i++)
            h = (h ^ vals[i] ^ ((uint64_t)map[i].constantID << 32)) * 0x100000001b3ull;
        slot = (uint32_t)(h % 128);
        if (done[slot].n == n && !strncmp(done[slot].key, key, 65) && !memcmp(done[slot].map, map, n * sizeof *map) &&
            !memcmp(done[slot].vals, vals, n * sizeof *vals))
            return;
    }
    nvn_pipe_rec rec;
    memset(&rec, 0, sizeof rec);
    rec.kind = NVN_REC_COMPUTE;
    memcpy(rec.keys[5], key, 65);
    rec.k.nspec[0] = n;
    memcpy(rec.k.spec_map[0], map, n * sizeof map[0]);
    memcpy(rec.k.spec[0], vals, n * sizeof vals[0]);
    record(&rec);
    if (trim) {
        memcpy(done[slot].key, rec.keys[5], 65);
        done[slot].n = n;
        memcpy(done[slot].map, map, n * sizeof *map);
        memcpy(done[slot].vals, vals, n * sizeof *vals);
    }
}

uint32_t nvn_pipe_recorded(void) { return P.nold; }

const nvn_pipe_rec *nvn_pipe_recorded_at(uint32_t i) { return i < P.nold ? &P.old[i] : NULL; }

void nvn_pipe_warmed(void)
{
    P.warmed = true;
    groups_close();
    nvn_module_release_idle();
    atomic_fetch_add_explicit(&g_gen, 1, memory_order_release);
    nvn_pipe_save();
}

void nvn_pipe_set_warmed(bool warmed)
{
    P.warmed = warmed;
    atomic_fetch_add_explicit(&g_gen, 1, memory_order_release);
}

void nvn_pipe_stats(uint64_t *made, uint64_t *made_ns, uint64_t *late, uint64_t *late_ns)
{
    pthread_mutex_lock(&P.lock);
    *made = P.made;
    *made_ns = P.made_ns;
    *late = P.late;
    *late_ns = P.late_ns;
    pthread_mutex_unlock(&P.lock);
}

void nvn_pipe_held(uint32_t *libraries, uint32_t *graphics, uint32_t *compute)
{
    pthread_mutex_lock(&P.lock);
    uint32_t held = P.vi.n + P.fo.n;
    const table *stage_libs[2] = { &P.pr, &P.fs };
    for (int i = 0; i < 2; i++)
        for (uint32_t j = 0; j < stage_libs[i]->cap; j++)
            held += stage_libs[i]->slot[j] && stage_libs[i]->slot[j]->p;
    *libraries = held;
    *graphics = P.full.n;
    *compute = P.comp.n + P.mcomp.n + P.gcomp.n;
    pthread_mutex_unlock(&P.lock);
}

static void le32w(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/**
 * @brief Each host driver's cache in a folder of its own, named by its pipelineCacheUUID (the key Vulkan gives for
 * cache data a driver can read), so a switch to another driver package and back finds the first one's cache whole.
 * The folders of the newest CACHE_KEEP drivers used are kept (cache_prune).
 */
#define CACHE_KEEP 3u

/** @brief A pipelineCacheUUID set by nvn_pipe_cache_uuid_for_test, used in place of the driver's when set. */
static uint8_t g_test_uuid[16];
static bool g_test_uuid_on;

void nvn_pipe_cache_uuid_for_test(const uint8_t *uuid)
{
    g_test_uuid_on = uuid != NULL;
    if (uuid)
        memcpy(g_test_uuid, uuid, 16);
}

/** @brief The folder that holds every driver's cache folder. */
static bool cache_root(char *dir, size_t n)
{
    const char *env = getenv("RELIFT_PIPELINE_CACHE");
    if (env && *env) {
        return snprintf(dir, n, "%s", env) < (int)n;
    }
    if (rl_settings_app() && rl_settings_user_dir(dir, n, rl_settings_app())) {
        size_t l = strlen(dir);
        return snprintf(dir + l, n - l, "/pipeline-cache") < (int)(n - l);
    }
    const char *shaders = nvn_shader_dir();
    return shaders && snprintf(dir, n, "%s", shaders) < (int)n;
}

/** @brief The host driver's pipelineCacheUUID as 32 hex digits. */
static void cache_uuid_hex(char hex[33])
{
    uint8_t u[16];
    if (g_test_uuid_on) {
        memcpy(u, g_test_uuid, 16);
    } else {
        VkPhysicalDeviceProperties dp;
        VK(vkGetPhysicalDeviceProperties)(g.phys, &dp);
        memcpy(u, dp.pipelineCacheUUID, 16);
    }
    for (int i = 0; i < 16; i++)
        snprintf(hex + 2 * i, 3, "%02x", u[i]);
}

/** @brief The cache file's path, in the driver's folder (see CACHE_KEEP) under cache_root. */
static bool cache_path(char *out, size_t n)
{
    char dir[1024], hex[33];
    if (!cache_root(dir, sizeof dir))
        return false;
    cache_uuid_hex(hex);
    size_t l = strlen(dir);
    snprintf(dir + l, sizeof dir - l, "/%s", hex);
    nvn_mkdirs(dir);
    return snprintf(out, n, "%s/pipeline-cache.bin", dir) < (int)n;
}

static bool legacy_path(char *path, size_t n, const char *name)
{
    const char *env = getenv("RELIFT_PIPELINE_CACHE");
    const char *root = nvn_shader_legacy_dir();
    if ((env && *env) || rl_settings_app() || !root)
        return false;
    char hex[33];
    cache_uuid_hex(hex);
    return snprintf(path, n, "%s/%s/%s", root, hex, name) < (int)n;
}

#define PROG_MAGIC "RLPLP002"
/** @brief A group file's header: magic, the device and driver part of the identity, the data's SHA-256 and size. */
#define PROG_IDENTITY 48u
#define PROG_HEAD (8u + PROG_IDENTITY + 64u + 8u)
/** @brief Program groups: by the first byte of the program key. */
#define PROG_GROUPS 256u

/** @brief One group's driver cache while it is open, guarded by its lock. */
static struct {
    pthread_mutex_t lock;
    VkPipelineCache cache;
    /** @brief The data size at the last read or write of its file. */
    size_t saved;
    /** @brief Makes using the cache now: it is closed only when none is. */
    uint32_t users;
    /** @brief When the last make in it ended (rl_clock_ns). */
    uint64_t last_ns;
    /** @brief A cache group_close took out and is writing; a make in that time takes it back. */
    VkPipelineCache closing;
    /** @brief Small serialized caches survive a close, unlike the much larger driver objects. */
    void *blob;
    size_t bytes;
    /** @brief Keeps two writers of the group's file apart; makes never take it. */
    pthread_mutex_t wlock;
} g_group[PROG_GROUPS];

/** @brief How long a group's cache stays open after its last make once the warm-up is over (groups_close_idle). */
#define GROUP_IDLE_NS (5ull * 1000000000ull)
static pthread_once_t g_group_once = PTHREAD_ONCE_INIT;

static void group_locks_init(void)
{
    for (uint32_t i = 0; i < PROG_GROUPS; i++) {
        pthread_mutex_init(&g_group[i].lock, NULL);
        pthread_mutex_init(&g_group[i].wlock, NULL);
    }
}

/** @brief The file of group i: programs/<two digits>.bin in the driver's folder; makes the folder. */
static bool group_path(uint32_t i, char *out, size_t n)
{
    char dir[1100], hex[33];
    if (!cache_root(dir, sizeof dir))
        return false;
    cache_uuid_hex(hex);
    size_t l = strlen(dir);
    snprintf(dir + l, sizeof dir - l, "/%s/programs", hex);
    nvn_mkdirs(dir);
    return snprintf(out, n, "%s/%02x.bin", dir, i) < (int)n;
}

static void (*g_group_hook)(int event, uint32_t group, VkPipelineCache c);

/** @brief The data of group i's file when it was made for this device and driver, else NULL. */
static void *group_read(uint32_t i, size_t *len)
{
    *len = 0;
    char path[1200];
    FILE *f = group_path(i, path, sizeof path) ? fopen(path, "rb") : NULL;
    if (!f) {
        char name[32];
        snprintf(name, sizeof name, "programs/%02x.bin", i);
        if (legacy_path(path, sizeof path, name))
            f = fopen(path, "rb");
    }
    if (!f)
        return NULL;
    if (g_group_hook)
        g_group_hook(NVN_PIPE_GROUP_READ, i, NULL);
    uint8_t head[PROG_HEAD];
    uint64_t n = 0;
    bool ok = fread(head, 1, PROG_HEAD, f) == PROG_HEAD && !memcmp(head, PROG_MAGIC, 8) &&
              !memcmp(head + 8, P.identity, PROG_IDENTITY);
    for (int k = 0; ok && k < 8; k++)
        n |= (uint64_t)head[8 + PROG_IDENTITY + 64 + k] << (8 * k);
    ok = ok && n && n < (8ull << 30);
    void *buf = ok ? malloc((size_t)n) : NULL;
    if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) {
        char sha[65];
        rl_data_sha256(buf, (size_t)n, sha);
        if (!memcmp(sha, head + 8 + PROG_IDENTITY, 64)) {
            fclose(f);
            *len = (size_t)n;
            return buf;
        }
    }
    free(buf);
    fclose(f);
    return NULL;
}

/** @brief Keep at most 16 MiB across the 256 groups. Caller holds the group lock. */
static void group_remember(uint32_t i, const void *data, size_t len)
{
    free(g_group[i].blob);
    g_group[i].blob = NULL;
    g_group[i].bytes = 0;
    if (len && len <= 65536 && (g_group[i].blob = malloc(len))) {
        memcpy(g_group[i].blob, data, len);
        g_group[i].bytes = len;
    }
}

typedef struct group_load {
    uint32_t index;
    size_t len;
    void *data;
} group_load;

/** @brief Late, cold opens use a worker. The caller holds the group lock until the worker joins. */
static void *group_loader(void *arg)
{
    group_load *load = arg;
    rl_thread_name("relift-pipe-io");
    load->data = group_read(load->index, &load->len);
    return NULL;
}

void nvn_pipe_group_hook_for_test(void (*hook)(int event, uint32_t group, VkPipelineCache c)) { g_group_hook = hook; }

/**
 * @brief Writes group i's file from cache c when c grew since the last read or write of the file. Called with the
 * group's write lock, which keeps two writers of one file apart, and without its lock (a make never waits on a write).
 */
static void group_write_locked(uint32_t i, VkPipelineCache c)
{
    if (g_group_hook)
        g_group_hook(NVN_PIPE_GROUP_WRITE, i, c);
    size_t n = 0;
    uint8_t *buf = NULL;
    char path[1200];
    if (VK(vkGetPipelineCacheData)(g.dev, c, &n, NULL) == VK_SUCCESS && n && n != g_group[i].saved &&
        (buf = malloc(PROG_HEAD + n)) && VK(vkGetPipelineCacheData)(g.dev, c, &n, buf + PROG_HEAD) == VK_SUCCESS &&
        group_path(i, path, sizeof path)) {
        memset(buf, 0, PROG_HEAD);
        memcpy(buf, PROG_MAGIC, 8);
        memcpy(buf + 8, P.identity, PROG_IDENTITY);
        char sha[65];
        rl_data_sha256(buf + PROG_HEAD, n, sha);
        memcpy(buf + 8 + PROG_IDENTITY, sha, 64);
        for (int k = 0; k < 8; k++)
            buf[8 + PROG_IDENTITY + 64 + k] = (uint8_t)((uint64_t)n >> (8 * k));
        rl_file_save save;
        FILE *f = rl_file_save_begin(&save, path, NULL);
        bool ok = f && fwrite(buf, 1, PROG_HEAD + n, f) == PROG_HEAD + n;
        if (rl_file_save_complete(rl_file_save_end(&save, ok))) {
            pthread_mutex_lock(&g_group[i].lock);
            g_group[i].saved = n;
            group_remember(i, buf + PROG_HEAD, n);
            pthread_mutex_unlock(&g_group[i].lock);
        } else
            rl_log(RL_LOG_ERROR, "nvn", "cannot write the pipeline cache %s: %s", path, strerror(errno));
    }
    free(buf);
}

/** @brief group_write_locked under the group's write lock. */
static void group_write(uint32_t i, VkPipelineCache c)
{
    pthread_mutex_lock(&g_group[i].wlock);
    group_write_locked(i, c);
    pthread_mutex_unlock(&g_group[i].wlock);
}

/**
 * @brief Closes group i when no make uses it (and, with idle_ns, none has for that long): the cache leaves the group
 * under its lock, is written without it, then destroyed unless a make took it back meanwhile (prog_open).
 *
 * The group's write lock is held from the take to the destroy, so one closer at a time owns the group's closing
 * cache. Taken only around the write, a second closer (nvn_pipe_warmed's groups_close beside the saver's
 * groups_close_idle) could take the cache back from a make while the first wrote it, write and destroy it, and the
 * first then wrote (or destroyed) the destroyed cache: the saver's crash at the warm-up's end.
 */
static void group_close(uint32_t i, uint64_t now, uint64_t idle_ns)
{
    pthread_mutex_lock(&g_group[i].wlock);
    pthread_mutex_lock(&g_group[i].lock);
    VkPipelineCache c = g_group[i].cache;
    if (!c || g_group[i].users || (idle_ns && now - g_group[i].last_ns <= idle_ns)) {
        pthread_mutex_unlock(&g_group[i].lock);
        pthread_mutex_unlock(&g_group[i].wlock);
        return;
    }
    g_group[i].cache = NULL;
    g_group[i].closing = c;
    pthread_mutex_unlock(&g_group[i].lock);
    group_write_locked(i, c);
    pthread_mutex_lock(&g_group[i].lock);
    bool gone = g_group[i].closing == c;
    if (gone)
        g_group[i].closing = NULL;
    pthread_mutex_unlock(&g_group[i].lock);
    if (gone) {
        if (g_group_hook)
            g_group_hook(NVN_PIPE_GROUP_DESTROY, i, c);
        VK(vkDestroyPipelineCache)(g.dev, c, NULL);
    }
    pthread_mutex_unlock(&g_group[i].wlock);
}

/** @brief Writes every open group's file that grew (group_write), keeping the groups open. */
static void groups_write(void)
{
    pthread_once(&g_group_once, group_locks_init);
    for (uint32_t i = 0; i < PROG_GROUPS; i++) {
        pthread_mutex_lock(&g_group[i].lock);
        VkPipelineCache c = g_group[i].cache;
        if (c)
            g_group[i].users++;
        pthread_mutex_unlock(&g_group[i].lock);
        if (!c)
            continue;
        group_write(i, c);
        pthread_mutex_lock(&g_group[i].lock);
        g_group[i].users--;
        pthread_mutex_unlock(&g_group[i].lock);
    }
}

/**
 * @brief Closes the groups no make has used for GROUP_IDLE_NS, once the warm-up is over (the saver thread calls it):
 * a group is written once after a run of makes in it, not after each, as the background warm-up walks the table's
 * programs in key order, group by group.
 */
static void groups_close_idle(uint64_t now)
{
    if (!P.warmed)
        return;
    pthread_once(&g_group_once, group_locks_init);
    for (uint32_t i = 0; i < PROG_GROUPS; i++)
        group_close(i, now, GROUP_IDLE_NS);
}

/** @brief Closes every group no make uses (group_close). */
static void groups_close(void)
{
    pthread_once(&g_group_once, group_locks_init);
    for (uint32_t i = 0; i < PROG_GROUPS; i++)
        group_close(i, 0, 0);
}

/**
 * @brief The driver cache to make a pipeline of program id in: its group's (see the file comment), opened from the
 * group's file when it is not open, with pc holding the group until prog_close; P.cache for a program the build's
 * shader table does not hold (a module the caller made) or when caching is off.
 */
static VkPipelineCache prog_open(nvn_shader_id id, prog_cache *pc)
{
    memset(pc, 0, sizeof *pc);
    char key[65];
    if (!id || !P.cache || !nvn_module_key(id, key))
        return P.cache;
    unsigned v = 0;
    if (sscanf(key, "%2x", &v) != 1)
        return P.cache;
    pthread_once(&g_group_once, group_locks_init);
    pc->group = v;
    pthread_mutex_lock(&g_group[v].lock);
    if (!g_group[v].cache && g_group[v].closing) {
        g_group[v].cache = g_group[v].closing;
        g_group[v].closing = NULL;
    }
    if (!g_group[v].cache) {
        group_load load = { .index = v };
        if (!g_group[v].blob) {
            if (P.warmed) {
                pthread_t worker;
                if (pthread_create(&worker, NULL, group_loader, &load) != 0) {
                    pthread_mutex_unlock(&g_group[v].lock);
                    return P.cache;
                }
                pthread_join(worker, NULL);
            } else {
                load.data = group_read(v, &load.len);
            }
            group_remember(v, load.data, load.len);
        }
        size_t len = load.data ? load.len : g_group[v].bytes;
        void *data = load.data ? load.data : g_group[v].blob;
        VkPipelineCacheCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
                                         .initialDataSize = len,
                                         .pInitialData = data };
        if (VK(vkCreatePipelineCache)(g.dev, &ci, NULL, &g_group[v].cache) != VK_SUCCESS) {
            g_group[v].cache = NULL;
            ci.initialDataSize = 0;
            ci.pInitialData = NULL;
            if (VK(vkCreatePipelineCache)(g.dev, &ci, NULL, &g_group[v].cache) != VK_SUCCESS)
                g_group[v].cache = NULL;
        }
        free(load.data);
        g_group[v].saved = len;
        if (!g_group[v].cache) {
            pthread_mutex_unlock(&g_group[v].lock);
            return P.cache;
        }
    }
    pc->held = true;
    g_group[v].users++;
    VkPipelineCache c = g_group[v].cache;
    pthread_mutex_unlock(&g_group[v].lock);
    return c;
}

/**
 * @brief Ends a make in pc's group, which stays open: at the warm-up's end every group is closed, after it the ones
 * idle for GROUP_IDLE_NS (groups_close_idle). The group's lock is not held while the driver makes the pipeline: a make
 * waits in the compile gate (nvn_gate_enter), which a warm-up worker enters before it asks for a group.
 */
static void prog_close(prog_cache *pc)
{
    if (!pc->held)
        return;
    pthread_mutex_lock(&g_group[pc->group].lock);
    g_group[pc->group].users--;
    g_group[pc->group].last_ns = rl_clock_ns();
    pthread_mutex_unlock(&g_group[pc->group].lock);
    pc->held = false;
}

/** @brief Removes the group files of a driver folder (programs/<two digits>.bin and their temporaries) and the folder. */
static void prog_remove_all(const char *folder)
{
    char base[1200];
    snprintf(base, sizeof base, "%s/programs", folder);
    DIR *dp = opendir(base);
    struct dirent *e;
    while (dp && (e = readdir(dp))) {
        if (e->d_name[0] == '.')
            continue;
        char file[1600];
        snprintf(file, sizeof file, "%s/%s", base, e->d_name);
        remove(file);
    }
    if (dp)
        closedir(dp);
    rmdir(base);
}

/** @brief The use count in a driver folder's "used" file (0 when none): a higher one was used later. */
static uint64_t folder_used(const char *root, const char *name)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/%s/used", root, name);
    FILE *f = fopen(path, "rb");
    unsigned long long v = 0;
    if (f) {
        if (fscanf(f, "%llu", &v) != 1)
            v = 0;
        fclose(f);
    }
    return v;
}

static bool is_uuid_name(const char *s);

/** @brief Marks the driver's folder as the one used last, one above every folder's use count, for cache_prune. */
static void cache_mark_used(void)
{
    char root[1024], hex[33];
    if (!cache_root(root, sizeof root))
        return;
    cache_uuid_hex(hex);
    uint64_t top = 0;
    DIR *dp = opendir(root);
    struct dirent *e;
    while (dp && (e = readdir(dp)))
        if (is_uuid_name(e->d_name) && strcmp(e->d_name, hex)) {
            uint64_t u = folder_used(root, e->d_name);
            top = u > top ? u : top;
        }
    if (dp)
        closedir(dp);
    char path[1100];
    snprintf(path, sizeof path, "%s/%s/used", root, hex);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "%llu\n", (unsigned long long)(top + 1));
        fclose(f);
    }
}

static bool is_uuid_name(const char *s)
{
    size_t i = 0;
    for (; s[i]; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return false;
    return i == 32;
}

/**
 * @brief Keeps the cache folders of the CACHE_KEEP drivers used last (by their use counts, cache_mark_used) and
 * removes the others, with the single-file cache of builds before the folders.
 */
static void cache_prune(void)
{
    char root[1024];
    if (!cache_root(root, sizeof root))
        return;
    char old[1100];
    snprintf(old, sizeof old, "%s/pipeline-cache.bin", root);
    remove(old);
    snprintf(old, sizeof old, "%s/pipeline-keys.bin", root);
    remove(old);
    DIR *dp = opendir(root);
    if (!dp)
        return;
    struct {
        char name[40];
        uint64_t used;
    } f[64];
    uint32_t nf = 0;
    struct dirent *e;
    while ((e = readdir(dp)) && nf < 64) {
        if (!is_uuid_name(e->d_name))
            continue;
        uint64_t used = folder_used(root, e->d_name);
        snprintf(f[nf].name, sizeof f[nf].name, "%s", e->d_name);
        f[nf++].used = used;
    }
    closedir(dp);
    for (uint32_t i = 0; i < nf; i++) {
        uint32_t newer = 0;
        for (uint32_t j = 0; j < nf; j++)
            if (f[j].used > f[i].used || (f[j].used == f[i].used && strcmp(f[j].name, f[i].name) > 0))
                newer++;
        if (newer < CACHE_KEEP)
            continue;
        char path[1100];
        static const char *const files[] = { "pipeline-cache.bin", "pipeline-keys.bin", "pipeline-cache.bin.tmp",
                                             "pipeline-keys.bin.tmp", "used" };
        for (size_t k = 0; k < sizeof files / sizeof files[0]; k++) {
            snprintf(path, sizeof path, "%s/%s/%s", root, f[i].name, files[k]);
            remove(path);
        }
        snprintf(path, sizeof path, "%s/%s", root, f[i].name);
        prog_remove_all(path);
        if (rmdir(path) == 0)
            rl_log(RL_LOG_INFO, "nvn", "removed the pipeline cache of an older driver (%s)", f[i].name);
    }
}

/** @brief Fills P.identity: what a cache file must have been made for to be read now. */
static bool make_identity(void)
{
    VkPhysicalDeviceVulkan11Properties p11 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES };
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
                                               .pNext = &p11 };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
    char hex[65];
    if (!nvn_shader_table_hash(hex)) {
        memset(hex, '0', 64);
        hex[64] = 0;
    }
    uint8_t *o = P.identity;
    memset(o, 0, sizeof P.identity);
    memcpy(o, p11.deviceUUID, 16);
    memcpy(o + 16, p11.driverUUID, 16);
    le32w(o + 32, p2.properties.driverVersion);
    le32w(o + 36, p2.properties.vendorID);
    le32w(o + 40, p2.properties.deviceID);
    le32w(o + 44, p2.properties.apiVersion);
    memcpy(o + 48, hex, 64);
    return true;
}

/**
 * @brief Whether a cache or keys file made for identity h may be read now: one made for any shader table of the same
 * device and driver. The driver's cache is keyed by the SPIR-V it was given, so only programs whose translation
 * changed compile again, and the recorded pipelines name guest programs, not their translations.
 */
static bool identity_matches(const uint8_t *h)
{
    return !memcmp(h, P.identity, 48u);
}

static void keys_load(void);
static bool keys_path(char *out, size_t n);

/**
 * @brief The driver data of the cache file at path, made for this device and driver (identity_matches), into *data
 * and *len; false with why saying exactly why not: no file, an older runtime's format, another format, another device
 * or driver, or a body cut short or changed.
 */
static bool cache_read(const char *path, void **data, size_t *len, char *why, size_t why_n)
{
    *data = NULL;
    *len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(why, why_n, "no cache file");
        return false;
    }
    uint8_t head[CACHE_HEAD];
    bool ok = fread(head, 1, CACHE_HEAD, f) == CACHE_HEAD;
    if (!ok)
        snprintf(why, why_n, "shorter than its header");
    else if (!memcmp(head, "RLPLC001", 8))
        /* The same header, but one driver cache of every program: its pipelines are not told apart, so it cannot be
         * split into the per-program files, and read whole it would hold all of them in host memory for the whole
         * run, which the per-program files exist to avoid (7 GB for Ocarina). */
        snprintf(why, why_n,
                 "an older runtime's single cache of every program (RLPLC001), which cannot be split into this "
                 "runtime's per-program files and read whole would hold every program in host memory; the driver "
                 "makes its pipelines again once");
    else if (memcmp(head, CACHE_MAGIC, 8))
        snprintf(why, why_n, "format %.8s, which this runtime does not read (it reads %s)", (const char *)head,
                 CACHE_MAGIC);
    else if (!identity_matches(head + 8 + 64))
        snprintf(why, why_n, "made for another device or driver");
    ok = ok && !memcmp(head, CACHE_MAGIC, 8) && identity_matches(head + 8 + 64);
    uint64_t n = 0;
    for (int i = 0; ok && i < 8; i++)
        n |= (uint64_t)head[8 + 64 + sizeof P.identity + i] << (8 * i);
    void *buf = ok && n && n < (8ull << 30) ? malloc((size_t)n) : NULL;
    if (ok && !buf)
        snprintf(why, why_n, "a body of %llu bytes, which is not a size this runtime reads", (unsigned long long)n);
    if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) {
        char hex[65];
        rl_data_sha256(buf, (size_t)n, hex);
        if (!memcmp(hex, head + 8, 64)) {
            *data = buf;
            *len = (size_t)n;
            buf = NULL;
        } else {
            snprintf(why, why_n, "its body does not match its checksum (changed after it was written)");
        }
    } else if (buf) {
        snprintf(why, why_n, "cut short (%llu bytes of body expected)", (unsigned long long)n);
    }
    free(buf);
    fclose(f);
    return *data != NULL;
}

bool nvn_pipe_cache_read(const char *path, uint64_t *len, char *why, size_t why_n)
{
    void *data;
    size_t n;
    bool ok = cache_read(path, &data, &n, why, why_n);
    free(data);
    *len = n;
    return ok;
}

static void cache_load(void **data, size_t *len)
{
    *data = NULL;
    *len = 0;
    char path[1100], why[400];
    if (cache_path(path, sizeof path)) {
        if (cache_read(path, data, len, why, sizeof why)) {
            cache_mark_used();
            return;
        }
        if (strcmp(why, "no cache file"))
            rl_log(RL_LOG_WARN, "nvn", "discarded the pipeline cache %s: %s", path, why);
    }
    if (legacy_path(path, sizeof path, "pipeline-cache.bin") && !cache_read(path, data, len, why, sizeof why) &&
        strcmp(why, "no cache file"))
        rl_log(RL_LOG_WARN, "nvn", "discarded the pipeline cache %s: %s", path, why);
}

uint64_t nvn_pipe_cache_bytes(void) { return P.loaded; }

void nvn_pipe_init(void)
{
    groups_close();
    for (uint32_t i = 0; i < PROG_GROUPS; i++) {
        pthread_mutex_lock(&g_group[i].lock);
        group_remember(i, NULL, 0);
        pthread_mutex_unlock(&g_group[i].lock);
    }
    make_identity();
    if (P.cache)
        VK(vkDestroyPipelineCache)(g.dev, P.cache, NULL);
    void *data;
    size_t len;
    cache_load(&data, &len);
    VkPipelineCacheCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
                                     .initialDataSize = len,
                                     .pInitialData = data };
    if (VK(vkCreatePipelineCache)(g.dev, &ci, NULL, &P.cache) != VK_SUCCESS) {
        P.cache = NULL;
        ci.initialDataSize = 0;
        ci.pInitialData = NULL;
        if (VK(vkCreatePipelineCache)(g.dev, &ci, NULL, &P.cache) != VK_SUCCESS)
            P.cache = NULL;
    }
    free(data);
    P.loaded = len;
    keys_load();
    rl_pipeline_list_register(keys_path);
    VkPhysicalDeviceVulkan13Features f13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13 };
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &f2);
    P.cache_ctl = f13.pipelineCreationCacheControl;
    const char *mode = getenv("RELIFT_PIPELINE_MODE");
    P.gpl = g.gpl && !(mode && !strcmp(mode, "monolithic"));
    rl_log(RL_LOG_INFO, "nvn", "pipelines: %s, cache %s (%.1f MiB read)", P.gpl ? "linked from libraries" : "monolithic",
           P.cache ? "on" : "off", len / 1048576.0);
}

/**
 * @brief The keys file's format: the magic names the layout of its records. RLPLK003 is this runtime's nvn_pipe_rec,
 * as keys_save writes it. RLPLK001 files hold records of the layout before nvn_pipe_key had coverage truncation and
 * the coverage modulation table (KEYS_V1_BYTES each, which keys_read converts), or, written by runtimes between that
 * change and RLPLK002, the RLPLK002 layout. RLPLK003 appends 32 bytes of viewport state.
 * A change to nvn_pipe_rec takes a new magic and a conversion in keys_read,
 * or every player's recorded pipelines are lost at the update and the next launch warms nothing.
 */
#define KEYS_MAGIC "RLPLK003"
#define KEYS_V2_BYTES (offsetof(nvn_pipe_rec, k) + offsetof(nvn_pipe_key, last_viewport))
#define KEYS_MAGIC_V1 "RLPLK001"
/** @brief Where the fields RLPLK001's first layout lacks start in a record, and how many bytes they take. */
#define KEYS_V1_AT (offsetof(nvn_pipe_rec, k) + offsetof(nvn_pipe_key, coverage_truncate))
#define KEYS_V1_GROW (offsetof(nvn_pipe_key, alpha_to_coverage) - offsetof(nvn_pipe_key, coverage_truncate))
#define KEYS_V1_BYTES (KEYS_V2_BYTES - KEYS_V1_GROW)
#define KEYS_HEAD (8u + CACHE_IDENTITY + 8u)

/** @brief The keys file's path, beside the cache file. */
static bool keys_path(char *out, size_t n)
{
    char cache[1100];
    if (!cache_path(cache, sizeof cache))
        return false;
    char *slash = strrchr(cache, '/');
    if (!slash)
        return false;
    *slash = 0;
    return snprintf(out, n, "%s/pipeline-keys.bin", cache) < (int)n;
}

/**
 * @brief The records of the keys file at path in this runtime's layout, *count of them, converted from an older
 * format keys_read knows (KEYS_MAGIC); NULL when there is none, with why saying what the file was, in a sentence that
 * names its format and record size when it is a keys file this runtime cannot read. *same (when not NULL) says
 * whether it was made for this device and driver (identity_matches).
 */
static nvn_pipe_rec *keys_read(const char *path, uint32_t *count, bool *same, char *why, size_t why_n)
{
    *count = 0;
    if (same)
        *same = false;
    if (why_n)
        why[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (errno == ENOENT)
            snprintf(why, why_n, "no keys file");
        else
            snprintf(why, why_n, "cannot open keys file: %s", strerror(errno));
        return NULL;
    }
    uint8_t head[KEYS_HEAD];
    if (fread(head, 1, sizeof head, f) != sizeof head || memcmp(head, "RLPLK", 5)) {
        fclose(f);
        snprintf(why, why_n, "not a pipeline keys file");
        return NULL;
    }
    uint32_t size = (uint32_t)head[8 + CACHE_IDENTITY] | (uint32_t)head[9 + CACHE_IDENTITY] << 8 |
                    (uint32_t)head[10 + CACHE_IDENTITY] << 16 | (uint32_t)head[11 + CACHE_IDENTITY] << 24;
    uint32_t n = (uint32_t)head[12 + CACHE_IDENTITY] | (uint32_t)head[13 + CACHE_IDENTITY] << 8 |
                 (uint32_t)head[14 + CACHE_IDENTITY] << 16 | (uint32_t)head[15 + CACHE_IDENTITY] << 24;
    bool current = size == sizeof(nvn_pipe_rec) && !memcmp(head, KEYS_MAGIC, 8);
    bool v2 = size == KEYS_V2_BYTES && (!memcmp(head, "RLPLK002", 8) || !memcmp(head, KEYS_MAGIC_V1, 8));
    bool v1 = size == KEYS_V1_BYTES && !memcmp(head, KEYS_MAGIC_V1, 8);
    if ((!current && !v2 && !v1) || n >= (1u << 20)) {
        fclose(f);
        snprintf(why, why_n,
                 "format %.8s with %u records of %u bytes, which this runtime cannot read or convert (it reads %s, "
                 "and %s with %zu-byte records)",
                 (const char *)head, n, size, KEYS_MAGIC, KEYS_MAGIC_V1, (size_t)KEYS_V1_BYTES);
        return NULL;
    }
    nvn_pipe_rec *r = calloc(n ? n : 1, sizeof *r);
    uint8_t *old = v1 ? malloc(KEYS_V1_BYTES) : NULL;
    bool ok = r && (!v1 || old);
    for (uint32_t i = 0; ok && i < n; i++) {
        if (!v1) {
            ok = fread(&r[i], size, 1, f) == 1;
            continue;
        }
        ok = fread(old, 1, KEYS_V1_BYTES, f) == KEYS_V1_BYTES;
        uint8_t *to = (uint8_t *)&r[i];
        memcpy(to, old, KEYS_V1_AT);
        memset(to + KEYS_V1_AT, 0, KEYS_V1_GROW);
        memcpy(to + KEYS_V1_AT + KEYS_V1_GROW, old + KEYS_V1_AT, KEYS_V1_BYTES - KEYS_V1_AT);
    }
    free(old);
    fclose(f);
    if (!ok) {
        free(r);
        snprintf(why, why_n, "format %.8s cut short (%u records of %u bytes expected)", (const char *)head, n, size);
        return NULL;
    }
    *count = n;
    if (same)
        *same = identity_matches(head + 8);
    snprintf(why, why_n, "format %.8s, %u records%s", (const char *)head, n, !current ? ", converted" : "");
    return r;
}

/** @brief Reads the pipelines the earlier launches recorded into P.old, and into this launch's records, when the file was made for this device, driver, shader table and layout of a record. */
static void keys_load(void)
{
    free(P.old);
    P.old = NULL;
    P.nold = 0;
    char path[1100];
    uint32_t count;
    bool same;
    char why[300] = "no keys file";
    nvn_pipe_rec *r = keys_path(path, sizeof path) ? keys_read(path, &count, &same, why, sizeof why) : NULL;
    if (!r && !strcmp(why, "no keys file") && legacy_path(path, sizeof path, "pipeline-keys.bin"))
        r = keys_read(path, &count, &same, why, sizeof why);
    if (!r && !strcmp(why, "no keys file")) {
        char uuid[33];
        cache_uuid_hex(uuid);
        if (snprintf(path, sizeof path, "%s/pipelines-%s.bin", nvn_shader_table_dir(), uuid) < (int)sizeof path)
            r = keys_read(path, &count, &same, why, sizeof why);
    }
    if (r && same) {
        P.old = r;
        P.nold = count;
        if (memcmp(why, "format " KEYS_MAGIC, 15))
            rl_log(RL_LOG_INFO, "nvn", "recorded pipelines %s: %s", path, why);
        r = NULL;
    } else if (r) {
        rl_log(RL_LOG_WARN, "nvn",
               "discarded the recorded pipelines %s (%u): made for another device or driver; this launch warms none "
               "of them",
               path, count);
    } else if (strcmp(why, "no keys file")) {
        rl_log(RL_LOG_WARN, "nvn", "discarded the recorded pipelines %s: %s; this launch warms none of them", path, why);
    }
    free(r);
    for (uint32_t i = 0; i < P.nold; i++)
        record(&P.old[i]);
    /* under the lock: a saver thread already running (a second init in one process) reads dirty under it */
    pthread_mutex_lock(&P.lock);
    P.dirty = false;
    pthread_mutex_unlock(&P.lock);
}

nvn_pipe_rec *nvn_pipe_keys_read(const char *path, uint32_t *count, bool *same, char *why, size_t why_n)
{
    return keys_read(path, count, same, why, why_n);
}

void nvn_pipe_recorded_take(nvn_pipe_rec *r, uint32_t count)
{
    free(P.old);
    P.old = r;
    P.nold = r ? count : 0;
}

/** @brief Writes this launch's records (those read and those new) to the keys file. */
static void keys_save(void)
{
    pthread_mutex_lock(&P.lock);
    uint32_t count = P.nfresh;
    nvn_pipe_rec *copy = count ? malloc((size_t)count * sizeof *copy) : NULL;
    if (copy)
        memcpy(copy, P.fresh, (size_t)count * sizeof *copy);
    pthread_mutex_unlock(&P.lock);
    char path[1100];
    if (!copy || !keys_path(path, sizeof path)) {
        free(copy);
        return;
    }
    uint8_t head[KEYS_HEAD];
    memset(head, 0, sizeof head);
    memcpy(head, KEYS_MAGIC, 8);
    memcpy(head + 8, P.identity, sizeof P.identity);
    le32w(head + 8 + CACHE_IDENTITY, (uint32_t)sizeof(nvn_pipe_rec));
    le32w(head + 12 + CACHE_IDENTITY, count);
    rl_file_save save;
    FILE *f = rl_file_save_begin(&save, path, NULL);
    bool ok = f && fwrite(head, 1, sizeof head, f) == sizeof head && fwrite(copy, sizeof *copy, count, f) == count;
    (void)rl_file_save_end(&save, ok);
    free(copy);
}

static void save_locked(void);

void nvn_pipe_save(void)
{
    pthread_mutex_lock(&P.save_lock);
    groups_write();
    save_locked();
    pthread_mutex_unlock(&P.save_lock);
}

static void save_locked(void)
{
    if (!P.cache)
        return;
    pthread_mutex_lock(&P.lock);
    bool dirty = P.dirty;
    P.dirty = false;
    P.late_at = 0;
    P.saved_ns = rl_clock_ns();
    pthread_mutex_unlock(&P.lock);
    if (!dirty && P.loaded)
        return;
    keys_save();
    size_t n = 0;
    if (VK(vkGetPipelineCacheData)(g.dev, P.cache, &n, NULL) != VK_SUCCESS || !n)
        return;
    /* A cache that only grows and has the size of the file written or read holds nothing new: no gigabytes rewritten
     * because a pipeline was made from what the cache already had. */
    if (n == P.loaded)
        return;
    uint8_t *buf = malloc(n);
    if (!buf)
        return;
    if (VK(vkGetPipelineCacheData)(g.dev, P.cache, &n, buf) != VK_SUCCESS) {
        free(buf);
        return;
    }
    char path[1100];
    if (!cache_path(path, sizeof path)) {
        free(buf);
        return;
    }
    uint8_t head[CACHE_HEAD];
    memset(head, 0, sizeof head);
    memcpy(head, CACHE_MAGIC, 8);
    rl_data_sha256(buf, n, (char *)head + 8);
    memcpy(head + 8 + 64, P.identity, sizeof P.identity);
    for (int i = 0; i < 8; i++)
        head[8 + 64 + sizeof P.identity + i] = (uint8_t)((uint64_t)n >> (8 * i));
    rl_file_save save;
    FILE *f = rl_file_save_begin(&save, path, NULL);
    bool ok = f && fwrite(head, 1, sizeof head, f) == sizeof head && fwrite(buf, 1, n, f) == n;
    ok = rl_file_save_complete(rl_file_save_end(&save, ok));
    free(buf);
    if (!ok) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot write the pipeline cache %s: %s", path, strerror(errno));
    } else {
        P.loaded = n;
        rl_log(RL_LOG_INFO, "nvn", "wrote the pipeline cache: %.1f MiB", n / 1048576.0);
        cache_mark_used();
        cache_prune();
    }
}

bool nvn_pipe_cache_dir(char *out, size_t n)
{
    char cache[1100];
    if ((!g.phys && !g_test_uuid_on) || !cache_path(cache, sizeof cache))
        return false;
    char *slash = strrchr(cache, '/');
    if (!slash || (size_t)(slash - cache) >= n)
        return false;
    memcpy(out, cache, (size_t)(slash - cache));
    out[slash - cache] = 0;
    return true;
}

bool nvn_pipe_device(char name[256], uint32_t *vendor, uint32_t *driver_version)
{
    if (!g.phys)
        return false;
    VkPhysicalDeviceProperties dp;
    VK(vkGetPhysicalDeviceProperties)(g.phys, &dp);
    memcpy(name, dp.deviceName, 256);
    name[255] = 0;
    *vendor = dp.vendorID;
    *driver_version = dp.driverVersion;
    return true;
}
