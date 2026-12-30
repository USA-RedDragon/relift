#define NVN_COMMIT_RESTORE
#include "nvn_memory.h"
#include <relift/finish.h>
/**
 * @file nvn_vk.c
 * @brief relift's Vulkan device for the NVN2 layer: command sets replayed
 * into host command buffers, textures as host images, presents read back to
 * the host window and the capture folder.
 *
 * A submit's command sets are replayed inside nvnQueueSubmitCommands into
 * one host command buffer, which is submitted without waiting: the host
 * device runs it while the guest goes on, as the console's GPU does. The
 * next use of the layer's device state (the next submit or present, a
 * readback, a write-back) waits for it first, and so do the guest's CPU
 * sync points (nvnSyncWait, nvnQueueFinish). Every image stays in the
 * general layout and a full barrier separates any two operations, so the
 * order the game recorded is the order the host runs.
 *
 * A texture's host image is made the first time a command uses it, from the
 * guest bytes of its storage (deswizzled from block-linear), and from then on
 * the host image holds its contents: the guest bytes are not written back.
 * A command or format the layer does not handle stops the game with its name.
 */
#include "vi.h"
#include "nvn_astc.h"
#include "nvn_async.h"
#include "nvn_vk.h"
#include "nvn_ssaa.h"
#include <relift/post.h>
#include "vkf.h"
#include "nvn_attr.h"
#include "nvn_capture.h"
#include "nvn_crumb.h"
#include "nvn_sched.h"
#include "nvn_sched_loop.h"
#include "hostlib.h"
#include "nvn_watch.h"
#include "vkdev.h"
#include "nvn_module.h"
#include "nvn_pipe.h"
#include "capture.h"
#include "crash.h"
#include "nvn_probe_spv.h"
#include "nvn_rate_spv.h"

#include <relift/frame.h>
#include <relift/thread_name.h>
#include <relift/input.h>
#include <relift/menu.h>
#include <relift/upscale.h>
#include <relift/warmup.h>
#include <relift/window.h>

#include "present.h"
#include "spirvval.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#if !defined(_WIN32)
#include <sys/mman.h>
#endif
#include <sys/stat.h>
#include <relift/settings.h>

#include <errno.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <time.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <linux/perf_event.h>
#include <sys/syscall.h>
#endif
#if defined(__linux__)
#include <unistd.h> /* gettid, on Android too */
#endif
#ifndef _WIN32
#include <sys/resource.h>
#endif
#if defined(__GLIBC__)
#include <execinfo.h>
#include <malloc.h>
#endif

/** @brief A guest thread that keeps its core this long inside the NVN layer is logged. */
#define HOLD_WARN_NS 20000000ll

nvn_vkdev g = { .once = PTHREAD_ONCE_INIT, .lock = PTHREAD_MUTEX_INITIALIZER };

typedef void (*void_fn)(void);

static void_fn load(void *(*get)(void *, const char *), void *h, int i)
{
    void *p = get(h, vkg_cmds[i].name);
    for (const char *const *a = vkg_cmds[i].aliases; !p && a && *a; a++)
        p = get(h, *a);
    void_fn f;
    memcpy(&f, &p, sizeof f);
    return f;
}

static void write_caps(void);

static int64_t now_ns(void);

/**
 * @brief RELIFT_NVN_TIMELINE=path: one line per event on the host's monotonic clock (ns), for a per-present timeline:
 * S seq begin submit (a batch's recording start and its submit), W seq start end tid site (a wait for batch seq),
 * G seq start end [spread] (when the device ran it, from its timestamps through a calibrated clock pair, or without
 * one through the GPU profile's placement from batch bounds, with the placement's spread in ns), P n t tid (a present),
 * R start end tid (a replay call), K tid lo woken hi guest-thread kind what (a guest thread blocked in the kernel from lo,
 * woken at woken, holding its core again at hi; kind sync, mutex, condvar, arbiter or sleep; what the arbiter, mutex or
 * associated mutex address, or the first waited object's kernel type for sync). Condvar appends the condition key
 * and signal/timeout. Q is a SignalProcessWideKey selection before the waiter tries to regain its mutex.
 */
static struct {
    _Atomic int on;
    FILE *f;
    pthread_mutex_t mu;
    uint64_t cal_gpu, cal_ns;
    bool cal;
} tline = { .on = -1, .mu = PTHREAD_MUTEX_INITIALIZER };

static void tline_block_hook(int64_t lo, int64_t mid, int64_t hi);
static void tline_mutex(const char *phase, const hos_thread *t, uint64_t key, uint64_t owner);

static void tline_signal_hook(const hos_thread *waiter);

static void tline_open_locked(const char *path)
{
    if (tline.f)
        fclose(tline.f);
    tline.f = path && *path ? fopen(path, "w") : NULL;
    const char *stacks = getenv("RELIFT_NVN_WAKE_STACKS");
    __atomic_store_n(&hos_key_signal, tline.f && stacks && !strcmp(stacks, "1") ? tline_signal_hook : NULL,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&hos_mutex_event, tline.f ? tline_mutex : NULL, __ATOMIC_RELEASE);
    void (*expected)(int64_t, int64_t, int64_t) = tline.f ? NULL : tline_block_hook;
    __atomic_compare_exchange_n(&hos_block_span, &expected, tline.f ? tline_block_hook : NULL, false,
                                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    atomic_store_explicit(&tline.on, tline.f != NULL, memory_order_release);
}

static bool tline_on(void)
{
    int on = atomic_load_explicit(&tline.on, memory_order_acquire);
    if (on >= 0)
        return on;
    pthread_mutex_lock(&tline.mu);
    on = atomic_load_explicit(&tline.on, memory_order_relaxed);
    if (on < 0) {
        tline_open_locked(getenv("RELIFT_NVN_TIMELINE"));
        on = tline.f != NULL;
    }
    pthread_mutex_unlock(&tline.mu);
    return on;
}

void nvn_vk_tline_open(const char *path)
{
    pthread_mutex_lock(&tline.mu);
    tline_open_locked(path);
    pthread_mutex_unlock(&tline.mu);
}

static void tline_put(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tline_put(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&tline.mu);
    if (tline.f)
        vfprintf(tline.f, fmt, ap);
    pthread_mutex_unlock(&tline.mu);
    va_end(ap);
}

/**
 * @brief What recording a batch's commands keeps between commands: the open render pass and compute span, the images
 * the op samples, the barrier and bind dedupe, the owed barrier after uniform updates, the count of recorded calls
 * the dedupe compares, and the batch's work count. The replay records with rc_main; a thread that prepares a replay
 * range on its own records with a context of its own (nvn_vk_rctx_use), so it changes none of this for the batch
 * the replay records, and the owner adopts the context's end state when it joins the range.
 */
/** @brief Guest address ranges of the open dispatches (or the next one's), each read or written. */
typedef struct cs_set {
    uint32_t n;
    bool full;
    struct {
        uint64_t lo, hi;
        bool write;
    } r[64];
} cs_set;

struct nvn_rctx {
    struct {
        nvn_effect *v;
        uint32_t used, cap;
    } effects;
    /** @brief One descriptor precondition per range, committed before handing off the recorded calls. */
    bool binds_pool;
    nvn_effect pool_binding;
    /** @brief Next compute-mesh status slot. Snapshot with the batch and publish only on adoption. */
    uint32_t mesh_status_count;
    /**
     * @brief The render pass left open after the commands that drew into it, and what it renders to: draws, clears
     * and mesh draws into the same attachments run in one pass, as the console runs them without anything between.
     */
    struct {
        bool open;
        uint32_t ncolor;
        VkImageView color[MAX_RT], depth, rate;
        vimg *images[MAX_RT + 1];
        /** @brief The level and layer each color target renders to (the flash trigger's thumbnails). */
        uint32_t level[MAX_RT], layer[MAX_RT];
        /** @brief What wrote the pass's targets, for the flash trigger's thumbnails: "clear" for a texture clear. */
        const char *what;
        bool has_depth, has_stencil;
        VkRect2D area;
        /** @brief The layers it renders (more than 1 for a layered draw's 2D array views). */
        uint32_t layers;
        /** @brief For gpu.profile: its draws, and the first draw's fragment program key. */
        uint32_t draws;
        char fs[9];
        /**
         * @brief Attachments (bit i: color i, bit MAX_RT: depth and stencil) that an op recorded into the pass may
         * write, and those a draw of the pass samples as a texture. A pass holds a sampled attachment only while no op
         * of the pass writes it: a write after the read ends the pass, and so does a read after the write.
         */
        uint32_t wrote, read, op_writes;
    } open_pass;
    /** @brief Attachments the next op begin_rendering opens or keeps a pass for may write (nvn_vk_pass_next_writes). */
    uint32_t next_writes;
    /**
     * @brief The images the op being prepared samples (nvn_vk_reading), so the pass begin_rendering opens or keeps
     * for it notes which of its attachments the op reads; full: more than fit, every attachment taken as read.
     */
    struct {
        const vimg *v[32];
        uint32_t n;
        bool full;
    } op_reads;
    /**
     * @brief Dispatches recorded since the last barrier, which the console runs without ordering between them, and
     * what the next dispatch binds: it runs without a barrier before it unless it touches what an open one writes.
     */
    struct {
        bool open;
        cs_set done, next;
    } open_cs;
    /** @brief Only the producer of this context advances the encoded command sequence. */
    uint64_t command_seq;
    /** @brief Command buffer and sequence just after the last full barrier. */
    VkCommandBuffer bar_cb;
    uint64_t bar_seq;
    /**
     * @brief Uniform buffer updates recorded since the last barrier, with nothing recorded after them: the barrier
     * after them is owed until another command is recorded (ubo_pay). Their ranges, so an update over one pays first.
     */
    struct {
        bool owed;
        uint32_t n;
        uint64_t lo[32], hi[32];
    } ubo_owed;
    bool ubo_in_update;
    /** @brief Dynamic states recorded and their values (nvn_dyn_changed). */
    struct {
        bool valid[NVN_DYN_COUNT];
        uint8_t v[NVN_DYN_COUNT][32];
    } dyn;
    /** @brief What the recording command buffer has bound (nvn_cmd_*), cleared with the dynamic states. */
    struct {
        VkPipeline pipe[2];
        struct {
            VkPipelineLayout layout;
            VkDescriptorSet set;
        } sets[2][8];
        struct {
            VkPipelineLayout layout;
            VkShaderStageFlags stages;
            uint32_t nbytes;
            uint8_t data[128];
        } push;
        struct {
            VkBuffer buf;
            VkDeviceSize off;
        } vertex[NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS];
        struct {
            VkBuffer buf;
            VkDeviceSize off;
            VkIndexType type;
        } index;
    } held;
    /** @brief Draws and dispatches recorded in the batch (chunk splitting). */
    uint32_t batch_work;
    /** @brief A range prepared with this context needs what only the replay thread does: why (then replayed there). */
    const char *failed;
    /** @brief The batch slot the range was handed out in (its sets come from that slot's pools); the join checks it. */
    uint32_t slot;
    /** @brief The thread preparing the range has no guest stack of its own: a getter miss fails the range. */
    bool no_guest;
    /**
     * @brief The upload arena window of a range prepared with this context (not the replay's): its uploads land in buf
     * at offsets from the range's start (which a serial replay puts at a RANGE_ALIGN boundary), each noted in span, and
     * the calls name the virtual buffer NVN_VK_VARENA; the replay joins them (nvn_vk_rctx_join_arena). tracking: the
     * batch's arena tracks dirty chunks (its bank memo is on); banks: this range's bank memo.
     */
    struct {
        uint8_t *buf;
        uint64_t cap, used;
        struct {
            uint64_t off, n, total;
        } *span;
        uint32_t nspan, span_cap;
        bool tracking;
        /** @brief The range's bank memo: as the batch's (BANK_CACHE entries, same index, a miss replaces), so the
         * same uploads hit and miss as in a serial replay. */
        struct {
            uint64_t hash, n, off;
            bool used;
        } *banks;
    } arena;
    /**
     * @brief The batch write marks the range made (nvn_vk_mark_*), in order, as bytes: the replay makes them at the
     * join through the same functions, so the batch's marks are those of a serial replay and a refused range leaves
     * none. Each record: kind, then its fields (mark_log_put).
     */
    struct {
        uint8_t *buf;
        size_t used, cap;
    } marks;
    nvn_draw_note_state draw_note;
    /** @brief Only the newest crumbs are needed, but count every draw for the tail's numbering. */
    nvn_draw_batch draw_tail;
};

/** @brief Every attachment bit of open_pass.wrote and read. */
#define ALL_ATTACHMENTS ((1u << (MAX_RT + 1)) - 1)

static struct nvn_rctx rc_main = { .next_writes = ALL_ATTACHMENTS, .bar_seq = UINT64_MAX };
static uint32_t requested_ssaa;
static bool arena_tracking(void);
/** @brief Entries of a bank memo (the batch's, and a range window's). */
#define BANK_CACHE 512u
/**
 * @brief Alignment of a range's first arena upload, the largest any upload asks (a constant bank's 256): a range's
 * uploads are then laid out the same relative to its start wherever that start is, so a range prepared elsewhere is
 * joined by placing its bytes back to back after the ranges before it and adding that base to its offsets. A range
 * that would not fit the rest of the arena is replayed where it stands, which is what a serial replay does.
 */
#define RANGE_ALIGN 256ull
/** @brief The context the calling thread records with when it is not the replay's (nvn_vk_rctx_use). */
static _Thread_local struct nvn_rctx *rc_cur;

static inline __attribute__((always_inline)) struct nvn_rctx *RC(void)
{
    return __builtin_expect(rc_cur != NULL, 0) ? rc_cur : &rc_main;
}


nvn_rctx *nvn_vk_rctx_new(void)
{
    nvn_rctx *c = calloc(1, sizeof *c);
    if (c)
        c->next_writes = ALL_ATTACHMENTS;
    return c;
}

void nvn_vk_rctx_free(nvn_rctx *c)
{
    if (c) {
        free(c->effects.v);
        free(c->arena.buf);
        free(c->arena.span);
        free(c->arena.banks);
        free(c->marks.buf);
    }
    free(c);
}

void nvn_vk_rctx_copy(nvn_rctx *to, const nvn_rctx *from)
{
    /* Copy the barrier and its sequence together. The arena and logs remain private. */
    const nvn_rctx *f = from ? from : &rc_main;
    __typeof__(to->effects) journal = to->effects;
    __typeof__(to->arena) keep = to->arena;
    __typeof__(to->marks) keep_marks = to->marks;
    *to = *f;
    to->failed = NULL;
    to->effects = journal;
    to->binds_pool = false;
    to->effects.used = 0;
    to->arena = keep;
    to->marks = keep_marks;
    to->marks.used = 0;
    to->draw_tail.draws = 0;
    to->arena.used = 0;
    to->arena.nspan = 0;
    if (to->arena.banks)
        memset(to->arena.banks, 0, BANK_CACHE * sizeof *to->arena.banks);
    to->arena.tracking = arena_tracking();
    to->slot = g.slot;
}

static void draw_history_join(const nvn_draw_batch *tail);
static void written_rect(vimg *v, uint32_t level, uint32_t layer, uint32_t layers, VkRect2D rect);

static void rctx_publish_state(const nvn_rctx *from)
{
    /* The owner did not encode during speculation. Adopt the last barrier and
     * the exact command position together, without inventing a join command. */
    rc_main = *from;
    rc_main.failed = NULL;
    memset(&rc_main.arena, 0, sizeof rc_main.arena);
    memset(&rc_main.marks, 0, sizeof rc_main.marks);
    rc_main.binds_pool = false;
    memset(&rc_main.effects, 0, sizeof rc_main.effects);
    draw_history_join(&from->draw_tail);
    rc_main.draw_tail.draws = 0;
}

static void publish_image_write(const nvn_effect *e)
{
    if (e->kind == NVN_IMAGE_WRITE)
        nvn_vk_written(e->image_write.image);
    else
        written_rect(e->image_write.image, e->image_write.level, e->image_write.layer, e->image_write.layers,
                     (VkRect2D){ { e->image_write.x, e->image_write.y },
                                 { e->image_write.width, e->image_write.height } });
}

void nvn_vk_rctx_adopt(const nvn_rctx *from)
{
    if (from->failed || NVN_OWNER("adopt a recording context"))
        return;
    rctx_publish_state(from);
    /* The texture log has installed all busy marks. Finalize on the owner,
     * in command order, together with migration decisions and counters. */
    for (uint32_t i = 0; i < from->effects.used; i++) {
        const nvn_effect *e = &from->effects.v[i];
        switch (e->kind) {
        case NVN_POOL_STORE: nvn_pool_stored(e->gpu); break;
        case NVN_TEXTURES_RECORDED: nvn_texset_uses_recorded(); break;
        case NVN_STAT_CMD: nvn_stats_cmd(e->stat.op, e->stat.event); break;
        case NVN_STAT_NOTE: nvn_stats_note((nvn_stat_note)e->stat.op, e->stat.event); break;
        case NVN_STAT_CALL: nvn_stats_call(e->stat.op); break;
        case NVN_PROGRAM_RAN: rl_frame_program_ran(e->program); break;
        case NVN_COUNT: nvn_stat_add(e->count.counter, e->count.delta); break;
        case NVN_IMAGE_WRITE:
        case NVN_IMAGE_RECT: publish_image_write(e); break;
        case NVN_POOL_BIND: /* committed before segment handoff */
        case NVN_REJECT: {
            static const char reason[] = "NVN replay journal contains an uncommittable effect";
            rl_emergency_report(reason);
            abort();
        }
        }
    }
}

VkBuffer nvn_vk_arena_buf(void) { return __builtin_expect(rc_cur != NULL, 0) ? NVN_VK_VARENA : g.arena.buf; }

bool nvn_vk_range_worker(void) { return rc_cur != NULL; }

nvn_draw_note_state *nvn_vk_draw_note(void) { return &RC()->draw_note; }

uint32_t *nvn_vk_mesh_status_count(void) { return &RC()->mesh_status_count; }

uint32_t nvn_vk_range_slot(void) { return rc_cur ? rc_cur->slot : g.slot; }

bool nvn_vk_rctx_failed(const nvn_rctx *c, const char **why)
{
    if (why)
        *why = c->failed;
    return c->failed != NULL;
}

/** @brief On a thread preparing a range: marks it failed for why (the first reason kept); false. */
static bool rctx_fail(const char *why)
{
    if (rc_cur && !rc_cur->failed)
        rc_cur->failed = why;
    return false;
}

bool nvn_spec_guard(nvn_effect effect)
{
    nvn_rctx *c = rc_cur;
    if (__builtin_expect(!c, 1))
        return false;
    if (c->failed)
        return true;
    if (effect.kind == NVN_REJECT) {
        rctx_fail(effect.why);
        return true;
    }
    if (effect.kind == NVN_POOL_BIND) {
        if (c->binds_pool && (c->pool_binding.binding.generation != effect.binding.generation ||
                              c->pool_binding.binding.slot != effect.binding.slot))
            rctx_fail("pool descriptors changed inside a range");
        c->binds_pool = true;
        c->pool_binding = effect;
        return true;
    }
    if (c->effects.used == c->effects.cap) {
        /* A bounded log. Exhaustion is a serial fallback, never a lost effect. */
        uint32_t cap = c->effects.cap ? 2 * c->effects.cap : 64;
        void *p = cap <= (1u << 18) ? realloc(c->effects.v, cap * sizeof *c->effects.v) : NULL;
        if (!p) {
            rctx_fail("range effect journal full");
            return true;
        }
        c->effects.v = p;
        c->effects.cap = cap;
    }
    c->effects.v[c->effects.used++] = effect;
    return true;
}

int nvn_vk_range_fail(const char *why)
{
    rctx_fail(why);
    return RL_PENDING;
}

static bool worker_read_safe(uint64_t guest, uint64_t size);

void nvn_vk_rctx_use(nvn_rctx *c)
{
    nvn_range_read_guard = c ? worker_read_safe : NULL;
    if (c)
        nvn_draw_range_begin();
    rc_cur = c;
}

/** @brief Signal and actual wake can be separate when the mutex is still held. */
static void tline_signal_hook(const hos_thread *waiter)
{
    uint64_t now = rl_clock_ns();
    hos_thread *sender = hos_current();
    char stack[256] = { 0 };
#if defined(__GLIBC__)
    void *pcs[12];
    int n = backtrace(pcs, 12);
    size_t at = 0;
    for (int i = 0; i < n; i++)
        at += (size_t)snprintf(stack + at, sizeof stack - at, " %llx", (unsigned long long)(uintptr_t)pcs[i]);
#endif
    tline_put("Q %llu %llu %llu %llx %llx%s\n", (unsigned long long)now, sender ? (unsigned long long)sender->id : 0ull,
              (unsigned long long)waiter->id, (unsigned long long)waiter->cv_key,
              (unsigned long long)waiter->mutex_addr, stack);
}

/** @brief Record the waiter while it is stopped, never read a running owner's guest registers. */
static void tline_mutex(const char *phase, const hos_thread *t, uint64_t key, uint64_t owner)
{
    const rl_ctx *c = t->rt ? t->rt->ctx : NULL;
    const hos_thread *actor = hos_current();
    const rl_ctx *a = actor && actor->rt ? actor->rt->ctx : NULL;
    tline_put("L %lld %s %llu %llx %llx %llu %llx %llx %llu %llx %llx\n", (long long)now_ns(), phase,
              (unsigned long long)t->id, (unsigned long long)t->mutex_addr, (unsigned long long)key,
              (unsigned long long)owner, (unsigned long long)(c ? c->pc : 0), (unsigned long long)(c ? c->x[30] : 0),
              (unsigned long long)(actor ? actor->id : 0), (unsigned long long)(a ? a->pc : 0),
              (unsigned long long)(a ? a->x[30] : 0));
}

/** @brief A small number for the calling thread, given at its first timeline line. */
static long tline_tid(void)
{
    static _Atomic long next;
    static __thread long id;
    if (!id) {
        id = atomic_fetch_add(&next, 1) + 1;
#if defined(__linux__)
        /* T id ostid: the host thread behind a timeline id, so a host profile can be split by it */
        tline_put("T %ld %ld\n", id, (long)gettid());
#endif
    }
    return id;
}

void nvn_vk_tline_variant(uint64_t start, uint32_t stage, uint64_t module, uint32_t hash, const char *path,
                          uint32_t coverage)
{
    if (!tline_on())
        return;
    uint64_t end = rl_clock_ns();
    tline_put("V %llu %llu %ld %u %llx %08x %s %x\n", (unsigned long long)start, (unsigned long long)end,
              tline_tid(), stage, (unsigned long long)module, hash, path, coverage);
}

void nvn_vk_tline_span(char kind, int64_t lo, int64_t hi, const char *name)
{
    if (tline_on())
        tline_put("%c %lld %lld %ld %s\n", kind, (long long)lo, (long long)hi, tline_tid(), name ? name : "-");
}

void nvn_vk_tline_block(int64_t lo, int64_t mid, int64_t hi)
{
    if (!tline_on())
        return;
    static const char *const kinds[] = { "none", "sync", "mutex", "condvar", "arbiter", "sleep" };
    hos_thread *t = hos_current();
    int k = t && t->wait_kind >= 0 && t->wait_kind <= HW_SLEEP ? t->wait_kind : 0;
    uint64_t what = 0;
    if (t && (k == HW_MUTEX || k == HW_CONDVAR || k == HW_ARBITER))
        what = t->mutex_addr;
    else if (t && k == HW_SYNC && t->wait_count > 0 && t->wait_objs[0])
        what = t->wait_objs[0]->type;
    if (k == HW_CONDVAR) {
        tline_put("K %ld %lld %lld %lld %llu condvar %llx cv=%llx %s\n", tline_tid(), (long long)lo, (long long)mid,
                  (long long)hi, (unsigned long long)t->id, (unsigned long long)what, (unsigned long long)t->cv_key,
                  t->wake_ns ? "signal" : "timeout");
        return;
    }
    if (k == HW_MUTEX) {
        tline_put("K %ld %lld %lld %lld %llu mutex %llx %llu %llu %lld %llx\n", tline_tid(), (long long)lo,
                  (long long)mid, (long long)hi, (unsigned long long)t->id, (unsigned long long)what,
                  (unsigned long long)t->block_owner, (unsigned long long)t->wake_id, (long long)t->signal_ns,
                  (unsigned long long)t->wake_lr);
        return;
    }
    tline_put("K %ld %lld %lld %lld %llu %s %llx\n", tline_tid(), (long long)lo, (long long)mid, (long long)hi,
              t ? (unsigned long long)t->id : 0ull, kinds[k], (unsigned long long)what);
}

static void tline_block_hook(int64_t lo, int64_t mid, int64_t hi) { nvn_vk_tline_block(lo, mid, hi); }

/**
 * @brief RELIFT_NVN_AB=<setting>[+<setting>...]:<N>: an A/B of replay settings inside one run. The settings (names
 * nvn_flag reads, with or without RELIFT_NVN_, joined by +, flipped together as one arm) are off for N presents, then
 * on for N, and so on, flipped at the present on the thread
 * that replays, so each present's commands run with one arm. The blocks come in pairs (one block of each arm); the
 * order inside a pair is random (a fixed xorshift sequence, RELIFT_NVN_AB_SEED=<n> to change it), so work that repeats
 * every 2N presents (the game's own periodic work) lands in either arm with equal odds and drift does not push one arm
 * the same way in every pair. RELIFT_NVN_AB_ORDER=fixed keeps off-then-on in every pair (the old, biased order, for the
 * tests). Per present the replay time, its thread's CPU time and
 * the commands are summed by arm; the rate line logs the arms, and RELIFT_NVN_AB_CSV=<path> gets one row per present.
 */
static struct {
    char name[128];
    uint32_t every;
    int on;
    uint64_t run_ns, cpu_ns, cmds;
    uint64_t last_run, last_cpu, last_cmds;
    uint64_t sum_run[2], sum_cpu[2], sum_cmds[2], n[2];
    /** @brief CPU reads of guest memory that a batch held (nvn_vk_reading_guest), and their count at the last present. */
    uint64_t read_waits, last_read_waits, last_engaged;
    /** @brief Program keys at draws read from guest code (nvn_set_key_count 1), and their count at the last present. */
    uint64_t code_reads, last_code_reads;
    /** @brief The last present's host time and the frame times (present to present) summed by arm. */
    int64_t last_present;
    uint64_t sum_frame[2];
    FILE *csv;
    /** @brief The block being run (pair = blk / 2), its presents left, the pair's first arm and the order's state. */
    uint32_t blk, left;
    int first;
    bool fixed;
    uint64_t rng;
} ab = { .on = -1 };

/** @brief The next bit of the order's xorshift64* sequence. */
static int ab_coin(void)
{
    ab.rng ^= ab.rng >> 12;
    ab.rng ^= ab.rng << 25;
    ab.rng ^= ab.rng >> 27;
    return (int)((ab.rng * 0x2545f4914f6cdd1dull) >> 63);
}

int nvn_ab_arm;

static void ab_init(void)
{
    static char seen[128];
    const char *v = getenv("RELIFT_NVN_AB");
    if (ab.on >= 0 && !strncmp(seen, v ? v : "", sizeof seen))
        return;
    snprintf(seen, sizeof seen, "%s", v ? v : "");
    ab.on = 0;
    __atomic_store_n(&nvn_ab_arm, 0, __ATOMIC_RELAXED);
    ab.blk = 0;
    const char *ord = getenv("RELIFT_NVN_AB_ORDER");
    ab.fixed = ord && !strcmp(ord, "fixed");
    const char *seed = getenv("RELIFT_NVN_AB_SEED");
    ab.rng = 0x9e3779b97f4a7c15ull ^ (seed ? strtoull(seed, NULL, 0) * 0xbf58476d1ce4e5b9ull : 0);
    const char *colon = v ? strchr(v, ':') : NULL;
    if (!v || !colon || colon == v)
        return;
    size_t len = (size_t)(colon - v);
    if (len >= sizeof ab.name)
        return;
    memcpy(ab.name, v, len);
    ab.name[len] = 0;
    ab.every = (uint32_t)atoi(colon + 1);
    if (!ab.every)
        ab.every = 1;
    ab.left = ab.every;
    ab.first = ab.fixed ? 0 : ab_coin();
    __atomic_store_n(&nvn_ab_arm, ab.first, __ATOMIC_RELAXED);
    const char *path = getenv("RELIFT_NVN_AB_CSV");
    if (!ab.csv && path && *path && (ab.csv = fopen(path, "w")))
        fprintf(ab.csv, "present,arm,replay_us,cpu_us,commands,frame_us,read_waits,code_reads,engaged,sweeps,named,sync_us,unknown_refills,upload_us,uploads,upload_mib,blk,getters,draws,fixed_builds,decodes,check_mismatches,alias_writes,alias_device,alias_uploads,alias_device_bytes,alias_bytes\n");
    ab.on = 1;
    rl_log(RL_LOG_INFO, "nvn", "A/B of %s: off and on in turn every %u presents", ab.name, ab.every);
}

/** @brief Whether setting name is one of the A/B's settings (each with or without RELIFT_NVN_). */
static bool ab_names(const char *name)
{
    const char *bare = strncmp(name, "RELIFT_NVN_", 11) ? name : name + 11;
    for (const char *t = ab.name; *t;) {
        size_t n = strcspn(t, "+");
        const char *u = strncmp(t, "RELIFT_NVN_", 11) || n < 11 ? t : t + 11;
        size_t m = n - (size_t)(u - t);
        if (strlen(bare) == m && !strncmp(bare, u, m))
            return true;
        t += n + (t[n] == '+');
    }
    return false;
}

/** @brief Things the A/B's setting did, counted by its code (the CSV's engaged column, per present). */
uint64_t nvn_ab_engaged;

uint64_t nvn_vk_image_upload_bytes;
/** @brief Per-present counters of the CSV (diffed at each present): 0 sweeps, 1 named syncs, 2 sync ns, 3 unknown-hash refills, 4 upload ns, 5 uploads, 6 new alias write-backs, 7 device refills. */
uint64_t nvn_ab_ctr[8];
/** @brief Successful alias fills and their logical destination bytes, not measured bus traffic. */
static uint64_t alias_uploads, alias_device_bytes, alias_bytes;

nvn_s1_counts nvn_s1;

static void s1_snap(nvn_s1_counts *o)
{
    o->getters = __atomic_load_n(&nvn_s1.getters, __ATOMIC_RELAXED);
    o->draws = __atomic_load_n(&nvn_s1.draws, __ATOMIC_RELAXED);
    o->dilation_clamped = __atomic_load_n(&nvn_s1.dilation_clamped, __ATOMIC_RELAXED);
    o->conservative_fallback = __atomic_load_n(&nvn_s1.conservative_fallback, __ATOMIC_RELAXED);
    o->fixed = __atomic_load_n(&nvn_s1.fixed, __ATOMIC_RELAXED);
    o->decodes = __atomic_load_n(&nvn_s1.decodes, __ATOMIC_RELAXED);
    o->mismatches = __atomic_load_n(&nvn_s1.mismatches, __ATOMIC_RELAXED);
    o->key_mismatches = __atomic_load_n(&nvn_s1.key_mismatches, __ATOMIC_RELAXED);
}

/** @brief Serializes the first reads of the flags' A/B arms (ab_init), which any replaying thread may make. */
static pthread_mutex_t flag_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t flag_slow_calls;

uint64_t nvn_flag_slow_calls(void) { return __atomic_load_n(&flag_slow_calls, __ATOMIC_RELAXED); }

int nvn_flag_slow(const char *name, int *cache, int8_t *is_ab, bool default_on)
{
    if (!rc_cur)
        __atomic_add_fetch(&flag_slow_calls, 1, __ATOMIC_RELAXED);
    /* Each flag is read once and kept; any thread that replays may be the first to ask, and all keep the same value. */
    int c = __atomic_load_n(cache, __ATOMIC_RELAXED);
    if (__builtin_expect(c < 0, 0)) {
        const char *v = getenv(name);
        c = !v || !*v ? default_on : !strcmp(v, "0") ? 0 : !strcmp(v, "check") ? 2 : 1;
        if (!rc_cur)
            __atomic_store_n(cache, c, __ATOMIC_RELAXED);
    }
    int8_t a = __atomic_load_n(is_ab, __ATOMIC_ACQUIRE);
    if (__builtin_expect(a < 0, 0)) {
        pthread_mutex_lock(&flag_mu);
        if (!rc_cur)
            ab_init();
        a = ab.on > 0 && ab_names(name);
        if (!rc_cur)
            __atomic_store_n(is_ab, a, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&flag_mu);
    }
    return a ? __atomic_load_n(&nvn_ab_arm, __ATOMIC_RELAXED) : c;
}

int nvn_trim_mode(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_TRIM", &on, &is_ab);
}

/** @brief Ends present n's sample for the arm it ran with, and flips the arm every ab.every presents. */
/** @brief Program keys at draws by kind (nvn_set_key_count), and their counts at the last per-present line. */
static uint64_t set_key_counts[3], set_key_last[3];

void nvn_set_key_count(int what)
{
    nvn_stat_add(&set_key_counts[what], 1);
    if (what == 1)
        nvn_stat_add(&ab.code_reads, 1);
}

uint64_t nvn_set_key_counted(int what) { return __atomic_load_n(&set_key_counts[what], __ATOMIC_RELAXED); }

/** @brief Every 300 presents, the program keys per present by where they came from. */
static void set_key_report(uint64_t n)
{
    if (n % 300 || (!nvn_set_key_on() && ab.on <= 0))
        return;
    double f[3];
    for (int i = 0; i < 3; i++) {
        uint64_t c = __atomic_load_n(&set_key_counts[i], __ATOMIC_RELAXED);
        f[i] = (double)(c - set_key_last[i]) / 300;
        set_key_last[i] = c;
    }
    rl_log(RL_LOG_INFO, "nvn", "program keys per present: from SetShaders %.1f, read from guest %.1f, waits %.2f", f[0],
           f[1], f[2]);
}

int nvn_ab_arm_now(void) { return ab.on > 0 ? __atomic_load_n(&nvn_ab_arm, __ATOMIC_RELAXED) : -1; }

static void range_report(uint64_t presents);
static void par_report(uint64_t presents);
void nvn_ab_present(uint64_t n)
{
    range_report(n);
    par_report(n);
    pthread_mutex_lock(&flag_mu);
    ab_init();
    pthread_mutex_unlock(&flag_mu);
    set_key_report(n);
    nvn_rec_report(n);
    if (ab.on <= 0)
        return;
    int a = __atomic_load_n(&nvn_ab_arm, __ATOMIC_RELAXED);
    uint64_t run = ab.run_ns - ab.last_run, cpu = ab.cpu_ns - ab.last_cpu, cmds = ab.cmds - ab.last_cmds;
    ab.last_run = ab.run_ns;
    ab.last_cpu = ab.cpu_ns;
    ab.last_cmds = ab.cmds;
    ab.sum_run[a] += run;
    ab.sum_cpu[a] += cpu;
    ab.sum_cmds[a] += cmds;
    ab.n[a]++;
    int64_t now = now_ns();
    uint64_t frame = ab.last_present ? (uint64_t)(now - ab.last_present) : 0;
    ab.last_present = now;
    ab.sum_frame[a] += frame;
    uint64_t rw = __atomic_load_n(&ab.read_waits, __ATOMIC_RELAXED), reads = rw - ab.last_read_waits;
    ab.last_read_waits = rw;
    uint64_t cr = __atomic_load_n(&ab.code_reads, __ATOMIC_RELAXED), creads = cr - ab.last_code_reads;
    ab.last_code_reads = cr;
    uint64_t eng = __atomic_load_n(&nvn_ab_engaged, __ATOMIC_RELAXED), engaged = eng - ab.last_engaged;
    ab.last_engaged = eng;
    static uint64_t last_ctr[8], last_bytes;
    uint64_t dc[8];
    for (int i = 0; i < 8; i++) {
        uint64_t c = __atomic_load_n(&nvn_ab_ctr[i], __ATOMIC_RELAXED);
        dc[i] = c - last_ctr[i];
        last_ctr[i] = c;
    }
    uint64_t ub = nvn_vk_image_upload_bytes - last_bytes;
    last_bytes = nvn_vk_image_upload_bytes;
    static nvn_s1_counts s1_last;
    nvn_s1_counts s1_now;
    s1_snap(&s1_now);
    if (ab.csv)
        fprintf(ab.csv, "%llu,%d,%.1f,%.1f,%llu,%.1f,%llu,%llu,%llu,%llu,%llu,%.1f,%llu,%.1f,%llu,%.3f,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", (unsigned long long)n, a, run / 1e3, cpu / 1e3,
                (unsigned long long)cmds, frame / 1e3, (unsigned long long)reads, (unsigned long long)creads,
                (unsigned long long)engaged, (unsigned long long)dc[0], (unsigned long long)dc[1], dc[2] / 1e3,
                (unsigned long long)dc[3], dc[4] / 1e3, (unsigned long long)dc[5], ub / 1048576.0, ab.blk,
                (unsigned long long)(s1_now.getters - s1_last.getters), (unsigned long long)(s1_now.draws - s1_last.draws),
                (unsigned long long)(s1_now.fixed - s1_last.fixed), (unsigned long long)(s1_now.decodes - s1_last.decodes),
                (unsigned long long)(s1_now.mismatches + s1_now.key_mismatches - s1_last.mismatches -
                                     s1_last.key_mismatches),
                (unsigned long long)dc[6], (unsigned long long)dc[7], (unsigned long long)alias_uploads,
                (unsigned long long)alias_device_bytes, (unsigned long long)alias_bytes);
    alias_uploads = alias_device_bytes = alias_bytes = 0;
    s1_last = s1_now;
    if (--ab.left == 0) {
        ab.left = ab.every;
        ab.blk++;
        if (!(ab.blk & 1))
            ab.first = ab.fixed ? 0 : ab_coin();
        __atomic_store_n(&nvn_ab_arm, (ab.blk & 1) ? !ab.first : ab.first, __ATOMIC_RELAXED);
    }
}

/** @brief Logs the arms' means since the last line. */
static void ab_report(void)
{
    if (ab.on <= 0 || !(ab.n[0] + ab.n[1]))
        return;
    double m[2][4];
    for (int a = 0; a < 2; a++) {
        double k = ab.n[a] ? (double)ab.n[a] : 1;
        m[a][3] = ab.sum_frame[a] / 1e6 / k;
        m[a][0] = ab.sum_run[a] / 1e6 / k;
        m[a][1] = ab.sum_cpu[a] / 1e6 / k;
        m[a][2] = ab.sum_cmds[a] ? (double)ab.sum_run[a] / 1e3 / (double)ab.sum_cmds[a] : 0;
    }
    rl_log(RL_LOG_INFO, "nvn",
           "A/B %s per present: off %.2f ms replay, %.2f ms cpu, %.3f us/command, frame %.2f ms (%llu presents); on "
           "%.2f ms, %.2f ms, %.3f us/command, frame %.2f ms (%llu presents)",
           ab.name, m[0][0], m[0][1], m[0][2], m[0][3], (unsigned long long)ab.n[0], m[1][0], m[1][1], m[1][2],
           m[1][3], (unsigned long long)ab.n[1]);
    if (ab.csv)
        fflush(ab.csv);
    memset(ab.sum_run, 0, sizeof ab.sum_run);
    memset(ab.sum_cpu, 0, sizeof ab.sum_cpu);
    memset(ab.sum_cmds, 0, sizeof ab.sum_cmds);
    memset(ab.sum_frame, 0, sizeof ab.sum_frame);
    memset(ab.n, 0, sizeof ab.n);
}


/** @brief Where the guest thread's time went, summed between two rate lines (nanoseconds and counts). */
static struct {
    uint64_t run_ns, wait_ns, submit_ns, flushes, runs, upload_ns, uploads, gpu_ns;
    /** @brief Replay of every kind (submits, queue syncs, pumps), its time waiting for the device, and commands replayed. */
    uint64_t replay_ns, replay_wait_ns, cmds;
    /** @brief Replay's own thread CPU time and the page faults it took (minor, major). */
    uint64_t run_cpu_ns, run_minflt, run_majflt;
    /** @brief Batches that may write guest memory anywhere: by a program that stores through built addresses, by
     * more ranges than could be kept, or a device that cannot update unused descriptors. */
    uint64_t all_store, all_ranges, all_device;
    /** @brief Batches whose storing programs all marked pages and could reach only mirrors (nvn_vk_mark_store). */
    uint64_t marked_store;
    /** @brief CPU reads that waited for a batch only for its page bitmap, and that skipped a readback (as counted by
     * nvn_vk_mark_reads). */
    uint64_t mark_waited, mark_skipped;
} tm;

/** @brief tm.mark_waited and tm.mark_skipped since start (tm is cleared at every present). */
static uint64_t g_mark_waited, g_mark_skipped;

/** @brief Nanoseconds blocked in device fence waits (wait_slot) since start, for RELIFT_NVN_KIND_STATS. */
static uint64_t fence_wait_total;

/** @brief Per-present costs for the frame trace's T, X and Y lines (stats.trace): uploads from guest bytes and write-backs to them. */
static struct {
    uint64_t upload_ns, upload_bytes, wb_ns;
    uint32_t uploads, wbs, gpu_alias;
} ppc;

/**
 * @brief Two timestamps around each submit: the device's busy time per frame. None on a device that runs on the host
 * CPU: lavapipe's vkGetQueryPoolResults waits for the whole device to go idle, so a slot's wait (wait_slot) that read
 * them would wait for every later batch, also one held until the caller's own later step.
 */
static struct {
    VkQueryPool pool;
    double period_ns;
    bool failed;
} gpu_ts;

/** @brief Submits si to the guest queue with g.fence, under the core's queue lock when the presenter shares the queue. */
static void submit_drain(void);
static VkResult guest_submit(const VkSubmitInfo *si)
{
    rl_vkdev_guest_queue_lock();
    VkResult r = rl_vkdev_result(VK(vkQueueSubmit)(g.queue, 1, si, g.fence));
    rl_vkdev_guest_queue_unlock();
    return r;
}

/**
 * @brief The submit thread: batches the game's thread recorded are handed to the queue here, in order, so the game's
 * thread does not wait in vkQueueSubmit (Turnip on kgsl blocks there for milliseconds per batch). The console's
 * submit queues the work and returns. Waits stay exact: a fence or timeline value of a batch not yet handed over is
 * simply not signaled yet, and a present that makes the presenter's GPU work wait on a value first waits until that
 * value's batch is on the queue (submit_handed_to), so no submit on the queue waits for one behind it.
 */
#define SUBMIT_JOBS 16u
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    struct submit_job {
        VkCommandBuffer cb;
        VkFence fence;
        /** @brief The timeline value the batch signals on the GPU, or the host after its fence (retire); 0 for none. */
        uint64_t signal, retire;
        uint32_t slot;
    } q[SUBMIT_JOBS];
    uint32_t head, tail;
    uint64_t handed_value;
    VkResult result[NVN_SLOTS];
    bool waiting[NVN_SLOTS];
    bool on, started;
    VkResult err;
} sth;

static void tl_retire(VkFence f, uint64_t v);

static void *submit_main(void *arg)
{
    rl_thread_name("relift-submit");
    (void)arg;
    pthread_mutex_lock(&sth.mu);
    for (;;) {
        while (sth.head == sth.tail)
            pthread_cond_wait(&sth.cv, &sth.mu);
        struct submit_job j = sth.q[sth.head % SUBMIT_JOBS];
        pthread_mutex_unlock(&sth.mu);
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &j.cb };
        VkTimelineSemaphoreSubmitInfo tsi = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                              .signalSemaphoreValueCount = 1,
                                              .pSignalSemaphoreValues = &j.signal };
        if (j.signal) {
            si.pNext = &tsi;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &g.timeline;
        }
        si.pNext = nvn_gpucount_submit_next(si.pNext);
        rl_vkdev_guest_queue_lock();
        nvn_gpuprof_entered(j.slot);
        VkResult vr = rl_vkdev_result(VK(vkQueueSubmit)(g.queue, 1, &si, j.fence));
        rl_vkdev_guest_queue_unlock();
        nvn_gpuprof_handed(j.slot);
        if (vr == VK_SUCCESS && j.retire)
            tl_retire(j.fence, j.retire);
        pthread_mutex_lock(&sth.mu);
        if (vr != VK_SUCCESS && sth.err == VK_SUCCESS) {
            sth.err = vr;
            rl_log(RL_LOG_ERROR, "nvn", "the host device refused a submit on the submit thread (%d)", (int)vr);
        }
        if (vr == VK_SUCCESS && (j.signal || j.retire))
            sth.handed_value = j.signal ? j.signal : j.retire;
        do {
            uint32_t slot = sth.q[sth.head++ % SUBMIT_JOBS].slot;
            sth.result[slot] = vr;
            sth.waiting[slot] = false;
        } while (vr != VK_SUCCESS && sth.head != sth.tail);
        pthread_cond_broadcast(&sth.cv);
    }
    return NULL;
}

/** @brief Whether batches go through the submit thread: on by default on Android; RELIFT_NVN_SUBMIT_THREAD=0 or 1. */
static bool submit_threaded(void)
{
    if (!sth.started) {
        sth.started = true;
        pthread_mutex_init(&sth.mu, NULL);
        pthread_cond_init(&sth.cv, NULL);
        const char *e = getenv("RELIFT_NVN_SUBMIT_THREAD");
#if defined(__ANDROID__)
        /* On Qualcomm's proprietary driver a wait begun before the submit thread hands over the fence can
         * stick in the first mirror upload. Submit on the recording thread there; Turnip still overlaps submits. */
        VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
        VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
        sth.on = e && (*e == '0' || *e == '1') ? *e == '1' : p12.driverID != VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
#else
        sth.on = e && *e == '1';
#endif
        pthread_t th;
        if (sth.on && pthread_create(&th, NULL, submit_main, NULL) != 0)
            sth.on = false;
        else if (sth.on)
            pthread_detach(th);
        if (sth.on)
            rl_log(RL_LOG_INFO, "nvn", "batches are handed to the queue by a submit thread");
    }
    return sth.on;
}

/**
 * @brief Hands the batch in cb to the submit thread; it signals fence and, when signal is not 0, the timeline value.
 * When retire is not 0 the host signals that value once fence signals.
 */
static VkResult submit_queue(VkCommandBuffer cb, VkFence fence, uint64_t signal, uint64_t retire, uint32_t slot)
{
    pthread_mutex_lock(&sth.mu);
    while (sth.tail - sth.head == SUBMIT_JOBS)
        pthread_cond_wait(&sth.cv, &sth.mu);
    VkResult vr = sth.err;
    if (vr == VK_SUCCESS) {
        sth.waiting[slot] = true;
        sth.q[sth.tail++ % SUBMIT_JOBS] = (struct submit_job){ cb, fence, signal, retire, slot };
        pthread_cond_broadcast(&sth.cv);
    }
    pthread_mutex_unlock(&sth.mu);
    return vr;
}

void nvn_vk_wait_idle(void)
{
    int64_t t0 = nvn_why_on() ? rl_clock_ns() : 0;
    submit_drain();
    rl_vkdev_wait_idle(rl_vkdev());
    nvn_vk_late_drain();
    if (t0)
        nvn_why_wait("device-idle", rl_clock_ns() - t0, 0, NULL);
}

/** @brief Waits until the batch that signals timeline value v is on the queue. */
static bool submit_handed_to(uint64_t v)
{
    if (!sth.on)
        return true;
    pthread_mutex_lock(&sth.mu);
    while (sth.handed_value < v && sth.head != sth.tail)
        pthread_cond_wait(&sth.cv, &sth.mu);
    bool accepted = sth.handed_value >= v;
    pthread_mutex_unlock(&sth.mu);
    return accepted;
}

static VkResult submit_result(uint32_t slot)
{
    if (!sth.on)
        return VK_SUCCESS;
    pthread_mutex_lock(&sth.mu);
    while (sth.waiting[slot])
        pthread_cond_wait(&sth.cv, &sth.mu);
    VkResult vr = sth.result[slot];
    pthread_mutex_unlock(&sth.mu);
    return vr;
}

/**
 * @brief Who signals the guest timeline (g.timeline): the batches on the GPU, or the host once each batch's fence
 * signals.
 *
 * Mesa's emulated timelines (Turnip on kgsl) free finished points on every timeline signal in vkQueueSubmit by asking
 * each older point with a zero timeout; Mesa before 26.3.0 (commit e984ef294) hands that zero to kgsl's
 * WAITTIMESTAMP, which takes it as a forever wait. Every timeline-signaling submit then waits for the GPU to finish
 * the batches before it, so the CPU and the GPU never overlap. There the batches signal only their fences and the
 * retire thread waits for each fence in order and signals the same value from the host: every waiter (reports,
 * pacing, the presenter) sees the same values, never before the batch's fence.
 *
 * Which one is a fact of the driver, found by tl_probe on a thread at bring-up: a batch held on a host-signaled semaphore
 * signals a probe timeline, and a second signal of it is submitted; when that submit does not return while the first
 * is held, timeline signals wait for the GPU. Until the probe ends the host signals; it moves to the GPU only when no
 * host signal is still to come, so the values stay in order. RELIFT_NVN_TIMELINE_SIGNAL=gpu or host sets it.
 */
enum { TL_UNKNOWN, TL_GPU, TL_HOST };
#define RETIRE_JOBS 64u
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    struct {
        VkFence fence;
        uint64_t value;
    } q[RETIRE_JOBS];
    uint32_t head, tail;
    /** @brief The last value the host signaled. */
    uint64_t reached;
    /** @brief The signaler in use (TL_GPU or TL_HOST) and the probe's finding (TL_UNKNOWN until it ends). */
    int mode, found;
    /** @brief The probe's submit-to-return time of the second signal, in nanoseconds (-1 when it did not return). */
    int64_t probe_ns;
} tl = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, { { 0 } }, 0, 0, 0, TL_HOST, TL_UNKNOWN, 0 };

static void *retire_main(void *arg)
{
    rl_thread_name("relift-retire");
    (void)arg;
    pthread_mutex_lock(&tl.mu);
    for (;;) {
        while (tl.head == tl.tail)
            pthread_cond_wait(&tl.cv, &tl.mu);
        VkFence f = tl.q[tl.head % RETIRE_JOBS].fence;
        uint64_t v = tl.q[tl.head % RETIRE_JOBS].value;
        pthread_mutex_unlock(&tl.mu);
        /* A failed wait (a lost device) still signals, so no waiter waits forever; the fence's owner reports it. */
        (void)rl_vkdev_result(VK(vkWaitForFences)(g.dev, 1, &f, VK_TRUE, UINT64_MAX));
        VkSemaphoreSignalInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = g.timeline, .value = v };
        VkResult vr = VK(vkSignalSemaphore)(g.dev, &si);
        if (vr != VK_SUCCESS)
            rl_log(RL_LOG_ERROR, "nvn", "the host could not signal timeline value %llu (%d)", (unsigned long long)v,
                   (int)vr);
        pthread_mutex_lock(&tl.mu);
        tl.reached = v;
        tl.head++;
        pthread_cond_broadcast(&tl.cv);
    }
    return NULL;
}

/**
 * @brief Whether the next batch signals the timeline on the GPU: the probe found that harmless and no host signal is
 * still to come. Called by the thread that records batches, before it numbers one.
 */
static bool tl_gpu(void)
{
    if (__atomic_load_n(&tl.mode, __ATOMIC_ACQUIRE) == TL_GPU)
        return true;
    if (__atomic_load_n(&tl.found, __ATOMIC_ACQUIRE) != TL_GPU)
        return false;
    pthread_mutex_lock(&tl.mu);
    bool idle = tl.head == tl.tail;
    if (idle)
        __atomic_store_n(&tl.mode, TL_GPU, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&tl.mu);
    if (idle)
        rl_log(RL_LOG_INFO, "nvn", "batches signal the timeline on the GPU from value %llu",
               (unsigned long long)g.timeline_value + 1);
    return idle;
}

/** @brief Has the retire thread signal value v once fence f signals; f's batch is already on the queue. */
static void tl_retire(VkFence f, uint64_t v)
{
    pthread_mutex_lock(&tl.mu);
    while (tl.tail - tl.head == RETIRE_JOBS)
        pthread_cond_wait(&tl.cv, &tl.mu);
    tl.q[tl.tail % RETIRE_JOBS].fence = f;
    tl.q[tl.tail % RETIRE_JOBS].value = v;
    tl.tail++;
    pthread_cond_broadcast(&tl.cv);
    pthread_mutex_unlock(&tl.mu);
}

/**
 * @brief Waits until the host signaled value v, a value it signals; the batch's fence may be reset only after this,
 * as the retire thread waits on it.
 */
static void tl_retired(uint64_t v)
{
    pthread_mutex_lock(&tl.mu);
    while (tl.reached < v)
        pthread_cond_wait(&tl.cv, &tl.mu);
    pthread_mutex_unlock(&tl.mu);
}

static struct {
    VkQueue queue;
    VkSemaphore sem;
    bool done;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} tlp = { NULL, NULL, false, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

/** @brief The probe's second submit: a signal of value 2 with no work. */
static void *tl_probe_signal(void *arg)
{
    rl_thread_name("relift-signal");
    (void)arg;
    uint64_t two = 2;
    VkTimelineSemaphoreSubmitInfo tsi = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                          .signalSemaphoreValueCount = 1,
                                          .pSignalSemaphoreValues = &two };
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tsi, .signalSemaphoreCount = 1,
                        .pSignalSemaphores = &tlp.sem };
    rl_vkdev_guest_queue_lock();
    (void)rl_vkdev_result(VK(vkQueueSubmit)(tlp.queue, 1, &si, NULL));
    rl_vkdev_guest_queue_unlock();
    pthread_mutex_lock(&tlp.mu);
    tlp.done = true;
    pthread_cond_broadcast(&tlp.cv);
    pthread_mutex_unlock(&tlp.mu);
    return NULL;
}

/** @brief How long the probe holds its first batch for the second submit to return: far above a submit's cost. */
#define TL_PROBE_NS 10000000ll

/** @brief Lets the probe's held batch go: signals the semaphore it waits on (legal while the batch is pending). */
static void tl_probe_release(VkSemaphore hold)
{
    VkSemaphoreSignalInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = hold, .value = 1 };
    VK(vkSignalSemaphore)(g.dev, &si);
}

/**
 * @brief Finds whether a timeline signal waits for the GPU (see tl), from its own two timeline semaphores. The held
 * batch waits on a timeline semaphore the host signals: a command buffer waiting on a host-set event while it is
 * pending is invalid usage (VUID-vkSetEvent-event-09543), and under GPU contention the NVIDIA driver faulted on it
 * (Xid 13 and 32).
 */
/**
 * @brief Whether the timeline probe may still submit: set by tl_start before it starts the probe thread, cleared by
 * the probe at its one exit, after it joined its signal thread (tl_probe_signal), and by tl_start when the thread
 * does not start. Tests read it (nvn_vk_test_probe_done) before they replace the queue's submit entry.
 */
static bool tl_probing;

static void *tl_probe(void *arg)
{
    rl_thread_name("relift-probe");
    (void)arg;
    int found = TL_HOST;
    VkSemaphore hold = NULL;
    VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
    tlp.queue = g.queue;
    if (VK(vkCreateSemaphore)(g.dev, &sci, NULL, &tlp.sem) != VK_SUCCESS ||
        VK(vkCreateSemaphore)(g.dev, &sci, NULL, &hold) != VK_SUCCESS)
        goto out;
    uint64_t one = 1, wait_one = 1;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo tsi = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                          .waitSemaphoreValueCount = 1,
                                          .pWaitSemaphoreValues = &wait_one,
                                          .signalSemaphoreValueCount = 1,
                                          .pSignalSemaphoreValues = &one };
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tsi, .waitSemaphoreCount = 1,
                        .pWaitSemaphores = &hold, .pWaitDstStageMask = &stage, .signalSemaphoreCount = 1,
                        .pSignalSemaphores = &tlp.sem };
    rl_vkdev_guest_queue_lock();
    VkResult vr = rl_vkdev_result(VK(vkQueueSubmit)(tlp.queue, 1, &si, NULL));
    rl_vkdev_guest_queue_unlock();
    if (vr != VK_SUCCESS) {
        tl_probe_release(hold);
        goto out;
    }
    int64_t t0 = now_ns();
    pthread_t th;
    if (pthread_create(&th, NULL, tl_probe_signal, NULL) != 0) {
        tl_probe_release(hold);
        uint64_t v = 1;
        VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                                   .pSemaphores = &tlp.sem, .pValues = &v };
        rl_vkdev_result(VK(vkWaitSemaphores)(g.dev, &wi, UINT64_MAX));
        goto out;
    }
    struct timespec dl;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_nsec += TL_PROBE_NS;
    dl.tv_sec += dl.tv_nsec / 1000000000l;
    dl.tv_nsec %= 1000000000l;
    pthread_mutex_lock(&tlp.mu);
    while (!tlp.done && pthread_cond_timedwait(&tlp.cv, &tlp.mu, &dl) == 0)
        ;
    bool returned = tlp.done;
    pthread_mutex_unlock(&tlp.mu);
    tl.probe_ns = returned ? now_ns() - t0 : -1;
    tl_probe_release(hold);
    pthread_join(th, NULL);
    uint64_t two = 2;
    VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                               .pSemaphores = &tlp.sem, .pValues = &two };
    rl_vkdev_result(VK(vkWaitSemaphores)(g.dev, &wi, UINT64_MAX));
    found = returned ? TL_GPU : TL_HOST;
out:
    if (hold)
        VK(vkDestroySemaphore)(g.dev, hold, NULL);
    if (tlp.sem)
        VK(vkDestroySemaphore)(g.dev, tlp.sem, NULL);
    if (found == TL_GPU)
        rl_log(RL_LOG_INFO, "nvn", "a timeline signal does not wait for the GPU (submit returned in %.2f ms)",
               (double)tl.probe_ns / 1e6);
    else
        rl_log(RL_LOG_INFO, "nvn",
               "a timeline signal waits for the GPU's older batches (the driver's emulated timeline): the host signals "
               "the timeline after each batch's fence");
    __atomic_store_n(&tl.found, found, __ATOMIC_RELEASE);
    __atomic_store_n(&tl_probing, false, __ATOMIC_RELEASE);
    return NULL;
}

/** @brief Starts the retire thread; false (logged) when it cannot, and then the batches signal the timeline. */
static bool tl_start_retire(void)
{
    pthread_t th;
    if (pthread_create(&th, NULL, retire_main, NULL) != 0) {
        rl_log(RL_LOG_ERROR, "nvn", "no retire thread: the batches signal the timeline themselves");
        tl.found = tl.mode = TL_GPU;
        return false;
    }
    pthread_detach(th);
    return true;
}

/* Turnip advertises VK_EXT_physical_device_drm on its DRM backend only. Use the physical device's
 * extension list, not filesystem access in a sandbox or just the extensions enabled on the device. */
static bool tl_no_drm, tile_replay_limit;

bool nvn_vk_timeline_needs_fences(uint32_t driver, uint32_t version, bool kgsl)
{
    /* Mesa encodes its Vulkan driver version as major:10, minor:10, patch:12. Before 26.3 a zero-timeout
     * syncobj poll from timeline GC can block on KGSL. The two-submit probe misses this when the driver
     * defers both submits until the host releases the first one. */
    return kgsl && driver == VK_DRIVER_ID_MESA_TURNIP && version < ((26u << 22) | (3u << 12));
}

/**
 * @brief Returns TL_HOST for old Turnip on KGSL, TL_GPU on known desktop drivers and TL_UNKNOWN to probe.
 * Holding a batch pending during the probe faulted NVIDIA's driver under contention (Xid 13 and 32),
 * so it does not run where the answer is known.
 */
static int tl_driver_mode(void)
{
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
#if defined(__ANDROID__)
    if (nvn_vk_timeline_needs_fences(p12.driverID, pp.properties.driverVersion, tl_no_drm))
        return TL_HOST;
#endif
    switch (p12.driverID) {
    case VK_DRIVER_ID_AMD_PROPRIETARY:
    case VK_DRIVER_ID_AMD_OPEN_SOURCE:
    case VK_DRIVER_ID_MESA_RADV:
    case VK_DRIVER_ID_NVIDIA_PROPRIETARY:
    case VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS:
    case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA:
    case VK_DRIVER_ID_MESA_NVK:
        return TL_GPU;
    default:
        return TL_UNKNOWN;
    }
}

static void bring_up(void);

/** @brief Test override for nvn_vk_import_revalidates: -1 asks the driver, 0 or 1 forces the answer. */
static int g_import_revalidates_force = -1;

void nvn_import_revalidates_force(int on)
{
    g_import_revalidates_force = on;
}

/**
 * @brief Whether the kernel driver revalidates every host-pointer (userptr) import on each submit (amdgpu: RADV and
 * AMD's open driver put every BO in every CS), so the submit call grows with the number of live imports. The kept
 * import bound (RELIFT_NVN_KEPT_MAX) is on by default only where this holds; NVIDIA keeps today's behaviour.
 */
/** @brief A test's choice for import_watched (-1: none). */
static int g_import_watch_force = -1;

void nvn_import_watch_force(int on) { g_import_watch_force = on; }

/**
 * @brief Whether a new host-pointer import's pages are watched by write marks (nvn_watch_import): on a host whose driver
 * checks them for write access at every submission (nvn_vk_import_revalidates), else they keep fault-protected watches.
 */
static bool import_watched(void)
{
    return g_import_watch_force >= 0 ? g_import_watch_force != 0 : nvn_vk_import_revalidates();
}

bool nvn_vk_import_revalidates(void)
{
    if (g_import_revalidates_force < 0)
        pthread_once(&g.once, bring_up);
    return nvn_vk_import_revalidates_now();
}

bool nvn_vk_import_revalidates_now(void)
{
    if (g_import_revalidates_force >= 0)
        return g_import_revalidates_force != 0;
    if (!g.ok || !g.phys)
        return false;
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
    return p12.driverID == VK_DRIVER_ID_MESA_RADV || p12.driverID == VK_DRIVER_ID_AMD_OPEN_SOURCE;
}


/** @brief Sets who signals the timeline from RELIFT_NVN_TIMELINE_SIGNAL, else starts the probe; at bring-up. */
static void tl_start(void)
{
    const char *e = getenv("RELIFT_NVN_TIMELINE_SIGNAL");
    if (!tl_start_retire())
        return;
    if (e && (!strcmp(e, "gpu") || !strcmp(e, "host"))) {
        tl.found = tl.mode = !strcmp(e, "gpu") ? TL_GPU : TL_HOST;
        rl_log(RL_LOG_INFO, "nvn", "the timeline is signaled by the %s (RELIFT_NVN_TIMELINE_SIGNAL)", e);
        return;
    }
    int mode = tl_driver_mode();
    if (mode == TL_HOST) {
        tl.found = tl.mode = TL_HOST;
        rl_log(RL_LOG_INFO, "nvn", "the host signals the timeline after each fence (Turnip on KGSL before Mesa 26.3)");
        return;
    }
    if (mode == TL_GPU) {
        tl.found = tl.mode = TL_GPU;
        rl_log(RL_LOG_INFO, "nvn", "the timeline is signaled by the GPU (a desktop driver: no probe)");
        return;
    }
    pthread_t th;
    __atomic_store_n(&tl_probing, true, __ATOMIC_RELEASE);
    if (pthread_create(&th, NULL, tl_probe, NULL) == 0) {
        pthread_detach(th);
    } else {
        tl.found = TL_HOST;
        __atomic_store_n(&tl_probing, false, __ATOMIC_RELEASE);
    }
}


/** @brief Waits until every batch handed to the submit thread is on the queue (a direct submit comes after them). */
static void submit_drain(void)
{
    if (!sth.on)
        return;
    pthread_mutex_lock(&sth.mu);
    while (sth.head != sth.tail)
        pthread_cond_wait(&sth.cv, &sth.mu);
    pthread_mutex_unlock(&sth.mu);
}
static bool rob2_on;
static bool test_prefer_khr;

void nvn_vk_test_prefer_khr(void) { test_prefer_khr = true; }

/** @brief Feature structs of extensions the generated headers do not hold. */
/* Values for extension features/formats not named by the generated Vulkan interface. */
#define NVN_STYPE_4444_FORMATS ((VkStructureType)1000340000)
#define NVN_STYPE_MAINTENANCE5 ((VkStructureType)1000470000)
#define NVN_HOST_A1B5G5R5 ((VkFormat)1000470000)

typedef struct ext_features {
    VkStructureType sType;
    void *pNext;
    VkBool32 b[16];
} ext_features;

/**
 * @brief VK_IMAGE_USAGE_SHADING_RATE_IMAGE_BIT_NV: every 2D R8_UINT image gets it on a device with the shading-rate
 * image, so any of them can be the one a game binds (VK_NV_shading_rate_image requires R8_UINT).
 */
#define SHADING_RATE_USAGE ((VkImageUsageFlags)0x100u)
#define STYPE_DEPTH_CLIP_CONTROL ((VkStructureType)1000355000)
#define STYPE_SHADER_CLOCK ((VkStructureType)1000181000)
#define STYPE_ATOMIC_FLOAT ((VkStructureType)1000260000)
#define STYPE_IMAGE_ATOMIC_INT64 ((VkStructureType)1000234000)
#define STYPE_MAXIMAL_RECONVERGENCE ((VkStructureType)1000434000)
#define STYPE_SHADER_FMA ((VkStructureType)1000579000)
#define STYPE_COOPERATIVE_MATRIX ((VkStructureType)1000506000)
#define STYPE_ROBUSTNESS2 ((VkStructureType)1000286000)
#define STYPE_PROVOKING_VERTEX ((VkStructureType)1000254000)
#define STYPE_CONSERVATIVE_PROPS ((VkStructureType)1000101000)
#define STYPE_PIPELINE_LIBRARY ((VkStructureType)1000320000)
#define STYPE_MESH_SHADER ((VkStructureType)1000328000)
#define STYPE_MESH_SHADER_PROPS ((VkStructureType)1000328001)
#define STYPE_COOPERATIVE_MATRIX_PROPS ((VkStructureType)1000506001)

/**
 * @brief VkPhysicalDeviceMeshShaderPropertiesEXT, which the generated headers do not hold: every member after the
 * header is 32 bits, w[n] the nth (maxTaskWorkGroupInvocations w[4], maxTaskPayloadSize w[8], maxMeshWorkGroupInvocations
 * w[15], maxMeshSharedMemorySize w[19], maxMeshOutputVertices w[24], maxMeshOutputPrimitives w[25]).
 */
typedef struct mesh_props {
    VkStructureType sType;
    void *pNext;
    uint32_t w[36];
} mesh_props;

/** @brief VkCooperativeMatrixPropertiesKHR, which the generated headers do not hold. */
typedef struct coop_props {
    VkStructureType sType;
    void *pNext;
    uint32_t m, n, k, a_type, b_type, c_type, result_type;
    VkBool32 saturating;
    uint32_t scope;
} coop_props;

/** @brief vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR, when the instance has it. */
static VkResult (*coop_props_fn)(VkPhysicalDevice, uint32_t *, coop_props *);

/**
 * @brief VK_KHR_calibrated_timestamps, which the generated tables do not carry: a device timestamp and the host's
 * clock read at one moment, the host clock being the guest clock's own (CLOCK_MONOTONIC, rl_clock_ns), so a GPU
 * timestamp converts to the guest clock exactly up to the pair's deviation. Linux and Android only: the guest clock
 * is QueryPerformanceCounter scaled on Windows and mach time on Apple hosts, which this does not convert.
 */
typedef struct calibrated_info {
    VkStructureType sType;
    const void *pNext;
    uint32_t timeDomain;
} calibrated_info;

#define STYPE_CALIBRATED_TIMESTAMP_INFO ((VkStructureType)1000184000)
#define TIME_DOMAIN_DEVICE 0u
#define TIME_DOMAIN_CLOCK_MONOTONIC 1u

static VkResult (*domains_fn)(VkPhysicalDevice, uint32_t *, uint32_t *);
/** @brief Which calibrated-timestamps extension the device enabled: 'K' (KHR), 'E' (EXT), 0 none. */
static char calibrated_ext;

char nvn_vk_calibrated_pick(const VkExtensionProperties *exts, uint32_t n)
{
    char pick = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!strcmp(exts[i].extensionName, "VK_KHR_calibrated_timestamps"))
            return 'K';
        /* Drivers that carry only the EXT form (Turnip on kgsl, the Thor): the same calls, named with EXT. */
        if (!strcmp(exts[i].extensionName, "VK_EXT_calibrated_timestamps"))
            pick = 'E';
    }
    return pick;
}
static VkResult (*calibrated_fn)(VkDevice, uint32_t, const calibrated_info *, uint64_t *, uint64_t *);

static void calibration_start(void)
{
    bool ok = false;
    bool ext = g.calibrated;
    uint32_t ndom = 0, dom[16];
#if defined(__linux__)
    if (g.calibrated && calibrated_ext == 'E') {
        void *dfn = (void *)VK(vkGetInstanceProcAddr)(g.instance, "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT");
        if (dfn)
            memcpy(&domains_fn, &dfn, sizeof domains_fn);
    }
    if (g.calibrated && domains_fn) {
        void *fn = (void *)VK(vkGetDeviceProcAddr)(g.dev, calibrated_ext == 'E' ? "vkGetCalibratedTimestampsEXT"
                                                                                 : "vkGetCalibratedTimestampsKHR");
        memcpy(&calibrated_fn, &fn, sizeof calibrated_fn);
        uint32_t n = 0;
        bool device = false, mono = false;
        if (calibrated_fn && domains_fn(g.phys, &n, NULL) == VK_SUCCESS && n) {
            n = n > 16 ? 16 : n;
            if (domains_fn(g.phys, &n, dom) >= VK_SUCCESS)
                for (uint32_t i = 0; i < n; i++) {
                    device |= dom[i] == TIME_DOMAIN_DEVICE;
                    mono |= dom[i] == TIME_DOMAIN_CLOCK_MONOTONIC;
                }
            ndom = n;
        }
        ok = calibrated_fn && device && mono;
    }
#endif
    g.calibrated = ok;
    if (!ok) {
        char doms[64] = "";
        size_t l = 0;
        for (uint32_t i = 0; i < ndom && l < sizeof doms; i++)
            l += (size_t)snprintf(doms + l, sizeof doms - l, "%s%u", i ? "," : "", dom[i]);
        rl_log(RL_LOG_INFO, "nvn",
               "no calibrated timestamps on this host: timestamp reports take the batch's end as the CPU saw it "
               "(extension %s, domains query %s, vkGetCalibratedTimestampsKHR %s, domains [%s])",
               ext ? "on" : "absent", domains_fn ? "found" : "missing", calibrated_fn ? "found" : "missing", doms);
    }
}

bool nvn_vk_calibrated(void) { return g.calibrated; }

bool nvn_vk_calibrate(uint64_t *gpu, uint64_t *host_ns)
{
    if (!g.calibrated)
        return false;
    calibrated_info ci[2] = { { STYPE_CALIBRATED_TIMESTAMP_INFO, NULL, TIME_DOMAIN_DEVICE },
                              { STYPE_CALIBRATED_TIMESTAMP_INFO, NULL, TIME_DOMAIN_CLOCK_MONOTONIC } };
    uint64_t ts[2], dev = 0;
    if (calibrated_fn(g.dev, 2, ci, ts, &dev) != VK_SUCCESS)
        return false;
    *gpu = ts[0];
    *host_ns = ts[1];
    return true;
}

/**
 * @brief The device extensions relift enables when the device has them, with
 * all their features: the ones device.json reports (and the translator may
 * use), plus depth clip control for the NVN depth mode.
 */
static const char *const device_exts[] = { "VK_EXT_depth_clip_control",          "VK_KHR_shader_clock",
                                           "VK_EXT_shader_atomic_float",         "VK_EXT_shader_image_atomic_int64",
                                           "VK_KHR_shader_maximal_reconvergence", "VK_KHR_shader_fma",
                                           "VK_KHR_cooperative_matrix",
                                           "VK_EXT_robustness2",                 "VK_EXT_provoking_vertex",
                                           "VK_KHR_pipeline_library",            "VK_EXT_graphics_pipeline_library",
                                           "VK_EXT_mesh_shader",                 "VK_EXT_device_fault",
                                           "VK_EXT_transform_feedback",
                                           "VK_NV_shading_rate_image",
                                           "VK_KHR_pipeline_executable_properties",
                                           "VK_KHR_performance_query",
                                           "VK_EXT_conditional_rendering",         "VK_KHR_fragment_shading_rate",
                                           "VK_AMD_buffer_marker",               "VK_NV_device_diagnostic_checkpoints",
                                           "VK_EXT_depth_clip_enable",           "VK_EXT_depth_clamp_zero_one",
                                           "VK_EXT_fragment_shader_interlock" };
#define DEVICE_EXTS (sizeof device_exts / sizeof device_exts[0])

/** @brief The feature chain the device is made with; it lives until the core's vkCreateDevice returns. */
static struct {
    ext_features clip_control, clock, afloat, i64, recon, fma, coop, rob2, provoking, gpl, mesh, fault, xfb, placed, sri, pexec, pq, cond, cr, fsr;
    ext_features packed_4444, maintenance5, clip_enable, zero_one;
    VkPhysicalDeviceVulkan13Features f13;
    VkPhysicalDeviceVulkan12Features f12;
    VkPhysicalDeviceVulkan11Features f11;
    VkPhysicalDeviceFeatures2 f2;
    ext_features interlock;
} feat;

/**
 * @brief The host's shading-rate image texel is 16x16 pixels, the console's (NVC797 shading-rate index surfaces have
 * one index per 16x16 tile on Ampere; inferred from the 3090, the same GPU family, which reports 16x16): only then
 * does a texel of the game's image cover the pixels the console's covers.
 */
static bool shading_texel_16(void)
{
    struct {
        VkStructureType sType;
        void *pNext;
        VkExtent2D texel;
        uint32_t palette_size, coarse_samples;
    } sp = { .sType = (VkStructureType)1000164002 };
    VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sp };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
    return sp.texel.width == 16 && sp.texel.height == 16 && sp.palette_size >= 16;
}

bool nvn_khr_rate_supported(bool attachment, bool bda, uint32_t format, VkExtent2D min, VkExtent2D max)
{
    /* VK_FORMAT_FEATURE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR. */
    return attachment && bda && (format & 0x40000000u) && min.width <= 16 && min.height <= 16 &&
           max.width >= 16 && max.height >= 16;
}

/** @brief Record only fragment sizes explicitly supported for each sample count, never driver-clamped rates. */
static void probe_khr_rates(void *fn)
{
    /* VkPhysicalDeviceFragmentShadingRatePropertiesKHR, including space for all trailing fields. */
    struct {
        VkStructureType sType;
        void *pNext;
        VkExtent2D min, max;
        uint32_t rest[20];
    } props = { .sType = (VkStructureType)1000226002 };
    VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &props };
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, VK_FORMAT_R8_UINT, &fp);
    if (!fn || !nvn_khr_rate_supported(feat.fsr.b[2], g.bda, fp.optimalTilingFeatures, props.min, props.max))
        return;
    typedef struct {
        VkStructureType sType;
        void *pNext;
        uint32_t samples;
        VkExtent2D size;
    } rate;
    VkResult (*query)(VkPhysicalDevice, uint32_t *, rate *);
    memcpy(&query, &fn, sizeof query);
    rate rates[32] = { 0 };
    uint32_t count = 32;
    for (unsigned i = 0; i < count; i++)
        rates[i].sType = (VkStructureType)1000226004;
    if (query(g.phys, &count, rates) != VK_SUCCESS)
        return;
    static const VkExtent2D sizes[] = { { 1, 1 }, { 2, 1 }, { 1, 2 }, { 2, 2 }, { 4, 2 }, { 2, 4 }, { 4, 4 } };
    for (unsigned i = 0; i < count; i++)
        for (unsigned j = 0; j < 7; j++)
            if (rates[i].size.width == sizes[j].width && rates[i].size.height == sizes[j].height)
                for (unsigned s = 0; s < 7; s++)
                    if (rates[i].samples & (1u << s))
                        g.khr_rates[s] |= 1u << (5 + j);
}

/** @brief Exact packed formats must support sampling and normal (including blended) color attachments. */
static bool packed_attachment_format(VkFormat format)
{
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
    VkFormatProperties properties;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, format, &properties);
    return (properties.optimalTilingFeatures & needed) == needed;
}

bool nvn_vk_mesh_native(void) { return g.mesh_shader; }

static struct {
    bool set;
    uint32_t id, version;
    char info[VK_MAX_DRIVER_INFO_SIZE];
} g_driver_override;

void nvn_vk_test_driver(uint32_t driver, uint32_t version, const char *info)
{
    g_driver_override.set = true;
    g_driver_override.id = driver;
    g_driver_override.version = version;
    snprintf(g_driver_override.info, sizeof g_driver_override.info, "%s", info ? info : "");
}

bool nvn_vk_mesh_needs_fallback(uint32_t driver, uint32_t version, const char *info)
{
    if (driver != VK_DRIVER_ID_MESA_RADV)
        return false;
    uint32_t v[] = { version >> 22, (version >> 12) & 0x3ffu, version & 0xfffu };
    if (info && !strncmp(info, "Mesa ", 5)) {
        const char *p = info + 5;
        uint32_t text[3] = { 0 };
        bool parsed = true;
        for (size_t i = 0; i < 3; i++) {
            if (i && *p++ != '.') {
                parsed = false;
                break;
            }
            if (*p < '0' || *p > '9') {
                parsed = false;
                break;
            }
            while (*p >= '0' && *p <= '9') {
                if (text[i] <= 4095)
                    text[i] = text[i] * 10 + (uint32_t)(*p - '0');
                p++;
            }
        }
        if (parsed)
            memcpy(v, text, sizeof v);
    }
    return v[0] == 26 && ((v[1] == 2 && v[2] < 8) || (v[1] == 3 && v[2] < 2));
}

/** @brief The core's device hook: the extensions and features the NVN layer needs, enabled when the device has them. */
static bool device_hook(void *user, rl_vkdev_build *b)
{
    (void)user;
    void *(*get)(void *, const char *);
    memcpy(&get, &b->gipa, sizeof get);
    for (int i = 0; i < VKG_COUNT; i++)
        if (vkg_cmds[i].level == 0)
            g.fns.f[i] = load(get, NULL, i);
    g.instance = (VkInstance)(uintptr_t)b->instance;
    g.phys = (VkPhysicalDevice)(uintptr_t)b->phys;
    for (int i = 0; i < VKG_COUNT; i++)
        if (vkg_cmds[i].level != 0)
            g.fns.f[i] = load(get, g.instance, i);
    void *coop_fn = get(g.instance, "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR");
    memcpy(&coop_props_fn, &coop_fn, sizeof coop_props_fn);
    void *dom_fn = get(g.instance, "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR");
    memcpy(&domains_fn, &dom_fn, sizeof domains_fn);
    VkPhysicalDeviceProperties props;
    VK(vkGetPhysicalDeviceProperties)(g.phys, &props);
    memcpy(g.name, props.deviceName, sizeof g.name);
    nvn_vk_probe_depth_variants();
    g.device_on_cpu = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    g.subpixel_bits = props.limits.subPixelPrecisionBits;
    nvn_watch_device_runs_on_cpu(g.device_on_cpu);
    gpu_ts.period_ns = (double)props.limits.timestampPeriod;
    g.timestamp_period_ns = gpu_ts.period_ns;
    g.family = b->family;
    feat.clip_control = (ext_features){ .sType = STYPE_DEPTH_CLIP_CONTROL };
    feat.clock = (ext_features){ .sType = STYPE_SHADER_CLOCK };
    feat.afloat = (ext_features){ .sType = STYPE_ATOMIC_FLOAT };
    feat.i64 = (ext_features){ .sType = STYPE_IMAGE_ATOMIC_INT64 };
    feat.recon = (ext_features){ .sType = STYPE_MAXIMAL_RECONVERGENCE };
    feat.fma = (ext_features){ .sType = STYPE_SHADER_FMA };
    feat.coop = (ext_features){ .sType = STYPE_COOPERATIVE_MATRIX };
    feat.rob2 = (ext_features){ .sType = STYPE_ROBUSTNESS2 };
    feat.provoking = (ext_features){ .sType = STYPE_PROVOKING_VERTEX };
    feat.gpl = (ext_features){ .sType = STYPE_PIPELINE_LIBRARY };
    feat.mesh = (ext_features){ .sType = STYPE_MESH_SHADER };
    feat.fault = (ext_features){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
    feat.sri = (ext_features){ .sType = (VkStructureType)1000164001 };
    ext_features *const feats[DEVICE_EXTS] = { &feat.clip_control, &feat.clock, &feat.afloat, &feat.i64,
                                               &feat.recon,        &feat.fma,   &feat.coop,   &feat.rob2,
                                               &feat.provoking,    NULL,        &feat.gpl,          &feat.mesh,
                                               &feat.fault,        &feat.xfb,          &feat.sri,          &feat.pexec,        &feat.pq,
                                               &feat.cond, &feat.fsr, NULL, NULL, &feat.clip_enable, &feat.zero_one,
                                               &feat.interlock };
    feat.interlock = (ext_features){ .sType = (VkStructureType)1000251000 };
    feat.clip_enable = (ext_features){ .sType = (VkStructureType)1000102000 };
    feat.zero_one = (ext_features){ .sType = (VkStructureType)1000421000 };
    feat.fsr = (ext_features){ .sType = (VkStructureType)1000226003 };
    feat.xfb = (ext_features){ .sType = (VkStructureType)1000028000 };
    feat.pexec = (ext_features){ .sType = (VkStructureType)1000269000 };
    feat.pq = (ext_features){ .sType = (VkStructureType)1000116000 };
    feat.cond = (ext_features){ .sType = (VkStructureType)1000081001 };
    uint32_t next = 0;
    VK(vkEnumerateDeviceExtensionProperties)(g.phys, NULL, &next, NULL);
    VkExtensionProperties *exts = calloc(next + 1, sizeof *exts);
    tl_no_drm = exts && VK(vkEnumerateDeviceExtensionProperties)(g.phys, NULL, &next, exts) == VK_SUCCESS && next;
    feat.f13 = (VkPhysicalDeviceVulkan13Features){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan13Features *f13 = &feat.f13;
    rob2_on = false;
    bool provoking_on = false, gpl_on = false, mesh_on = false, fault_on = false, xfb_on = false, sri_on = false,
         cond_on = false, interlock_on = false;
    VkPhysicalDeviceDriverProperties drv = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &driver);
    uint32_t mesh_driver = g_driver_override.set ? g_driver_override.id : drv.driverID;
    uint32_t mesh_version = g_driver_override.set ? g_driver_override.version : props.driverVersion;
    const char *mesh_info = g_driver_override.set ? g_driver_override.info : drv.driverInfo;
    bool mesh_off = nvn_vk_mesh_needs_fallback(mesh_driver, mesh_version, mesh_info);
    if (mesh_off)
        rl_log(RL_LOG_WARN, "nvn", "mesh shaders off: RADV %s lacks the task ready-bit fix (Mesa 26.2.8/26.3.2)", mesh_info);
    for (uint32_t k = 0; k < DEVICE_EXTS; k++)
        for (uint32_t i = 0; exts && i < next; i++)
            if (!strcmp(exts[i].extensionName, device_exts[k]) && !(mesh_off && feats[k] == &feat.mesh) &&
                (feats[k] != &feat.pexec || nvn_pipe_stats_on()) && (feats[k] != &feat.pq || getenv("RELIFT_GPU_COUNTERS")) &&
                (feats[k] != &feat.interlock ||
                 nvn_interlock_mode(getenv("RELIFT_NVN_INTERLOCK")) == NVN_INTERLOCK_AUTO)) {
                rl_vkdev_add_ext(b, device_exts[k]);
                if (feats[k]) {
                    feats[k]->pNext = f13->pNext;
                    f13->pNext = feats[k];
                }
                g.depth_clip_control |= k == 0;
                rob2_on |= feats[k] == &feat.rob2;
                provoking_on |= feats[k] == &feat.provoking;
                gpl_on |= feats[k] == &feat.gpl;
                mesh_on |= feats[k] == &feat.mesh;
                fault_on |= feats[k] == &feat.fault;
                xfb_on |= feats[k] == &feat.xfb;
                sri_on |= feats[k] == &feat.sri;
                cond_on |= feats[k] == &feat.cond;
                interlock_on |= feats[k] == &feat.interlock;
                g.buffer_marker |= !strcmp(device_exts[k], "VK_AMD_buffer_marker");
                g.checkpoints |= !strcmp(device_exts[k], "VK_NV_device_diagnostic_checkpoints");
                break;
            }
    const char *const *up = NULL;
    uint32_t nup = rl_upscale_device_extensions(props.vendorID, &up);
    for (uint32_t k = 0; k < nup; k++)
        for (uint32_t i = 0; exts && i < next; i++)
            if (!strcmp(exts[i].extensionName, up[k])) {
                rl_vkdev_add_ext(b, up[k]);
                break;
            }
    for (uint32_t i = 0; nvn_pipe_stats_on() && exts && i < next; i++)
        if (strstr(exts[i].extensionName, "performance_query"))
            rl_log(RL_LOG_INFO, "nvn", "the host driver has %s", exts[i].extensionName);
    bool core_divisor = props.apiVersion >= VKF_API_VERSION(1, 4) && b->instance_api >= VKF_API_VERSION(1, 4);
    bool khr_divisor = false, ext_divisor = false;
    for (uint32_t i = 0; exts && i < next; ++i) {
        khr_divisor |= !strcmp(exts[i].extensionName, "VK_KHR_vertex_attribute_divisor");
        ext_divisor |= !strcmp(exts[i].extensionName, "VK_EXT_vertex_attribute_divisor") && exts[i].specVersion >= 3;
    }
    static ext_features divisor;
    divisor = (ext_features){ .sType = (VkStructureType)1000190002 };
    if (core_divisor || (khr_divisor && rl_vkdev_add_ext(b, "VK_KHR_vertex_attribute_divisor")) ||
        (ext_divisor && rl_vkdev_add_ext(b, "VK_EXT_vertex_attribute_divisor"))) {
        divisor.pNext = f13->pNext;
        f13->pNext = &divisor;
    }
    bool map2 = false, placed = false, cr_on = false;
    bool packed4444_on = false, maintenance5_on = false;
    feat.packed_4444 = (ext_features){ .sType = NVN_STYPE_4444_FORMATS };
    feat.maintenance5 = (ext_features){ .sType = NVN_STYPE_MAINTENANCE5 };
    /* This override lets tests exercise the sampled-only path even on a capable device. */
    const char *packed = getenv("RELIFT_NVN_PACKED_RT");
    bool packed_rt = !packed || strcmp(packed, "0");
    for (uint32_t i = 0; exts && i < next; i++) {
        if (tl_no_drm && !strcmp(exts[i].extensionName, "VK_EXT_physical_device_drm"))
            tl_no_drm = false; /* DRM backend, not KGSL. */
        map2 |= !strcmp(exts[i].extensionName, "VK_KHR_map_memory2");
        placed |= !strcmp(exts[i].extensionName, "VK_EXT_map_memory_placed");
    }
#if defined(__ANDROID__)
    tile_replay_limit = tl_no_drm && drv.driverID == VK_DRIVER_ID_MESA_TURNIP;
#endif
    /* Native alpha-to-coverage can then use the same libraries as a draw with coverage off. */
    static VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dyn3;
    dyn3 = (VkPhysicalDeviceExtendedDynamicState3FeaturesEXT){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT
    };
    for (uint32_t i = 0; exts && i < next; i++)
        if (!strcmp(exts[i].extensionName, "VK_EXT_extended_dynamic_state3")) {
            rl_vkdev_add_ext(b, "VK_EXT_extended_dynamic_state3");
            dyn3.pNext = f13->pNext;
            f13->pNext = &dyn3;
            break;
        }
    /* VkPhysicalDeviceCustomBorderColorFeaturesEXT: bindless samplers have no fixed image format. */
    static ext_features border;
    border = (ext_features){ .sType = (VkStructureType)1000287002 };
    for (uint32_t i = 0; exts && i < next; i++)
        if (!strcmp(exts[i].extensionName, "VK_EXT_custom_border_color")) {
            rl_vkdev_add_ext(b, "VK_EXT_custom_border_color");
            border.pNext = f13->pNext;
            f13->pNext = &border;
            break;
        }
    feat.placed = (ext_features){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT };
    if (map2 && placed) {
        rl_vkdev_add_ext(b, "VK_KHR_map_memory2");
        rl_vkdev_add_ext(b, "VK_EXT_map_memory_placed");
        feat.placed.pNext = f13->pNext;
        f13->pNext = &feat.placed;
    }
    for (uint32_t i = 0; exts && i < next; i++)
        if (!strcmp(exts[i].extensionName, "VK_EXT_external_memory_host")) {
            rl_vkdev_add_ext(b, "VK_EXT_external_memory_host");
            g.host_import = true;
        } else if (!strcmp(exts[i].extensionName, "VK_EXT_conservative_rasterization")) {
            rl_vkdev_add_ext(b, "VK_EXT_conservative_rasterization");
            g.conservative_raster = true;
        } else if (!strcmp(exts[i].extensionName, "VK_NV_framebuffer_mixed_samples")) {
            rl_vkdev_add_ext(b, "VK_NV_framebuffer_mixed_samples");
            g.mixed_samples = true;
        } else if (!strcmp(exts[i].extensionName, "VK_NV_coverage_reduction_mode")) {
            rl_vkdev_add_ext(b, "VK_NV_coverage_reduction_mode");
            feat.cr = (ext_features){ .sType = (VkStructureType)1000250000 };
            feat.cr.pNext = f13->pNext;
            f13->pNext = &feat.cr;
            cr_on = true;
        } else if (packed_rt && !strcmp(exts[i].extensionName, "VK_EXT_4444_formats") &&
                   packed_attachment_format(VK_FORMAT_A4B4G4R4_UNORM_PACK16) && rl_vkdev_add_ext(b, "VK_EXT_4444_formats")) {
            feat.packed_4444.pNext = f13->pNext;
            f13->pNext = &feat.packed_4444;
            packed4444_on = true;
        } else if (packed_rt && !strcmp(exts[i].extensionName, "VK_KHR_maintenance5") &&
                   packed_attachment_format(NVN_HOST_A1B5G5R5) && rl_vkdev_add_ext(b, "VK_KHR_maintenance5")) {
            feat.maintenance5.pNext = f13->pNext;
            f13->pNext = &feat.maintenance5;
            maintenance5_on = true;
        } else if (!strcmp(exts[i].extensionName, "VK_NV_fragment_coverage_to_color")) {
            rl_vkdev_add_ext(b, "VK_NV_fragment_coverage_to_color");
            g.coverage_to_color = true;
        } else if (!strcmp(exts[i].extensionName, "VK_EXT_sample_locations")) {
            rl_vkdev_add_ext(b, "VK_EXT_sample_locations");
            g.sample_locations = true;
        } else if (!strcmp(exts[i].extensionName, "VK_NV_viewport_swizzle")) {
            rl_vkdev_add_ext(b, "VK_NV_viewport_swizzle");
            g.viewport_swizzle = true;
        }
    calibrated_ext = exts ? nvn_vk_calibrated_pick(exts, next) : 0;
    if (calibrated_ext) {
        rl_vkdev_add_ext(b, calibrated_ext == 'K' ? "VK_KHR_calibrated_timestamps" : "VK_EXT_calibrated_timestamps");
        g.calibrated = true;
    }
    free(exts);
    feat.f12 = (VkPhysicalDeviceVulkan12Features){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                   .pNext = f13 };
    feat.f11 = (VkPhysicalDeviceVulkan11Features){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                                   .pNext = &feat.f12 };
    feat.f2 = (VkPhysicalDeviceFeatures2){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feat.f11 };
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &feat.f2);
    /* Request only the EDS3 states we set, not every supported bit. */
    g.dynamic_a2c = dyn3.extendedDynamicState3AlphaToCoverageEnable;
    g.dynamic_depth_clamp = feat.f2.features.depthClamp && dyn3.extendedDynamicState3DepthClampEnable;
    dyn3 = (VkPhysicalDeviceExtendedDynamicState3FeaturesEXT){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT,
        .pNext = dyn3.pNext,
        .extendedDynamicState3AlphaToCoverageEnable = g.dynamic_a2c,
        .extendedDynamicState3DepthClampEnable = g.dynamic_depth_clamp
    };
    if (!f13->dynamicRendering) {
        rl_log(RL_LOG_ERROR, "nvn", "%s has no dynamic rendering", g.name);
        return false;
    }
    g.custom_border = border.b[0] && border.b[1];
    VkPhysicalDeviceVulkan13Properties sub = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES };
    struct {
        VkStructureType sType;
        void *pNext;
        VkDeviceSize storage, uniform;
    } robust = { .sType = (VkStructureType)1000286001 };
    if (rob2_on)
        sub.pNext = &robust;
    VkPhysicalDeviceVulkan11Properties subgroup = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, .pNext = &sub
    };
    VkPhysicalDeviceVulkan12Properties limits = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, .pNext = &subgroup
    };
    VkPhysicalDeviceProperties2 props2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &limits };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &props2);
    g.subgroup = nvn_subgroup_select(f13, &sub, subgroup.subgroupSupportedStages);
    g.subgroup_rejected = nvn_subgroup_reject_wide(g.subgroup, VK_SHADER_STAGE_COMPUTE_BIT,
                                                    props2.properties.limits.maxComputeWorkGroupInvocations, &sub);
    if (g.subgroup.width > 32 && mesh_on && (feat.mesh.b[0] && feat.mesh.b[1]) &&
        (g.subgroup.required & (VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT))) {
        mesh_props mp = { .sType = STYPE_MESH_SHADER_PROPS };
        VkPhysicalDeviceProperties2 mesh = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &mp };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &mesh);
        g.subgroup_rejected |= nvn_subgroup_reject_wide(g.subgroup, VK_SHADER_STAGE_TASK_BIT_EXT, mp.w[4], &sub);
        g.subgroup_rejected |= nvn_subgroup_reject_wide(g.subgroup, VK_SHADER_STAGE_MESH_BIT_EXT, mp.w[15], &sub);
    }
    g.integer_sampler_bank = g.custom_border && limits.maxDescriptorSetUpdateAfterBindSamplers >= 8192 &&
                             limits.maxPerStageDescriptorUpdateAfterBindSamplers >= 8192;
    g.depth_clamp = feat.f2.features.depthClamp;
    g.depth_clip_enable = feat.clip_enable.b[0];
    g.depth_zero_one = feat.zero_one.b[0];
    g.wide_lines = feat.f2.features.wideLines;
    g.max_anisotropy = feat.f2.features.samplerAnisotropy ? props.limits.maxSamplerAnisotropy : 1.0f;
    g.depth_bounds = feat.f2.features.depthBounds;
    g.multi_viewport = feat.f2.features.multiViewport;
    g.geometry_shader = feat.f2.features.geometryShader;
    g.tessellation_shader = feat.f2.features.tessellationShader;
    g.query_ok = feat.f2.features.pipelineStatisticsQuery && feat.f2.features.geometryShader &&
                 feat.f2.features.tessellationShader && feat.f12.hostQueryReset;
    g.occlusion_precise = feat.f2.features.occlusionQueryPrecise;
    if (!limits.robustBufferAccessUpdateAfterBind &&
        (feat.f12.descriptorBindingUniformBufferUpdateAfterBind || feat.f12.descriptorBindingStorageBufferUpdateAfterBind ||
         feat.f12.descriptorBindingUniformTexelBufferUpdateAfterBind || feat.f12.descriptorBindingStorageTexelBufferUpdateAfterBind))
        feat.f2.features.robustBufferAccess = VK_FALSE;
    feat.rob2.b[0] = rob2_on && feat.f2.features.robustBufferAccess && feat.rob2.b[0];
    g.uniform_range_align = feat.rob2.b[0] ? robust.uniform : 0;
    const char *mirror_sparse = getenv("RELIFT_NVN_MIRROR_SPARSE");
    g.sparse_mirrors = false;
    __atomic_store_n(&g.sparse_mirrors_wide, false, __ATOMIC_RELEASE);
    if (mirror_sparse && !strcmp(mirror_sparse, "1") && feat.f2.features.sparseBinding &&
        feat.f2.features.sparseResidencyBuffer && feat.f12.bufferDeviceAddress) {
        uint32_t count = g.family + 1;
        VkQueueFamilyProperties *queues = calloc(count, sizeof *queues);
        if (queues) {
            VK(vkGetPhysicalDeviceQueueFamilyProperties)(g.phys, &count, queues);
            g.sparse_mirrors = count > g.family && (queues[g.family].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT);
            free(queues);
        }
    }
    g.asr_supported = feat.f12.shaderFloat16 && feat.f2.features.shaderInt16 &&
                     feat.f2.features.shaderStorageImageExtendedFormats &&
                     feat.f2.features.shaderStorageImageWriteWithoutFormat;
    g.null_descriptor = rob2_on && feat.rob2.b[2];
    g.provoking_last = provoking_on && feat.provoking.b[0];
    g.max_vertex_divisor = 0;
    g.divisor_first_instance = false;
    if (divisor.b[0]) {
        struct {
            VkStructureType sType;
            void *pNext;
            uint32_t maximum;
            VkBool32 nonzero;
        } dp = { .sType = (VkStructureType)(core_divisor || khr_divisor ? 1000525000 : 1000190000) };
        VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
        g.max_vertex_divisor = dp.maximum;
        g.divisor_first_instance = dp.nonzero;
    }
    g.gpl = gpl_on && feat.gpl.b[0];
    if (g.gpl) {
        VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT
        };
        VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &gp };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
        g.gpl = gp.graphicsPipelineLibraryFastLinking && gp.graphicsPipelineLibraryIndependentInterpolationDecoration;
    }
    g.mesh_shader = mesh_on && feat.mesh.b[0] && feat.mesh.b[1];
    g.pixel_interlock = interlock_on && feat.interlock.b[1];
    g.bda = feat.f12.bufferDeviceAddress;
    g.multi_draw_indirect = feat.f2.features.multiDrawIndirect;
    g.draw_indirect_count = feat.f12.drawIndirectCount;
    g.indirect_first_instance = feat.f2.features.drawIndirectFirstInstance;
    feat.mesh.b[2] = feat.mesh.b[3] = feat.mesh.b[4] = VK_FALSE;
    g.device_fault = fault_on && feat.fault.b[0];
    /* memoryMapPlaced, memoryMapRangePlaced, memoryUnmapReserve: placements map whole allocations only. */
    g.placed = map2 && placed && feat.placed.b[0] && feat.placed.b[2];
    feat.placed.b[1] = VK_FALSE;
    g.transform_feedback = xfb_on && feat.xfb.b[0];
    /* KHR shading-rate features and shadingRateImage cannot both be enabled. */
    g.shading_rate_image = !test_prefer_khr && sri_on && feat.sri.b[0] && shading_texel_16();
    feat.fsr.b[0] = feat.fsr.b[1] = VK_FALSE;
    if (g.shading_rate_image)
        feat.fsr.b[2] = VK_FALSE;
    else {
        feat.sri.b[0] = feat.sri.b[1] = VK_FALSE;
        if (feat.fsr.b[2])
            probe_khr_rates(get(g.instance, "vkGetPhysicalDeviceFragmentShadingRatesKHR"));
    }
    /* conditionalRendering; inheritedConditionalRendering is not needed (no secondary command buffers). */
    g.cond_render = cond_on && feat.cond.b[0] && feat.f12.bufferDeviceAddress;
    feat.cond.b[1] = VK_FALSE;
    g.coverage_reduction = cr_on && feat.cr.b[0];
    g.a4b4g4r4_exact = packed4444_on && feat.packed_4444.b[1];
    g.a1b5g5r5_exact = maintenance5_on && feat.maintenance5.b[0];
    g.pipe_exec = nvn_pipe_stats_on() && feat.pexec.b[0];
    g.perf_query = getenv("RELIFT_GPU_COUNTERS") && feat.pq.b[0];
    feat.pq.b[1] = VK_FALSE;
    feat.fault.b[1] = VK_FALSE;
    feat.rob2.b[1] = VK_FALSE;
    g.address_replay = feat.f12.bufferDeviceAddress && feat.f12.bufferDeviceAddressCaptureReplay;
    g.timeline_ok = feat.f12.timelineSemaphore;
    g.unused_while_pending = feat.f12.descriptorBindingUpdateUnusedWhilePending;
    feat.f12.bufferDeviceAddressMultiDevice = VK_FALSE;
    f13->robustImageAccess = VK_FALSE;
    rl_vkdev_chain(b, &feat.f2);
    g.dev_made = true;
    return true;
}

__attribute__((constructor)) static void require_device(void)
{
    rl_vkdev_require("the NVN layer", VKF_API_VERSION(1, 3), VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, device_hook,
                     NULL);
}

static bool g_timeline_setup_failed;

static void bring_up(void)
{
    const rlvk_dev *core = rl_vkdev();
    if (!core) {
        rl_log(RL_LOG_ERROR, "nvn", "no host Vulkan device");
        return;
    }
    if (!g.dev_made) {
        rl_log(RL_LOG_ERROR, "nvn", "the core's Vulkan device was made without the NVN layer's requirements");
        return;
    }
    g.dev = (VkDevice)(uintptr_t)core->device;
    nvn_label_init(core);
    calibration_start();
    if (g.timeline_ok) {
        VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                         .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
        VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
        g.timeline_ok = VK(vkCreateSemaphore)(g.dev, &sci, NULL, &g.timeline) == VK_SUCCESS;
        g_timeline_setup_failed = !g.timeline_ok;
    }
    bool tl_probe_due = g.timeline_ok;
    void (*raw)(void) = g.fns.f[VKG_vkGetDeviceProcAddr];
    void *(*gdpa)(void *, const char *);
    memcpy(&gdpa, &raw, sizeof gdpa);
    for (int i = 0; i < VKG_COUNT; i++)
        if (vkg_cmds[i].level == 2) {
            void_fn f = load(gdpa, g.dev, i);
            if (f)
                g.fns.f[i] = f;
        }
    if (nvn_vkcalls_wanted())
        nvn_vkcalls_install();
    if (g.transform_feedback) {
        void *bind = gdpa(g.dev, "vkCmdBindTransformFeedbackBuffersEXT"),
             *begin = gdpa(g.dev, "vkCmdBeginTransformFeedbackEXT"), *end = gdpa(g.dev, "vkCmdEndTransformFeedbackEXT");
        memcpy(&g.bind_xfb, &bind, sizeof bind);
        memcpy(&g.begin_xfb, &begin, sizeof begin);
        memcpy(&g.end_xfb, &end, sizeof end);
        g.transform_feedback = g.bind_xfb && g.begin_xfb && g.end_xfb;
        void *bc = gdpa(g.dev, "vkCmdDrawIndirectByteCountEXT");
        memcpy(&g.draw_indirect_byte_count, &bc, sizeof bc);
        /* VkPhysicalDeviceTransformFeedbackPropertiesEXT, in Vulkan ABI order. */
        struct {
            VkStructureType sType;
            void *pNext;
            uint32_t streams, buffers;
            VkDeviceSize buffer_size;
            uint32_t stream_data, buffer_data, stride;
            VkBool32 queries, lines_triangles, stream_select, draw;
        } xp = { .sType = (VkStructureType)1000028001 };
        VkPhysicalDeviceProperties2 xpp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &xp };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &xpp);
        g.xfb_queries = xp.queries;
        g.xfb_draw_stride_limit = g.transform_feedback && bc && xp.draw ? xp.stride : 0;
    }
    if (g.shading_rate_image) {
        void *bind = gdpa(g.dev, "vkCmdBindShadingRateImageNV"), *pal = gdpa(g.dev, "vkCmdSetViewportShadingRatePaletteNV");
        memcpy(&g.bind_shading_rate_image, &bind, sizeof bind);
        memcpy(&g.set_shading_rate_palette, &pal, sizeof pal);
        g.shading_rate_image = g.bind_shading_rate_image && g.set_shading_rate_palette;
    }
    if (g.cond_render) {
        void *begin = gdpa(g.dev, "vkCmdBeginConditionalRenderingEXT"), *end = gdpa(g.dev, "vkCmdEndConditionalRenderingEXT");
        memcpy(&g.begin_cond, &begin, sizeof begin);
        memcpy(&g.end_cond, &end, sizeof end);
        g.cond_render = g.begin_cond && g.end_cond;
    }
    g.crumb_extensions = g.buffer_marker || g.checkpoints;
    if (g.buffer_marker) {
        void *mk = gdpa(g.dev, "vkCmdWriteBufferMarkerAMD");
        memcpy(&g.write_marker, &mk, sizeof mk);
        g.buffer_marker = g.write_marker != NULL;
    }
    if (g.checkpoints) {
        void *cp = gdpa(g.dev, "vkCmdSetCheckpointNV");
        memcpy(&g.set_checkpoint, &cp, sizeof cp);
        g.checkpoints = g.set_checkpoint != NULL;
    }
    if (g.mesh_shader) {
        mesh_props limits = { .sType = STYPE_MESH_SHADER_PROPS };
        VkPhysicalDeviceProperties2 pp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &limits };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &pp);
        memcpy(g.task_limits, limits.w, sizeof g.task_limits);
        memcpy(g.mesh_limits, limits.w + 11, sizeof g.mesh_limits);
        void *draw = gdpa(g.dev, "vkCmdDrawMeshTasksEXT");
        memcpy(&g.draw_mesh_tasks, &draw, sizeof draw);
        g.mesh_shader = g.draw_mesh_tasks != NULL;
        void *ind = gdpa(g.dev, "vkCmdDrawMeshTasksIndirectEXT");
        void *cnt = g.draw_indirect_count ? gdpa(g.dev, "vkCmdDrawMeshTasksIndirectCountEXT") : NULL;
        memcpy(&g.draw_mesh_indirect, &ind, sizeof ind);
        memcpy(&g.draw_mesh_indirect_count, &cnt, sizeof cnt);
    }
    nvn_rec_wrap_ext();
    g.queue = (VkQueue)(uintptr_t)core->guest_queue;
    VK(vkGetPhysicalDeviceMemoryProperties)(g.phys, &g.memprops);
    nvn_memsites_wrap();
    nvn_crumb_init();
    {
        VkPhysicalDeviceProperties dp;
        VK(vkGetPhysicalDeviceProperties)(g.phys, &dp);
        g.line_min = dp.limits.lineWidthRange[0];
        g.line_max = dp.limits.lineWidthRange[1];
        g.line_step = dp.limits.lineWidthGranularity;
        g.max_storage_range = dp.limits.maxStorageBufferRange;
        g.max_draw_indirect = dp.limits.maxDrawIndirectCount;
        g.max_vertex_output_components = dp.limits.maxVertexOutputComponents;
        g.standard_samples = dp.limits.standardSampleLocations;
        g.sample_shading = feat.f2.features.sampleRateShading;
        g.formatless_write = feat.f2.features.shaderStorageImageWriteWithoutFormat;
        g.nvidia = dp.vendorID == 0x10de;
        g.immediate = dp.vendorID == 0x10de || dp.vendorID == 0x1002 || dp.vendorID == 0x8086;
        if (g.sample_locations) {
            VkPhysicalDeviceSampleLocationsPropertiesEXT sl = {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT
            };
            VkPhysicalDeviceProperties2 p2s = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sl };
            VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2s);
            bool fine = sl.sampleLocationSubPixelBits >= 4 && sl.sampleLocationCoordinateRange[0] <= 0.0f &&
                        sl.sampleLocationCoordinateRange[1] >= 0.9375f;
            g.sample_location_counts = fine ? (uint32_t)sl.sampleLocationSampleCounts : 0;
            PFN_vkGetPhysicalDeviceMultisamplePropertiesEXT query = VK(vkGetPhysicalDeviceMultisamplePropertiesEXT);
            for (uint32_t samples = 2; query && samples <= 8; samples *= 2) {
                if (!(g.sample_location_counts & samples))
                    continue;
                VkMultisamplePropertiesEXT mp = { .sType = VK_STRUCTURE_TYPE_MULTISAMPLE_PROPERTIES_EXT };
                query(g.phys, (VkSampleCountFlagBits)samples, &mp);
                VkExtent2D grid = nvn_ms_grid(samples), max = mp.maxSampleLocationGridSize;
                if (max.width && max.height && !(max.width % grid.width) && !(max.height % grid.height))
                    g.sample_grid_counts |= samples;
            }
        }
        rl_log(RL_LOG_INFO, "nvn",
               "multisample: standard sample positions %s, sample shading %s, color sample counts 0x%x",
               g.standard_samples ? "yes" : "no", g.sample_shading ? "yes" : "no",
               (unsigned)dp.limits.framebufferColorSampleCounts);
        g.max_stage_storage = dp.limits.maxPerStageDescriptorStorageBuffers;
        g.max_stage_uniform = dp.limits.maxPerStageDescriptorUniformBuffers;
        g.max_compute_shared = dp.limits.maxComputeSharedMemorySize;
        g.storage_align = dp.limits.minStorageBufferOffsetAlignment ? dp.limits.minStorageBufferOffsetAlignment : 16;
        g.uniform_align = dp.limits.minUniformBufferOffsetAlignment ? dp.limits.minUniformBufferOffsetAlignment : 256;
        g.max_index_value = dp.limits.maxDrawIndexedIndexValue;
    }
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                    .queueFamilyIndex = g.family };
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 };
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (VK(vkCreateCommandPool)(g.dev, &pci, NULL, &g.pool) != VK_SUCCESS)
        return;
    cai.commandPool = g.pool;
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        if (VK(vkAllocateCommandBuffers)(g.dev, &cai, &g.cbs[s]) != VK_SUCCESS ||
            VK(vkCreateFence)(g.dev, &fci, NULL, &g.fences[s]) != VK_SUCCESS)
            return;
    g.cb = g.cbs[0];
    g.fence = g.fences[0];
    if (g.conservative_raster) {
        struct {
            VkStructureType sType;
            void *pNext;
            float primitive, max_extra, granularity;
            /* Full VkPhysicalDeviceConservativeRasterizationPropertiesEXT: all six booleans are written. */
            VkBool32 underestimate, points_lines, degenerate_triangles, degenerate_lines, fully_covered, post_depth;
        } cp = { .sType = STYPE_CONSERVATIVE_PROPS };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &cp };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
        g.conservative_base = cp.primitive;
        g.conservative_extra_max = cp.max_extra;
        g.conservative_step = cp.granularity;
        g.conservative_points_lines = cp.points_lines;
        g.conservative_degenerate_triangles = cp.degenerate_triangles;
        g.conservative_degenerate_lines = cp.degenerate_lines;
    }
    if (g.host_import) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT
        };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &hp };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
        g.import_align = hp.minImportedHostPointerAlignment ? hp.minImportedHostPointerAlignment : 4096;
    }
    if (g.placed) {
        VkPhysicalDeviceMapMemoryPlacedPropertiesEXT pp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT
        };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pp };
        VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
        g.placed_align = pp.minPlacedMemoryMapAlignment ? pp.minPlacedMemoryMapAlignment : 4096;
        if (g.placed_align < NVN_VM_HOST_PAGE)
            g.placed_align = NVN_VM_HOST_PAGE;
        g.placed = VK(vkMapMemory2KHR) && VK(vkUnmapMemory2KHR);
    }
    if (!nvn_vk_staging_new_gpu(&g.arenas[0], 64ull << 20)) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot allocate the upload arena");
        return;
    }
    g.slots_made = 1;
    g.arena = g.arenas[0];
    nvn_pipe_init();
    /* The layer reports the game's scene (its upscale pass or DLSS call): RELIFT_VK_CAPTURE_WINDOW counts from it. */
    vkf_capture_scene_layer();
    rl_log(RL_LOG_INFO, "nvn", "NVN%u device on %s (queue family %u)", nvn_generation(), g.name, g.family);
    write_caps();
    nvn_xlate_start();
    /* After the queue and family are known; the probe runs on its own thread beside the rest of start-up. */
    if (tl_probe_due)
        tl_start();
    g.ok = true;
    rl_post_ssaa_support(true);
}


typedef struct caps_text {
    char text[16384];
    size_t len;
} caps_text;

static void caps_append(caps_text *f, const char *format, ...)
{
    size_t left = sizeof f->text - f->len;
    if (!left)
        return;
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(f->text + f->len, left, format, ap);
    va_end(ap);
    f->len += n < 0 || (size_t)n >= left ? left : (size_t)n;
}

static void json_flags(caps_text *f, const char *name, uint32_t v, const char *const *names, uint32_t n)
{
    caps_append(f, "\"%s\": [", name);
    bool first = true;
    for (uint32_t i = 0; i < n; i++)
        if (names[i] && v & (1u << i)) {
            caps_append(f, "%s\"%s\"", first ? "" : ", ", names[i]);
            first = false;
        }
    caps_append(f, "]");
}

static const char *const subgroup_ops[] = {
    "VK_SUBGROUP_FEATURE_BASIC_BIT",    "VK_SUBGROUP_FEATURE_VOTE_BIT",          "VK_SUBGROUP_FEATURE_ARITHMETIC_BIT",
    "VK_SUBGROUP_FEATURE_BALLOT_BIT",   "VK_SUBGROUP_FEATURE_SHUFFLE_BIT",       "VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT",
    "VK_SUBGROUP_FEATURE_CLUSTERED_BIT", "VK_SUBGROUP_FEATURE_QUAD_BIT",
};
/** @brief The VkShaderStageFlagBits names by bit, through the task and mesh stages, which device.json must name too. */
static const char *const stages[] = {
    "VK_SHADER_STAGE_VERTEX_BIT",   "VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT", "VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT",
    "VK_SHADER_STAGE_GEOMETRY_BIT", "VK_SHADER_STAGE_FRAGMENT_BIT",             "VK_SHADER_STAGE_COMPUTE_BIT",
    "VK_SHADER_STAGE_TASK_BIT_EXT", "VK_SHADER_STAGE_MESH_BIT_EXT",
};

const char *nvn_vk_stage_flag_name(uint32_t bit)
{
    return bit < sizeof stages / sizeof stages[0] ? stages[bit] : NULL;
}

static const char *driver_name(uint32_t id)
{
    static const char *const names[] = {
        [1] = "VK_DRIVER_ID_AMD_PROPRIETARY",     [2] = "VK_DRIVER_ID_AMD_OPEN_SOURCE",
        [3] = "VK_DRIVER_ID_MESA_RADV",           [4] = "VK_DRIVER_ID_NVIDIA_PROPRIETARY",
        [5] = "VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS", [6] = "VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA",
        [7] = "VK_DRIVER_ID_IMAGINATION_PROPRIETARY", [8] = "VK_DRIVER_ID_QUALCOMM_PROPRIETARY",
        [9] = "VK_DRIVER_ID_ARM_PROPRIETARY",     [10] = "VK_DRIVER_ID_GOOGLE_SWIFTSHADER",
        [11] = "VK_DRIVER_ID_GGP_PROPRIETARY",    [12] = "VK_DRIVER_ID_BROADCOM_PROPRIETARY",
        [13] = "VK_DRIVER_ID_MESA_LLVMPIPE",      [14] = "VK_DRIVER_ID_MOLTENVK",
        [15] = "VK_DRIVER_ID_COREAVI_PROPRIETARY", [16] = "VK_DRIVER_ID_JUICE_PROPRIETARY",
        [17] = "VK_DRIVER_ID_VERISILICON_PROPRIETARY", [18] = "VK_DRIVER_ID_MESA_TURNIP",
        [19] = "VK_DRIVER_ID_MESA_V3DV",          [20] = "VK_DRIVER_ID_MESA_PANVK",
        [21] = "VK_DRIVER_ID_SAMSUNG_PROPRIETARY", [22] = "VK_DRIVER_ID_MESA_VENUS",
        [23] = "VK_DRIVER_ID_MESA_DOZEN",         [24] = "VK_DRIVER_ID_MESA_NVK",
        [25] = "VK_DRIVER_ID_IMAGINATION_OPEN_SOURCE_MESA", [26] = "VK_DRIVER_ID_MESA_HONEYKRISP",
    };
    return id < sizeof names / sizeof names[0] && names[id] ? names[id] : "VK_DRIVER_ID_UNKNOWN";
}

#define B(v) ((v) ? "true" : "false")

/**
 * @brief Runs one variant of probe.comp over the n32 words at w (a staging
 * buffer the probe reads and writes) with push constants n and m, as
 * `groups` workgroups, with full subgroups of `subgroup` invocations
 * required when it is not 0. False when the device cannot run it.
 */
static bool run_probe(const uint32_t *code, size_t size, staging *buf, uint32_t n, uint32_t m, uint32_t groups,
                      uint32_t subgroup)
{
    bool ok = false;
    VkShaderModule sm = 0;
    VkDescriptorSetLayout dsl = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    VkDescriptorPool dp = 0;
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = size,
                                     .pCode = code };
    VkDescriptorSetLayoutBinding b = { .binding = 0,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                       .descriptorCount = 1,
                                       .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 1,
                                            .pBindings = &b };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = 2 * sizeof(uint32_t) };
    VkDescriptorPoolSize ps = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1 };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = 1,
                                       .poolSizeCount = 1,
                                       .pPoolSizes = &ps };
    rl_spirv_check(smi.pCode, smi.codeSize / 4, "a texture copy program");
    if (VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm) != VK_SUCCESS ||
        VK(vkCreateDescriptorSetLayout)(g.dev, &dli, NULL, &dsl) != VK_SUCCESS)
        goto out;
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 1,
                                       .pSetLayouts = &dsl,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    if (VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl) != VK_SUCCESS)
        goto out;
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main" },
                                        .layout = pl };
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
        .requiredSubgroupSize = subgroup
    };
    if (subgroup) {
        cpi.stage.pNext = &rs;
        cpi.stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
    }
    if (VK(vkCreateComputePipelines)(g.dev, 0, 1, &cpi, NULL, &pipe) != VK_SUCCESS ||
        VK(vkCreateDescriptorPool)(g.dev, &dpi, NULL, &dp) != VK_SUCCESS)
        goto out;
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = dp,
                                        .descriptorSetCount = 1,
                                        .pSetLayouts = &dsl };
    if (VK(vkAllocateDescriptorSets)(g.dev, &dai, &set) != VK_SUCCESS)
        goto out;
    VkDescriptorBufferInfo bi = { .buffer = buf->buf, .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet wd = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = set,
                                .descriptorCount = 1,
                                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                .pBufferInfo = &bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &wd, 0, NULL);
    VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                     .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    nvn_dyn_reset();
    if (VK(vkResetCommandBuffer)(g.cb, 0) != VK_SUCCESS || VK(vkBeginCommandBuffer)(g.cb, &cbi) != VK_SUCCESS)
        goto out;
    uint32_t pc[2] = { n, m };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdBindDescriptorSets)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    VK(vkCmdDispatch)(g.cb, groups, 1, 1);
    nvn_vk_barrier(g.cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g.cb };
    submit_drain();
    ok = VK(vkEndCommandBuffer)(g.cb) == VK_SUCCESS && VK(vkResetFences)(g.dev, 1, &g.fence) == VK_SUCCESS &&
         guest_submit(&si) == VK_SUCCESS &&
         rl_vkdev_result(VK(vkWaitForFences)(g.dev, 1, &g.fence, VK_TRUE, UINT64_MAX)) == VK_SUCCESS;
out:
    if (dp)
        VK(vkDestroyDescriptorPool)(g.dev, dp, NULL);
    if (pipe)
        VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    if (pl)
        VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    if (dsl)
        VK(vkDestroyDescriptorSetLayout)(g.dev, dsl, NULL);
    if (sm)
        VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    return ok;
}

/**
 * @brief Whether every NaN the device's single-precision add, multiply,
 * fused multiply-add, NMin and NMax produce is 0x7fffffff, the SM86 result,
 * under each set of execution modes the translator may emit on this device
 * (SignedZeroInfNanPreserve, with and without DenormPreserve, OpFmaKHR when
 * it has it): runs probe.comp over NaN payloads, signaling NaNs, infinity
 * times zero and opposite infinities (nvn_probe_nan_check). False when the
 * device lacks SignedZeroInfNanPreserve or a probe cannot run.
 */
/** @brief Whether GLSL Fma on the device is a fused multiply-add, which the translator then uses in place of OpFmaKHR (probe.comp GFMA32). */
static bool probe_glsl_fma32(bool szinp)
{
    if (!szinp)
        return false;
    uint32_t rows = nvn_probe_gfma_rows();
    staging buf;
    if (!nvn_vk_staging_new(&buf, 16ull * rows))
        return false;
    uint32_t *w = (uint32_t *)(void *)buf.map;
    memset(w, 0, 16ull * rows);
    nvn_probe_gfma_input(w);
    bool ok = run_probe(nvn_probe_gfma, sizeof nvn_probe_gfma, &buf, rows, 0, (rows + 63) / 64, 0) &&
              rl_vkdev_read_begin(NULL, NULL) == RLVK_SUCCESS;
    if (ok) {
        ok = nvn_probe_gfma_check(w);
        rl_vkdev_read_end();
    }
    nvn_vk_staging_free(&buf);
    return ok;
}

static bool probe_canonical_nan(bool szinp, bool dp32, bool fma32)
{
    if (!szinp)
        return false;
    uint32_t rows = nvn_probe_nan_rows();
    staging buf;
    if (!nvn_vk_staging_new(&buf, 8ull * rows * sizeof(uint32_t)))
        return false;
    uint32_t *w = (uint32_t *)(void *)buf.map;
    struct { const uint32_t *code; size_t size; bool on; } v[] = {
        { nvn_probe_nan, sizeof nvn_probe_nan, true },
        { nvn_probe_nan_dp, sizeof nvn_probe_nan_dp, dp32 },
        { nvn_probe_nan_fma, sizeof nvn_probe_nan_fma, fma32 },
        { nvn_probe_nan_dp_fma, sizeof nvn_probe_nan_dp_fma, dp32 && fma32 },
    };
    bool ok = true;
    for (size_t k = 0; ok && k < sizeof v / sizeof v[0]; k++) {
        if (!v[k].on)
            continue;
        memset(w, 0, 8ull * rows * sizeof(uint32_t));
        nvn_probe_nan_input(w);
        ok = run_probe(v[k].code, v[k].size, &buf, rows, 0, (rows + 63) / 64, 0) &&
             rl_vkdev_read_begin(NULL, NULL) == RLVK_SUCCESS;
        if (ok) {
            ok = nvn_probe_nan_check(w);
            rl_vkdev_read_end();
        }
    }
    nvn_vk_staging_free(&buf);
    return ok;
}

/**
 * @brief What the device's single-precision add and multiply do with denormals: runs the DEN32 variant of probe.comp
 * (SignedZeroInfNanPreserve and no denormal mode, the modes the translator emits for a device with no denormal
 * promise) over denormal inputs and results and compares every result with the SM86 flushing model and with IEEE 754
 * (nvn_probe_denorm_check): 1 flush, 2 keep, 0 neither. With dp32 (the device lists DenormPreserve) it also runs the
 * DEN32 DP32 variant and sets *preserve_mode when that keeps denormals; with ftz32 (the device lists DenormFlushToZero)
 * the DEN32 FTZ32 variant, setting *flush_mode when that follows the SM86 flushing model exactly.
 */
static uint32_t probe_denorm32(bool szinp, bool dp32, bool ftz32, bool *preserve_mode, bool *flush_mode,
                               nvn_denorm_class *cls)
{
    *preserve_mode = false;
    *flush_mode = false;
    *cls = (nvn_denorm_class){ 0, 0, 255, 0 };
    if (!szinp)
        return 0;
    uint32_t rows = nvn_probe_denorm_rows(), kind = 0;
    staging buf;
    if (!nvn_vk_staging_new(&buf, 4ull * rows * sizeof(uint32_t)))
        return 0;
    uint32_t *w = (uint32_t *)(void *)buf.map;
    for (int mode = 0; mode < 3; mode++) {
        if ((mode == 1 && !dp32) || (mode == 2 && !ftz32))
            continue;
        memset(w, 0, 4ull * rows * sizeof(uint32_t));
        nvn_probe_denorm_input(w);
        const uint32_t *code = mode == 1 ? nvn_probe_den_dp : mode == 2 ? nvn_probe_den_ftz : nvn_probe_den;
        size_t size = mode == 1 ? sizeof nvn_probe_den_dp : mode == 2 ? sizeof nvn_probe_den_ftz : sizeof nvn_probe_den;
        if (!run_probe(code, size, &buf, rows, 0, (rows + 63) / 64, 0))
            continue;
        nvn_denorm_class c;
        if (rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
            continue;
        uint32_t got = nvn_probe_denorm_check(w, rows, &c);
        rl_vkdev_read_end();
        if (mode == 1) {
            *preserve_mode = got == 2;
        } else if (mode == 2) {
            *flush_mode = got == 1;
        } else {
            kind = got;
            *cls = c;
        }
    }
    nvn_vk_staging_free(&buf);
    return kind;
}

/**
 * @brief Whether the device's half-precision add, multiply, OpFmaKHR and
 * conversions, under the execution modes of the translator's native halves,
 * give exact binary16 results with denormals and round to nearest even
 * (NaN payloads aside): runs the F16 variant of probe.comp and checks every
 * result (nvn_probe_f16_check). Only asked when the device reports every
 * feature and property those halves need, since a driver may report them
 * and still flush or round otherwise.
 */
static bool probe_exact_f16(void)
{
    uint32_t words = nvn_probe_f16_words();
    staging buf;
    if (!nvn_vk_staging_new(&buf, (uint64_t)words * sizeof(uint32_t)))
        return false;
    uint32_t *w = (uint32_t *)(void *)buf.map;
    memset(w, 0, (uint64_t)words * sizeof(uint32_t));
    nvn_probe_f16_input(w);
    uint32_t bad = UINT32_MAX;
    if (run_probe(nvn_probe_f16, sizeof nvn_probe_f16, &buf, nvn_probe_f16_rows(), nvn_probe_f16_convs(), 32768 / 64, 0) &&
        rl_vkdev_read_begin(NULL, NULL) == RLVK_SUCCESS) {
        bad = nvn_probe_f16_check(w);
        rl_vkdev_read_end();
    }
    if (bad)
        rl_log(RL_LOG_INFO, "nvn", "%s: half-precision probe off in %u results; halves stay integer code", g.name, bad);
    nvn_vk_staging_free(&buf);
    return bad == 0;
}

/** @brief Whether the device lists a half-precision subgroup cooperative matrix multiply-add of shape m x n x k. */
static bool has_coop_shape(const coop_props *p, uint32_t count, uint32_t m, uint32_t n, uint32_t k, uint32_t acc)
{
    for (uint32_t i = 0; i < count; i++)
        if (p[i].m == m && p[i].n == n && p[i].k == k && !p[i].a_type && !p[i].b_type && p[i].c_type == acc &&
            p[i].result_type == acc && !p[i].saturating && p[i].scope == 3)
            return true;
    return false;
}

/**
 * @brief Whether VK_KHR_cooperative_matrix gives the SM86 HMMA.F16 results
 * when the translator builds its matrices from the guest's registers: runs
 * the HMMA variant of probe.comp on full 32-wide subgroups and checks every
 * output word against the HMMA model (nvn_probe_hmma_check), so that both
 * the arithmetic and the lane layout are measured. Only asked when the
 * device has the extension, the Vulkan memory model at device scope, native
 * halves and 32-wide compute subgroups, and lists both shapes.
 */
static bool probe_hmma_coop(bool usable, bool *wave32)
{
    uint32_t count = 0;
    if (!usable || !coop_props_fn || coop_props_fn(g.phys, &count, NULL) != VK_SUCCESS || !count)
        return false;
    coop_props *p = calloc(count, sizeof *p);
    if (!p)
        return false;
    for (uint32_t i = 0; i < count; i++)
        p[i].sType = STYPE_COOPERATIVE_MATRIX_PROPS;
    bool ok = coop_props_fn(g.phys, &count, p) == VK_SUCCESS;
    /* Component types 0/1 are float16/float32. Correction converts between both accumulator types. */
    *wave32 = ok && has_coop_shape(p, count, 16, 16, 16, 0) && has_coop_shape(p, count, 16, 16, 16, 1);
    bool shapes = ok && has_coop_shape(p, count, 16, 8, 16, 0) && has_coop_shape(p, count, 16, 8, 8, 0);
    free(p);
    if (!shapes)
        return false;
    uint32_t words = nvn_probe_hmma_words(), tiles = nvn_probe_hmma_tiles();
    staging buf;
    if (!nvn_vk_staging_new(&buf, (uint64_t)words * sizeof(uint32_t)))
        return false;
    uint32_t *w = (uint32_t *)(void *)buf.map;
    memset(w, 0, (uint64_t)words * sizeof(uint32_t));
    nvn_probe_hmma_input(w);
    uint32_t bad = UINT32_MAX;
    if (run_probe(nvn_probe_hmma, sizeof nvn_probe_hmma, &buf, tiles, tiles, 2 * tiles, 32) &&
        rl_vkdev_read_begin(NULL, NULL) == RLVK_SUCCESS) {
        bad = nvn_probe_hmma_check(w);
        rl_vkdev_read_end();
    }
    if (bad)
        rl_log(RL_LOG_INFO, "nvn", "%s: cooperative matrix HMMA probe off in %u words; HMMA stays exact code", g.name,
               bad);
    nvn_vk_staging_free(&buf);
    return bad == 0;
}

/**
 * @brief Writes what the host device reports that the SM86 translator reads, as the trimmed Vulkan profiles JSON
 * its host capabilities use, to <shader folder>/device.json.
 */
static void write_caps(void)
{
    ext_features clock = { .sType = STYPE_SHADER_CLOCK }, afloat = { .sType = STYPE_ATOMIC_FLOAT };
    ext_features i64 = { .sType = STYPE_IMAGE_ATOMIC_INT64 }, recon = { .sType = STYPE_MAXIMAL_RECONVERGENCE };
    ext_features fma = { .sType = STYPE_SHADER_FMA }, coop = { .sType = STYPE_COOPERATIVE_MATRIX };
    VkPhysicalDeviceVulkan13Features f13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features f12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &f13 };
    VkPhysicalDeviceVulkan11Features f11 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12 };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11 };
    ext_features mesh = { .sType = STYPE_MESH_SHADER };
    mesh_props mp = { .sType = STYPE_MESH_SHADER_PROPS };
    VkPhysicalDeviceVulkan13Properties p13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES };
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, .pNext = &p13 };
    VkPhysicalDeviceVulkan11Properties p11 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, .pNext = &p12 };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p11 };
    uint32_t n = 0;
    VK(vkEnumerateDeviceExtensionProperties)(g.phys, NULL, &n, NULL);
    VkExtensionProperties *ext = calloc(n + 1, sizeof *ext);
    if (!ext)
        return;
    VK(vkEnumerateDeviceExtensionProperties)(g.phys, NULL, &n, ext);
    static const char *const wanted[] = { "VK_EXT_shader_atomic_float", "VK_EXT_shader_image_atomic_int64",
                                          "VK_KHR_shader_clock", "VK_KHR_shader_fma",
                                          "VK_KHR_shader_maximal_reconvergence", "VK_KHR_cooperative_matrix",
                                          "VK_EXT_mesh_shader" };
    bool has[7] = { false };
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t k = 0; k < 7; k++)
            has[k] |= !strcmp(ext[i].extensionName, wanted[k]);
    has[6] &= g.mesh_shader;
    ext_features *chain[] = { has[2] ? &clock : NULL, has[0] ? &afloat : NULL, has[1] ? &i64 : NULL,
                              has[4] ? &recon : NULL, has[3] ? &fma : NULL, has[5] ? &coop : NULL,
                              has[6] ? &mesh : NULL };
    for (uint32_t k = 0; k < 7; k++)
        if (chain[k]) {
            chain[k]->pNext = f13.pNext;
            f13.pNext = chain[k];
        }
    if (has[6])
        p13.pNext = &mp;
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &f2);
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
    if (!has[6]) {
        uint32_t stages_off = VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT;
        p11.subgroupSupportedStages &= ~stages_off;
        p13.requiredSubgroupSizeStages &= ~stages_off;
    }
    bool sub32 = f13.subgroupSizeControl && f13.computeFullSubgroups && p13.minSubgroupSize <= 32 &&
                 p13.maxSubgroupSize >= 32 && (p13.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT);
    bool wave32 = false;
    g.probes.hmma_coop = probe_hmma_coop(has[5] && coop.b[0] && f12.vulkanMemoryModel &&
                                         f12.vulkanMemoryModelDeviceScope && f12.shaderFloat16 && sub32, &wave32);
    bool half = f12.shaderFloat16 && p12.shaderDenormPreserveFloat16 && p12.shaderRoundingModeRTEFloat16 &&
                p12.shaderSignedZeroInfNanPreserveFloat16 && p12.shaderSignedZeroInfNanPreserveFloat32 && has[3] &&
                fma.b[0];
    g.probes.canonical_nan32 = probe_canonical_nan(p12.shaderSignedZeroInfNanPreserveFloat32,
                                                   p12.shaderDenormPreserveFloat32, has[3] && fma.b[1]);
    g.probes.glsl_fma32 = probe_glsl_fma32(p12.shaderSignedZeroInfNanPreserveFloat32);
    nvn_denorm_class dc;
    g.probes.denorm32 = probe_denorm32(p12.shaderSignedZeroInfNanPreserveFloat32, p12.shaderDenormPreserveFloat32,
                                       p12.shaderDenormFlushToZeroFloat32, &g.probes.denorm_preserve_mode32,
                                       &g.probes.denorm_flush_mode32, &dc);
    g.probes.denorm_add_flush = dc.add_models & 1;
    g.probes.denorm_mul_fix = dc.mul_fix;
    g.probes.exact_f16 = half && probe_exact_f16();
    caps_text json = { 0 };
    caps_text *f = &json;
    const VkPhysicalDeviceLimits *l = &p2.properties.limits;
    caps_append(f, "{\n \"capabilities\": {\n  \"device\": {\n   \"extensions\": {");
    bool first = true;
    for (uint32_t k = 0; k < 7; k++)
        for (uint32_t i = 0; i < n; i++)
            if (has[k] && !strcmp(ext[i].extensionName, wanted[k])) {
                caps_append(f, "%s\n    \"%s\": %u", first ? "" : ",", wanted[k], ext[i].specVersion);
                first = false;
                break;
            }
    /* Transform feedback as the device was made with it (g.transform_feedback): the translation declares a vertex,
     * tessellation or geometry program's captured outputs only for a device that has it. */
    for (uint32_t i = 0; g.transform_feedback && i < n; i++)
        if (!strcmp(ext[i].extensionName, "VK_EXT_transform_feedback")) {
            caps_append(f, "%s\n    \"VK_EXT_transform_feedback\": %u", first ? "" : ",", ext[i].specVersion);
            first = false;
            break;
        }
    for (uint32_t i = 0; g.pixel_interlock && i < n; i++)
        if (!strcmp(ext[i].extensionName, "VK_EXT_fragment_shader_interlock")) {
            caps_append(f, "%s\n    \"VK_EXT_fragment_shader_interlock\": %u", first ? "" : ",", ext[i].specVersion);
            first = false;
            break;
        }
    caps_append(f, "\n   },\n   \"features\": {\n");
    caps_append(f, "    \"VkPhysicalDeviceFeatures\": { \"shaderInt64\": %s },\n", B(f2.features.shaderInt64));
    caps_append(f, "    \"VkPhysicalDeviceShaderAtomicFloatFeaturesEXT\": { \"shaderBufferFloat32AtomicAdd\": %s },\n",
            B(afloat.b[1]));
    caps_append(f, "    \"VkPhysicalDeviceShaderClockFeaturesKHR\": { \"shaderDeviceClock\": %s, \"shaderSubgroupClock\": %s },\n",
            B(clock.b[1]), B(clock.b[0]));
    caps_append(f, "    \"VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT\": { \"shaderImageInt64Atomics\": %s },\n",
            B(i64.b[0]));
    caps_append(f,
            "    \"VkPhysicalDeviceShaderFmaFeaturesKHR\": { \"shaderFmaFloat16\": %s, \"shaderFmaFloat32\": %s, "
            "\"shaderFmaFloat64\": %s },\n",
            B(fma.b[0]), B(fma.b[1]), B(fma.b[2]));
    caps_append(f,
            "    \"VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR\": { \"shaderMaximalReconvergence\": %s },\n",
            B(recon.b[0]));
    caps_append(f,
            "    \"VkPhysicalDeviceVulkan12Features\": { \"bufferDeviceAddress\": %s, \"shaderBufferInt64Atomics\": %s, "
            "\"shaderSharedInt64Atomics\": %s, \"shaderFloat16\": %s, \"storageBuffer8BitAccess\": %s },\n",
            B(f12.bufferDeviceAddress), B(f12.shaderBufferInt64Atomics), B(f12.shaderSharedInt64Atomics),
            B(f12.shaderFloat16), B(f12.storageBuffer8BitAccess));
    caps_append(f, "    \"VkPhysicalDeviceVulkan11Features\": { \"storageBuffer16BitAccess\": %s },\n",
            B(f11.storageBuffer16BitAccess));
    caps_append(f,
            "    \"VkPhysicalDeviceVulkan13Features\": { \"computeFullSubgroups\": %s, \"shaderDemoteToHelperInvocation\": "
            "%s, \"subgroupSizeControl\": %s }",
            B(f13.computeFullSubgroups), B(f13.shaderDemoteToHelperInvocation), B(f13.subgroupSizeControl));
    if (has[6])
        caps_append(f, ",\n    \"VkPhysicalDeviceMeshShaderFeaturesEXT\": { \"taskShader\": %s, \"meshShader\": %s }",
                B(mesh.b[0]), B(mesh.b[1]));
    if (g.transform_feedback)
        caps_append(f, ",\n    \"VkPhysicalDeviceTransformFeedbackFeaturesEXT\": { \"transformFeedback\": true }");
    if (g.pixel_interlock)
        caps_append(f, ",\n    \"VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT\": { \"fragmentShaderPixelInterlock\": true }");
    /* Required for table compatibility, unlike advisory numerical probes. */
    uint32_t id = p2.properties.deviceID;
    bool rdna3 = p2.properties.vendorID == 0x1002 && p12.driverID == VK_DRIVER_ID_MESA_RADV &&
                 (id == 0x744c || id == 0x747e || id == 0x7480 || id == 0x15bf || id == 0x15c8);
    caps_append(f, ",\n    \"ReliftMatrixFeatures\": { \"rdna3Wave32Matrix\": %s }", B(rdna3 && wave32));
    caps_append(f, "\n   },\n   \"properties\": {\n");
    caps_append(f,
            "    \"VkPhysicalDeviceProperties\": { \"deviceID\": %u, \"deviceName\": \"%s\", \"vendorID\": %u, \"limits\": "
            "{ \"maxComputeSharedMemorySize\": %u, \"maxComputeWorkGroupInvocations\": %u, \"maxComputeWorkGroupSize\": "
            "[%u, %u, %u], \"maxStorageBufferRange\": %u, \"standardSampleLocations\": %s, "
            "\"framebufferColorSampleCounts\": %u } },\n",
            p2.properties.deviceID, p2.properties.deviceName, p2.properties.vendorID, l->maxComputeSharedMemorySize,
            l->maxComputeWorkGroupInvocations, l->maxComputeWorkGroupSize[0], l->maxComputeWorkGroupSize[1],
            l->maxComputeWorkGroupSize[2], l->maxStorageBufferRange, B(l->standardSampleLocations),
            (unsigned)l->framebufferColorSampleCounts);
    caps_append(f, "    \"VkPhysicalDeviceVulkan11Properties\": { \"subgroupSize\": %u, ", p11.subgroupSize);
    json_flags(f, "subgroupSupportedOperations", p11.subgroupSupportedOperations, subgroup_ops, 8);
    caps_append(f, ", ");
    json_flags(f, "subgroupSupportedStages", p11.subgroupSupportedStages, stages, sizeof stages / sizeof stages[0]);
    caps_append(f,
            " },\n    \"VkPhysicalDeviceVulkan12Properties\": { \"driverID\": \"%s\", "
            "\"maxDescriptorSetUpdateAfterBindSampledImages\": %u, \"maxDescriptorSetUpdateAfterBindSamplers\": %u, "
            "\"maxPerStageDescriptorUpdateAfterBindStorageBuffers\": %u, \"shaderDenormFlushToZeroFloat32\": %s, "
            "\"shaderDenormPreserveFloat32\": %s, \"shaderSignedZeroInfNanPreserveFloat32\": %s, "
            "\"shaderDenormPreserveFloat16\": %s, \"shaderRoundingModeRTEFloat16\": %s, "
            "\"shaderSignedZeroInfNanPreserveFloat16\": %s },\n",
            driver_name(p12.driverID), p12.maxDescriptorSetUpdateAfterBindSampledImages,
            p12.maxDescriptorSetUpdateAfterBindSamplers, p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers,
            B(p12.shaderDenormFlushToZeroFloat32), B(p12.shaderDenormPreserveFloat32),
            B(p12.shaderSignedZeroInfNanPreserveFloat32), B(p12.shaderDenormPreserveFloat16),
            B(p12.shaderRoundingModeRTEFloat16), B(p12.shaderSignedZeroInfNanPreserveFloat16));
    caps_append(f,
            "    \"ReliftDeviceProbes\": { \"canonicalNan32\": %s, \"exactFloat16\": %s, \"hmmaCooperativeMatrix\": "
            "%s, \"denormDefault32\": %u, \"denormPreserveMode32\": %s, \"denormAddFlush32\": %s, "
            "\"denormMulFix32\": %u, \"denormFlushMode32\": %s, \"glslFmaFused32\": %s, \"guestMemoryMirrored\": %s, \"integerSamplerBank\": %s },\n",
            B(g.probes.canonical_nan32), B(g.probes.exact_f16), B(g.probes.hmma_coop), g.probes.denorm32,
            B(g.probes.denorm_preserve_mode32), B(g.probes.denorm_add_flush), g.probes.denorm_mul_fix,
            B(g.probes.denorm_flush_mode32), B(g.probes.glsl_fma32), B(nvn_pools_may_mirror(g.host_import)),
            B(g.integer_sampler_bank));
    caps_append(f, "    \"VkPhysicalDeviceVulkan13Properties\": { \"maxSubgroupSize\": %u, \"minSubgroupSize\": %u, ",
            p13.maxSubgroupSize, p13.minSubgroupSize);
    json_flags(f, "requiredSubgroupSizeStages", p13.requiredSubgroupSizeStages, stages, sizeof stages / sizeof stages[0]);
    caps_append(f, " }");
    if (has[6])
        caps_append(f,
                ",\n    \"VkPhysicalDeviceMeshShaderPropertiesEXT\": { \"maxTaskWorkGroupInvocations\": %u, "
                "\"maxTaskPayloadSize\": %u, \"maxMeshWorkGroupInvocations\": %u, \"maxMeshSharedMemorySize\": %u, "
                "\"maxMeshOutputVertices\": %u, \"maxMeshOutputPrimitives\": %u }",
                mp.w[4], mp.w[8], mp.w[15], mp.w[19], mp.w[24], mp.w[25]);
    caps_append(f, "\n   }\n  }\n },\n \"source\": \"relift runtime, %s\"\n}\n", g.name);
    free(ext);
    if (json.len >= sizeof json.text) {
        rl_log(RL_LOG_ERROR, "nvn", "device description too long: not translating");
        return;
    }
    nvn_shader_set_device(json.text);
    char path[1024], output[1024];
    const char *dir = nvn_shader_dir();
    if (!dir) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot write device.json: no per-user data directory; set RELIFT_NVN_SHADERS");
        return;
    }
    int len = snprintf(path, sizeof path, "%s/device.json", dir);
    if (len < 0 || len >= (int)sizeof path || !rl_file_save_cli_path(output, sizeof output, path)) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot write device.json: invalid or too long shader directory: %s", dir);
        return;
    }
    nvn_mkdirs(dir);
    rl_file_save save;
    FILE *file = rl_file_save_begin(&save, output, NULL);
    if (!file) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot write %s: %s", path, strerror(errno));
        return;
    }
    bool ok = fwrite(json.text, 1, json.len, file) == json.len;
    if (!rl_file_save_complete(rl_file_save_end_if_changed(&save, ok)))
        rl_log(RL_LOG_ERROR, "nvn", "cannot write %s", path);
}

bool nvn_vk_denorm_stress(uint32_t rows, uint32_t seed, nvn_denorm_class *out)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok || rows > 65535u * 64u)
        return false;
    staging buf;
    if (!nvn_vk_staging_new(&buf, 16ull * rows))
        return false;
    uint32_t *w = (uint32_t *)(void *)buf.map;
    memset(w, 0, 16ull * rows);
    nvn_probe_denorm_random(w, rows, seed);
    bool ok = run_probe(nvn_probe_den, sizeof nvn_probe_den, &buf, rows, 0, (rows + 63) / 64, 0);
    ok = ok && rl_vkdev_read_begin(NULL, NULL) == RLVK_SUCCESS;
    if (ok) {
        nvn_probe_denorm_check(w, rows, out);
        rl_vkdev_read_end();
    }
    nvn_vk_staging_free(&buf);
    return ok;
}

bool nvn_vk_probes(nvn_probes *out)
{
    pthread_once(&g.once, bring_up);
    *out = g.probes;
    out->counter_queries = g.query_ok;
    out->conditional_rendering = g.cond_render;
    out->timelines = g.timeline_ok;
    out->transform_feedback = g.transform_feedback;
    return g.ok;
}

int nvn_vk_probe_status(nvn_probes *out)
{
    if (nvn_vk_probes(out))
        return g_timeline_setup_failed ? -1 : 1;
    return rl_vkdev_probe() == 0 ? 0 : -1;
}

static void lp_wait_off(void);

bool nvn_vk_ready(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return false;
    bool was_left = nvn_core_left();
    if (pthread_mutex_trylock(&g.lock) != 0) {
        nvn_core_leave();
        pthread_mutex_lock(&g.lock);
    }
    lp_wait_off();
    bool ok = nvn_draw_layouts();
    pthread_mutex_unlock(&g.lock);
    if (!was_left)
        nvn_core_return();
    return ok;
}

/**
 * @brief The shader tables are checked once, at the layer's first call, not at the first program a draw meets: tables
 * of another translator or for another device refuse the run here, naming themselves, before the game has run for
 * minutes (a run died 60 s in on the first program). A translation that is making the tables is waited for.
 */
static pthread_once_t g_tables_once = PTHREAD_ONCE_INIT;
static char g_tables_why[3072];
static bool g_tables_ok = true;

static void check_tables_once(void)
{
    if (nvn_generation() != 2)
        return;
    g_tables_ok = nvn_shader_stamp_check(g_tables_why, sizeof g_tables_why);
}

static bool up(rl_ctx *c)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok) {
        rl_guest_fatal(c, "nvn", "the NVN2 layer needs a host Vulkan 1.3 device with dynamic rendering");
        return g.ok;
    }
    pthread_once(&g_tables_once, check_tables_once);
    if (!g_tables_ok) {
        rl_guest_fatal(c, "nvn", "%s", g_tables_why);
        return false;
    }
    nvn_warm_launch();
    return g.ok;
}

VkFormat nvn_vk_depth24_pick(VkFormatFeatureFlags d24s8)
{
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    return (d24s8 & need) == need ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
}

/**
 * @brief The host format of the console's 24-bit depth with 8-bit stencil: D24S8 where the device samples and renders it,
 * else D32 float with 8-bit stencil, which holds every 24-bit depth value (RDNA GPUs have no D24S8). Chosen once.
 */
static VkFormat depth24_stencil8_format(void)
{
    static VkFormat chosen;
    if (!chosen) {
        if (NVN_OWNER("a depth format cache miss"))
            return VK_FORMAT_UNDEFINED;
        VkFormatProperties fp;
        VK(vkGetPhysicalDeviceFormatProperties)(g.phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
        chosen = nvn_vk_depth24_pick(fp.optimalTilingFeatures);
        if (chosen != VK_FORMAT_D24_UNORM_S8_UINT)
            rl_log(RL_LOG_INFO, "nvn", "the device has no 24-bit depth with stencil: depth24_stencil8 images use 32-bit float depth");
    }
    return chosen;
}

static bool combine_s8, combine_d24;

static bool needs_combined_depth(VkFormat native)
{
    if (!g.phys || !g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties])
        return false;
    const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkFormatProperties properties;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, native, &properties);
    return (properties.optimalTilingFeatures & required) != required;
}

void nvn_vk_probe_depth_variants(void)
{
    combine_s8 = needs_combined_depth(VK_FORMAT_S8_UINT);
    combine_d24 = needs_combined_depth(VK_FORMAT_X8_D24_UNORM_PACK32);
}

static VkFormat depth_variant(VkFormat native, VkImageAspectFlags *aspect)
{
    if (!(native == VK_FORMAT_S8_UINT ? combine_s8 : combine_d24))
        return native;
    *aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    return VK_FORMAT_D32_SFLOAT_S8_UINT;
}

VkFormat nvn_vk_format(uint32_t f, VkImageAspectFlags *aspect)
{
    *aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    switch (f) {
    case 1: return VK_FORMAT_R8_UNORM;
    case 2: return VK_FORMAT_R8_SNORM;
    case 3: return VK_FORMAT_R8_UINT;
    case 4: return VK_FORMAT_R8_SINT;
    case 5: return VK_FORMAT_R16_SFLOAT;
    case 6: return VK_FORMAT_R16_UNORM;
    case 7: return VK_FORMAT_R16_SNORM;
    case 8: return VK_FORMAT_R16_UINT;
    case 9: return VK_FORMAT_R16_SINT;
    case 10: return VK_FORMAT_R32_SFLOAT;
    case 11: return VK_FORMAT_R32_UINT;
    case 12: return VK_FORMAT_R32_SINT;
    case 13: return VK_FORMAT_R8G8_UNORM;
    case 14: return VK_FORMAT_R8G8_SNORM;
    case 15: return VK_FORMAT_R8G8_UINT;
    case 16: return VK_FORMAT_R8G8_SINT;
    case 17: return VK_FORMAT_R16G16_SFLOAT;
    case 18: return VK_FORMAT_R16G16_UNORM;
    case 19: return VK_FORMAT_R16G16_SNORM;
    case 20: return VK_FORMAT_R16G16_UINT;
    case 21: return VK_FORMAT_R16G16_SINT;
    case 22: return VK_FORMAT_R32G32_SFLOAT;
    case 23: return VK_FORMAT_R32G32_UINT;
    case 24: return VK_FORMAT_R32G32_SINT;
    /* A sampled RGB texel is staged in the RGBA format of its numeric type. */
    case 0x19: return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x1a: return VK_FORMAT_R8G8B8A8_SNORM;
    case 0x1b: return VK_FORMAT_R8G8B8A8_UINT;
    case 0x1c: return VK_FORMAT_R8G8B8A8_SINT;
    case 0x1d: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x1e: return VK_FORMAT_R16G16B16A16_UNORM;
    case 0x1f: return VK_FORMAT_R16G16B16A16_SNORM;
    case 0x20: return VK_FORMAT_R16G16B16A16_UINT;
    case 0x21: return VK_FORMAT_R16G16B16A16_SINT;
    case 0x22: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 0x23: return VK_FORMAT_R32G32B32A32_UINT;
    case 0x24: return VK_FORMAT_R32G32B32A32_SINT;
    case 37: return VK_FORMAT_R8G8B8A8_UNORM;
    case 38: return VK_FORMAT_R8G8B8A8_SNORM;
    case 39: return VK_FORMAT_R8G8B8A8_UINT;
    case 40: return VK_FORMAT_R8G8B8A8_SINT;
    case 41: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 42: return VK_FORMAT_R16G16B16A16_UNORM;
    case 43: return VK_FORMAT_R16G16B16A16_SNORM;
    case 44: return VK_FORMAT_R16G16B16A16_UINT;
    case 45: return VK_FORMAT_R16G16B16A16_SINT;
    case 46: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 47: return VK_FORMAT_R32G32B32A32_UINT;
    case 48: return VK_FORMAT_R32G32B32A32_SINT;
    case 0x31: *aspect = VK_IMAGE_ASPECT_STENCIL_BIT; return depth_variant(VK_FORMAT_S8_UINT, aspect);
    case 50: *aspect = VK_IMAGE_ASPECT_DEPTH_BIT; return VK_FORMAT_D16_UNORM;
    case 0x33: *aspect = VK_IMAGE_ASPECT_DEPTH_BIT; return depth_variant(VK_FORMAT_X8_D24_UNORM_PACK32, aspect);
    case 52: *aspect = VK_IMAGE_ASPECT_DEPTH_BIT; return VK_FORMAT_D32_SFLOAT;
    case 53: *aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT; return depth24_stencil8_format();
    case 54: *aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT; return VK_FORMAT_D32_SFLOAT_S8_UINT;
    /* RGBX shares the matching RGBA storage; sampling supplies one in place of X. */
    case 0x37:
    case 56: return VK_FORMAT_R8G8B8A8_SRGB;
    case 0x6d: return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x6e: return VK_FORMAT_R8G8B8A8_SNORM;
    case 0x6f: return VK_FORMAT_R8G8B8A8_UINT;
    case 0x70: return VK_FORMAT_R8G8B8A8_SINT;
    case 0x71: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x72: return VK_FORMAT_R16G16B16A16_UNORM;
    case 0x73: return VK_FORMAT_R16G16B16A16_SNORM;
    case 0x74: return VK_FORMAT_R16G16B16A16_UINT;
    case 0x75: return VK_FORMAT_R16G16B16A16_SINT;
    case 0x76: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 0x77: return VK_FORMAT_R32G32B32A32_UINT;
    case 0x78: return VK_FORMAT_R32G32B32A32_SINT;
    /* Prefer the renderable guest layout; fallback views reverse the channels to sample the same bytes. */
    case 57: return g.a4b4g4r4_exact ? VK_FORMAT_A4B4G4R4_UNORM_PACK16 : VK_FORMAT_R4G4B4A4_UNORM_PACK16;
    /* Guest red is in bits 0–4. On fallback, sampling swaps host red and blue. */
    case 58:
    case 59: return g.a1b5g5r5_exact ? NVN_HOST_A1B5G5R5 : VK_FORMAT_A1R5G5B5_UNORM_PACK16;
    case 60: return VK_FORMAT_B5G6R5_UNORM_PACK16;
    case 61: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 62: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case 63: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 64: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case 65: return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
    case 66: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case 67: return VK_FORMAT_BC2_UNORM_BLOCK;
    case 68: return VK_FORMAT_BC3_UNORM_BLOCK;
    case 69: return VK_FORMAT_BC1_RGB_SRGB_BLOCK;
    case 70: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case 71: return VK_FORMAT_BC2_SRGB_BLOCK;
    case 72: return VK_FORMAT_BC3_SRGB_BLOCK;
    case 73: return VK_FORMAT_BC4_UNORM_BLOCK;
    case 74: return VK_FORMAT_BC4_SNORM_BLOCK;
    case 75: return VK_FORMAT_BC5_UNORM_BLOCK;
    case 76: return VK_FORMAT_BC5_SNORM_BLOCK;
    case 77: return VK_FORMAT_BC7_UNORM_BLOCK;
    case 78: return VK_FORMAT_BC7_SRGB_BLOCK;
    case 79: return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    case 80: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    /* Guest BGR formats already match these host bit orders. */
    case 0x95: return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case 0x96:
    case 0x97: return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
    case 0x98: return VK_FORMAT_R5G5B5A1_UNORM_PACK16;
    case 0x99:
    case 0x9a: return VK_FORMAT_B8G8R8A8_UNORM;
    case 0x9b:
    case 0x9c: return VK_FORMAT_B8G8R8A8_SRGB;
    default:
        if (f >= 121 && f < 149) {
            static const VkFormat astc[] = {
                VK_FORMAT_ASTC_4x4_UNORM_BLOCK,   VK_FORMAT_ASTC_5x4_UNORM_BLOCK,   VK_FORMAT_ASTC_5x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_6x5_UNORM_BLOCK,   VK_FORMAT_ASTC_6x6_UNORM_BLOCK,   VK_FORMAT_ASTC_8x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_8x6_UNORM_BLOCK,   VK_FORMAT_ASTC_8x8_UNORM_BLOCK,   VK_FORMAT_ASTC_10x5_UNORM_BLOCK,
                VK_FORMAT_ASTC_10x6_UNORM_BLOCK,  VK_FORMAT_ASTC_10x8_UNORM_BLOCK,  VK_FORMAT_ASTC_10x10_UNORM_BLOCK,
                VK_FORMAT_ASTC_12x10_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_UNORM_BLOCK,
            };
            uint32_t i = f - 121;
            return i < 14 ? astc[i] : (VkFormat)(astc[i - 14] + 1);
        }
        return VK_FORMAT_UNDEFINED;
    }
}

int32_t nvn_vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < g.memprops.memoryTypeCount; i++)
        if (bits & (1u << i) && (g.memprops.memoryTypes[i].propertyFlags & want) == want)
            return (int32_t)i;
    return -1;
}

int32_t nvn_vk_mem_type_outside(uint32_t bits)
{
    for (uint32_t i = 0; i < g.memprops.memoryTypeCount; i++) {
        const VkMemoryType *m = &g.memprops.memoryTypes[i];
        if (bits & (1u << i) && !(m->propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
            m->heapIndex < g.memprops.memoryHeapCount &&
            !(g.memprops.memoryHeaps[m->heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
            return (int32_t)i;
    }
    return -1;
}

static int sync_sysmem = -1, sync_sysmem_forced = -1;

bool nvn_vk_sync_sysmem_on(void)
{
    static int8_t is_ab = -1;
    if (sync_sysmem_forced >= 0)
        return sync_sysmem_forced;
    return nvn_flag("RELIFT_NVN_SYNC_SYSMEM", &sync_sysmem, &is_ab);
}

void nvn_vk_sync_sysmem_set(int on) { sync_sysmem_forced = on; }

bool nvn_vk_can_import(void)
{
    nvn_vk_ready();
    return g.ok && g.host_import;
}

/**
 * @brief RELIFT_NVN_IMPORT_STAMPS=1: an imported pool's range joins the placements' list, so GPU writes into it stamp
 * the write watches over it (a texture's storage written by a buffer store is then refilled, not left stale).
 */
static bool import_stamps_on(void)
{
    const char *e = getenv("RELIFT_NVN_IMPORT_STAMPS");
    return e && *e && strcmp(e, "0");
}

static bool placed_add(uint64_t guest, uint64_t size, uint64_t gpu);
static void placed_remove(uint64_t guest);

/** @brief Imports and placements alive (nvn_import.direct). */
static uint32_t g_direct;

/**
 * @brief Held over every allocation that takes device addresses from the capture-replay range (an import, a mirror
 * made at an address, a take-back): the driver gives a fresh allocation the lowest free address there, so a pool
 * moved to a mirror (nvn_pool_migrate) frees its import's address and takes it again under this lock, with no import
 * of another thread taking it in between. Recursive: a refused take-back imports again under it.
 */
static pthread_mutex_t replay_va;
static pthread_once_t replay_va_once = PTHREAD_ONCE_INIT;

static void replay_va_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&replay_va, &a);
    pthread_mutexattr_destroy(&a);
}

void nvn_vk_replay_va_lock(void)
{
    pthread_once(&replay_va_once, replay_va_init);
    pthread_mutex_lock(&replay_va);
}

void nvn_vk_replay_va_unlock(void) { pthread_mutex_unlock(&replay_va); }

static bool import_locked(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out);

bool nvn_vk_import(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out)
{
    nvn_vk_replay_va_lock();
    bool ok = import_locked(guest, size, again, out);
    nvn_vk_replay_va_unlock();
    return ok;
}

/** @brief Live host-pointer imports (all of them, kept or not) and their bytes: every one is a userptr BO a
 * revalidating kernel driver checks on each submit. */
static uint64_t g_imports_live, g_imports_live_bytes;

void nvn_vk_imports_live(uint64_t *count, uint64_t *bytes)
{
    *count = __atomic_load_n(&g_imports_live, __ATOMIC_ACQUIRE);
    *bytes = __atomic_load_n(&g_imports_live_bytes, __ATOMIC_ACQUIRE);
}

static bool import_locked(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out)
{
    memset(out, 0, sizeof *out);
    pthread_once(&g.once, bring_up);
    if (!g.ok || !g.host_import || !size || guest % g.import_align || size % g.import_align) {
        rl_log(RL_LOG_WARN, "nvn", "import of 0x%llx (0x%llx bytes) refused: ok %d host_import %d align 0x%llx",
               (unsigned long long)guest, (unsigned long long)size, g.ok, g.host_import, (unsigned long long)g.import_align);
        return false;
    }
    nvn_watch_release(guest, size);
    const void *host = rl_mem_base() + guest;
    VkMemoryHostPointerPropertiesEXT props = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
    if (VK(vkGetMemoryHostPointerPropertiesEXT)(g.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, host,
                                                &props) != VK_SUCCESS) {
        rl_log(RL_LOG_WARN, "nvn", "import of 0x%llx: vkGetMemoryHostPointerPropertiesEXT failed", (unsigned long long)guest);
        return false;
    }
    /* NVIDIA gives buffers no opaque address (0): the memory's alone takes the address back */
    bool replay = g.address_replay, take_back = replay && again && again->mem_opaque;
    VkBufferOpaqueCaptureAddressCreateInfo boc = { .sType = VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO,
                                                   .opaqueCaptureAddress = take_back ? again->buf_opaque : 0 };
    VkExternalMemoryBufferCreateInfo eb = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                            .pNext = take_back && again->buf_opaque ? &boc : NULL,
                                            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT };
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .pNext = &eb,
                               .flags = replay ? VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT : 0,
                               .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                        (g.transform_feedback ? NVN_BUFFER_USAGE_XFB | NVN_BUFFER_USAGE_XFB_COUNTER : 0) };
    VkBuffer buf;
    VkDeviceMemory dm = NULL;
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &buf) != VK_SUCCESS)
        return false;
    out->buf = buf;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits & props.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkMemoryOpaqueCaptureAddressAllocateInfo moc = { .sType = VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO,
                                                     .opaqueCaptureAddress = take_back ? again->mem_opaque : 0 };
    VkImportMemoryHostPointerInfoEXT imp = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                             .pNext = take_back ? &moc : NULL,
                                             .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                             .pHostPointer = (void *)(uintptr_t)host };
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .pNext = &imp,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT |
                                              (replay ? VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT : 0) };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = size,
                                 .memoryTypeIndex = (uint32_t)t };
    VkResult ar = t >= 0 ? VK(vkAllocateMemory)(g.dev, &mai, NULL, &dm) : VK_ERROR_FEATURE_NOT_PRESENT;
    for (uint32_t alt = 0; ar != VK_SUCCESS && alt < g.memprops.memoryTypeCount; alt++) {
        if (!((req.memoryTypeBits & props.memoryTypeBits) >> alt & 1u) || (int32_t)alt == t)
            continue;
        mai.memoryTypeIndex = alt;
        ar = VK(vkAllocateMemory)(g.dev, &mai, NULL, &dm);
        if (ar == VK_SUCCESS)
            rl_log(RL_LOG_INFO, "nvn", "import of 0x%llx taken by memory type %u after type %d failed",
                   (unsigned long long)guest, alt, t);
    }
    bool ok = ar == VK_SUCCESS;
    out->memory = dm;
    VkResult br = ok ? VK(vkBindBufferMemory)(g.dev, buf, dm, 0) : VK_SUCCESS;
    if (!ok || br != VK_SUCCESS) {
        rl_log(RL_LOG_WARN, "nvn",
               "import of 0x%llx (0x%llx bytes) failed: allocate %d, bind %d, memory type %d (req bits 0x%x, host bits 0x%x)",
               (unsigned long long)guest, (unsigned long long)size, (int)ar, (int)br, t, req.memoryTypeBits,
               props.memoryTypeBits);
        nvn_vk_unimport(out);
        return take_back ? import_locked(guest, size, NULL, out) : false;
    }
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buf };
    out->gpu = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    if (replay) {
        VkDeviceMemoryOpaqueCaptureAddressInfo mi = { .sType = VK_STRUCTURE_TYPE_DEVICE_MEMORY_OPAQUE_CAPTURE_ADDRESS_INFO,
                                                      .memory = dm };
        out->buf_opaque = VK(vkGetBufferOpaqueCaptureAddress)(g.dev, &ai);
        out->mem_opaque = VK(vkGetDeviceMemoryOpaqueCaptureAddress)(g.dev, &mi);
    }
    if (take_back && again->gpu != out->gpu)
        rl_log(RL_LOG_INFO, "nvn", "import of 0x%llx did not get its old address 0x%llx back, got 0x%llx",
               (unsigned long long)guest, (unsigned long long)again->gpu, (unsigned long long)out->gpu);
    if (out->gpu) {
        out->direct = true;
        __atomic_add_fetch(&g_direct, 1, __ATOMIC_ACQ_REL);
        /* a driver that checks these pages for write access at every submit (amdgpu: nvn_vk_import_revalidates) needs
         * them writable, so watches over them go by write marks; elsewhere they keep fault-protected watches, whose
         * collection does not scan the imports' marks at every draw */
        out->imp_watched = import_watched();
        if (out->imp_watched)
            nvn_watch_import(guest, size, true);
        out->imp_guest = guest;
        out->imp_size = size;
        __atomic_add_fetch(&g_imports_live, 1, __ATOMIC_ACQ_REL);
        __atomic_add_fetch(&g_imports_live_bytes, size, __ATOMIC_ACQ_REL);
    }
    if (out->gpu && import_stamps_on()) {
        /* The device writes these pages in place, as it does a placement's: finished batches stamp the watches. */
        if (!placed_add(guest, size, out->gpu)) {
            nvn_vk_unimport_keep(out, true);
            return false;
        }
        out->stamped = true;
        out->place_guest = guest;
        out->place_size = size;
    }
    return out->gpu != 0;
}

bool nvn_vk_address_replay_now(void) { return g.address_replay; }

bool nvn_vk_address_replay(void)
{
    pthread_once(&g.once, bring_up);
    return g.ok && g.address_replay;
}

/**
 * @brief The guest ranges of the live placements. The GPU writes their pages directly, so a write watch over them
 * (a texture's storage) never faults for it: a finished batch stamps the watches over what it wrote (placed_written).
 */
static struct {
    pthread_mutex_t lock;
    uint64_t *lo, *hi, *gpu;
    uint32_t *at;
    uint32_t n, cap;
    /** @brief Counts changes to the list, for placed_by_lo. */
    uint64_t gen;
} placed = { .lock = PTHREAD_MUTEX_INITIALIZER };

/** @brief Grow the columns and sort scratch together under placed.lock. The next add invalidates the index. */
static bool placed_grow(void)
{
    uint32_t cap = placed.cap ? placed.cap * 2 : 256;
    size_t stride = 3 * sizeof(uint64_t) + sizeof(uint32_t);
    if (cap <= placed.cap || SIZE_MAX / stride < cap)
        return false;
    uint64_t *lo = malloc(cap * stride);
    if (!lo)
        return false;
    uint64_t *hi = lo + cap, *gpu = hi + cap;
    if (placed.n) {
        size_t bytes = placed.n * sizeof *lo;
        memcpy(lo, placed.lo, bytes);
        memcpy(hi, placed.hi, bytes);
        memcpy(gpu, placed.gpu, bytes);
    }
    free(placed.lo);
    placed.lo = lo;
    placed.hi = hi;
    placed.gpu = gpu;
    placed.at = (uint32_t *)(gpu + cap);
    placed.cap = cap;
    return true;
}

static bool placed_add(uint64_t guest, uint64_t size, uint64_t gpu)
{
    pthread_mutex_lock(&placed.lock);
    if (placed.n == placed.cap && !placed_grow()) {
        pthread_mutex_unlock(&placed.lock);
        rl_log(RL_LOG_ERROR, "nvn", "out of memory tracking placed pool at 0x%llx", (unsigned long long)guest);
        return false;
    }
    placed.gpu[placed.n] = gpu;
    placed.lo[placed.n] = guest;
    placed.hi[placed.n] = guest + size;
    __atomic_add_fetch(&placed.n, 1, __ATOMIC_RELEASE);
    placed.gen++;
    pthread_mutex_unlock(&placed.lock);
    return true;
}

static void placed_remove(uint64_t guest)
{
    pthread_mutex_lock(&placed.lock);
    for (uint32_t i = 0; i < placed.n; i++)
        if (placed.lo[i] == guest) {
            placed.lo[i] = placed.lo[__atomic_sub_fetch(&placed.n, 1, __ATOMIC_RELEASE)];
            placed.hi[i] = placed.hi[placed.n];
            placed.gpu[i] = placed.gpu[placed.n];
            placed.gen++;
            break;
        }
    pthread_mutex_unlock(&placed.lock);
}

/**
 * @brief Stamps the write watches over the placed memory [lo, hi) a finished batch wrote, as a CPU write would: a
 * texture over those bytes takes them at its next use, as with a mirror, whose readback writes the guest pages from
 * the CPU.
 */
/** @brief Placement stamps: calls, pools visited, ranges stamped, bytes stamped. */
static uint64_t placed_stat[4];

/** @brief RELIFT_NVN_PLACED_SORTED=1: placed_written finds the placements a range touches by binary search. */
static bool placed_sorted_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_PLACED_SORTED", &on, &is_ab);
}

/** @brief The placements' indexes sorted by guest start, for placed.n entries as of placed.gen; placed.lock RC()->held. */
static struct {
    uint32_t n;
    uint64_t gen, longest;
    /** @brief No two placements share a byte: their ends rise with their starts, so a walk down stops at the first
     * one that ends at or below the range. */
    bool apart;
} placed_by_lo;

static int placed_lo_cmp(const void *a, const void *b)
{
    uint64_t x = placed.lo[*(const uint32_t *)a], y = placed.lo[*(const uint32_t *)b];
    return x < y ? -1 : x > y;
}

static void placed_written(uint64_t lo, uint64_t hi)
{
    pthread_mutex_lock(&placed.lock);
    placed_stat[0]++;
    if (placed_sorted_on()) {
        if (placed_by_lo.gen != placed.gen + 1) {
            placed_by_lo.n = placed.n;
            placed_by_lo.longest = 0;
            for (uint32_t i = 0; i < placed.n; i++) {
                placed.at[i] = i;
                if (placed.hi[i] - placed.lo[i] > placed_by_lo.longest)
                    placed_by_lo.longest = placed.hi[i] - placed.lo[i];
            }
            qsort(placed.at, placed_by_lo.n, sizeof placed.at[0], placed_lo_cmp);
            placed_by_lo.apart = true;
            for (uint32_t k = 1; k < placed_by_lo.n; k++)
                if (placed.lo[placed.at[k]] < placed.hi[placed.at[k - 1]])
                    placed_by_lo.apart = false;
            placed_by_lo.gen = placed.gen + 1;
        }
        /* placements starting below hi; of those, only ones starting within longest of lo can reach past lo */
        uint32_t a = 0, b = placed_by_lo.n;
        while (a < b) {
            uint32_t m = a + (b - a) / 2;
            if (placed.lo[placed.at[m]] < hi)
                a = m + 1;
            else
                b = m;
        }
        for (uint32_t k = a; k-- > 0;) {
            uint32_t i = placed.at[k];
            if (placed_by_lo.apart ? placed.hi[i] <= lo : placed.lo[i] + placed_by_lo.longest <= lo)
                break;
            placed_stat[1]++;
            uint64_t x = lo < placed.lo[i] ? placed.lo[i] : lo, y = hi > placed.hi[i] ? placed.hi[i] : hi;
            if (x < y)
                placed_stat[2]++, placed_stat[3] += y - x, nvn_watch_touch(x, y - x);
        }
        pthread_mutex_unlock(&placed.lock);
        return;
    }
    placed_stat[1] += placed.n;
    for (uint32_t i = 0; i < placed.n; i++) {
        uint64_t a = lo < placed.lo[i] ? placed.lo[i] : lo, b = hi > placed.hi[i] ? placed.hi[i] : hi;
        if (a < b)
            placed_stat[2]++, placed_stat[3] += b - a, nvn_watch_touch(a, b - a);
    }
    pthread_mutex_unlock(&placed.lock);
}

/** @brief Bits of the written-page bitmap (the translator's WRITTEN_PAGE_BITS). */
#define MARK_BITS (1u << 20)

/** @brief nvn_mirror_marks_take's callback: stamps the placed pages whose GPU page number has the marked bit. */
static void placed_marked(uint64_t bit, void *user)
{
    (void)user;
    for (uint32_t i = 0; i < placed.n; i++) {
        uint64_t first = placed.gpu[i] >> 12, end = (placed.gpu[i] + (placed.hi[i] - placed.lo[i]) + 4095) >> 12;
        uint64_t p = first + ((bit - first % MARK_BITS + MARK_BITS) % MARK_BITS);
        for (; p < end; p += MARK_BITS) {
            uint64_t guest = placed.lo[i] + ((p << 12) - placed.gpu[i]);
            nvn_watch_touch(guest, 4096);
        }
    }
}

void nvn_vk_placement_check(uint64_t guest, uint64_t page, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
        placed_add(guest + i * page, page, guest + i * page);
    /* Exercise a removal and relocation after the index has been built. */
    placed_written(guest, guest + page);
    placed_remove(guest);
    placed_written(guest + (count - 1) * page, guest + count * page);
    for (uint32_t i = 1; i < count; i++)
        placed_remove(guest + i * page);
}

bool nvn_vk_can_place(void)
{
    nvn_vk_ready();
    return g.ok && g.placed;
}

/** @brief RELIFT_NVN_PREFAULT=0 leaves a placement's pages untouched after the placed map (a diagnostic). */
static bool prefault_off(void)
{
    static int off = -1;
    if (off < 0) {
        const char *e = getenv("RELIFT_NVN_PREFAULT");
        off = e && !strcmp(e, "0");
    }
    return off;
}

bool nvn_vk_place(uint64_t guest, uint64_t size, nvn_import *out)
{
    memset(out, 0, sizeof *out);
    pthread_once(&g.once, bring_up);
    if (!g.ok || !g.placed || !size || guest % g.placed_align || size % g.placed_align)
        return false;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    VkBuffer buf;
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &buf) != VK_SUCCESS)
        return false;
    out->buf = buf;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, buf, &req);
    /* The game's CPU reads pool memory as its own: cached and coherent where the device has it. */
    const VkMemoryPropertyFlags vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    /* RELIFT_NVN_PLACE_VRAM=1, a measurement: device-local memory the host can map (resizable BAR), so the GPU reads
     * pools from VRAM and the game's CPU reads them uncached over the bus */
    const char *vram = getenv("RELIFT_NVN_PLACE_VRAM");
    int32_t t = vram && *vram && strcmp(vram, "0")
                    ? nvn_vk_mem_type(req.memoryTypeBits, vis | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                    : -1;
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, vis | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, vis);
    /* A placement maps the whole allocation, so it must be exactly the range. */
    if (t < 0 || req.size > size || size % req.alignment) {
        rl_log(RL_LOG_WARN, "nvn", "placement of 0x%llx (0x%llx bytes) refused: memory type %d, the buffer needs 0x%llx",
               (unsigned long long)guest, (unsigned long long)size, t, (unsigned long long)req.size);
        nvn_vk_unimport_keep(out, true);
        return false;
    }
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = size,
                                 .memoryTypeIndex = (uint32_t)t };
    VkDeviceMemory dm = NULL;
    VkResult ar = VK(vkAllocateMemory)(g.dev, &mai, NULL, &dm);
    out->memory = ar == VK_SUCCESS ? dm : NULL;
    void *p = NULL;
    if (ar != VK_SUCCESS || VK(vkBindBufferMemory)(g.dev, buf, dm, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, dm, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        rl_log(RL_LOG_WARN, "nvn", "placement of 0x%llx (0x%llx bytes) failed: allocate %d", (unsigned long long)guest,
               (unsigned long long)size, (int)ar);
        nvn_vk_unimport_keep(out, true);
        return false;
    }
    /* The device takes the range's bytes, then its memory takes the range's place. */
    nvn_watch_release(guest, size);
    const uint8_t *host = rl_mem_base() + guest;
    memcpy(p, host, size);
    VK(vkUnmapMemory)(g.dev, dm);
    VkMemoryMapPlacedInfoEXT pi = { .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = (void *)(uintptr_t)host };
    VkMemoryMapInfoKHR mi = { .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO,
                              .pNext = &pi,
                              .flags = VK_MEMORY_MAP_PLACED_BIT_EXT,
                              .memory = dm,
                              .offset = 0,
                              .size = VK_WHOLE_SIZE };
    p = NULL;
    pthread_mutex_lock(&vkf_placement_lock);
    VkResult mr = VK(vkMapMemory2KHR)(g.dev, &mi, &p);
    if (mr == VK_SUCCESS && p != host)
        VK(vkUnmapMemory)(g.dev, dm);
    pthread_mutex_unlock(&vkf_placement_lock);
    if (mr != VK_SUCCESS || p != host) {
        /* A failed placed map leaves the guest's pages where they were; one that landed elsewhere is undone. */
        rl_log(RL_LOG_ERROR, "nvn", "placed map of 0x%llx failed (%d, landed at %p)", (unsigned long long)guest, (int)mr,
               p);
        nvn_vk_unimport_keep(out, true);
        return false;
    }
    if (!prefault_off()) {
        /* KGSL (the Adreno kernel driver, under Turnip and Qualcomm's driver alike) fills a mapping's page on its
         * first touch with memdesc->pages[(address - vma->vm_start) >> PAGE_SHIFT] (kgsl_paged_vmfault). Once a
         * write watch's mprotect has split the mapping, vm_start is the start of the piece, so a page first touched
         * past a split maps another page of the allocation: the CPU then reads and writes bytes the GPU never sees
         * at that address. Every page is touched now, before any watch splits the range; a page in the page table
         * keeps its page through later splits. KGSL commits the pages at allocation, so this costs page tables only. */
        int64_t t0 = now_ns();
#if defined(MADV_POPULATE_READ)
        if (madvise((void *)(uintptr_t)host, size, MADV_POPULATE_READ) != 0)
#endif
        {
            volatile const uint8_t *q = host;
            uint8_t sum = 0;
            for (uint64_t at = 0; at < size; at += 4096)
                sum ^= q[at];
            (void)sum;
        }
        static uint64_t total_bytes, total_ns;
        total_bytes += size;
        total_ns += (uint64_t)(now_ns() - t0);
        if (size >= (256ull << 20))
            rl_log(RL_LOG_INFO, "nvn", "placed pool memory touched in: %llu MiB in %.1f ms so far",
                   (unsigned long long)(total_bytes >> 20), (double)total_ns / 1e6);
    }
    out->placed = true;
    out->place_guest = guest;
    out->place_size = size;
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buf };
    out->gpu = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    if (out->gpu) {
        if (!placed_add(guest, size, out->gpu)) {
            nvn_vk_unimport_keep(out, true);
            return false;
        }
        out->direct = true;
        __atomic_add_fetch(&g_direct, 1, __ATOMIC_ACQ_REL);
    }
    static bool said;
    if (!said) {
        said = true;
        rl_log(RL_LOG_INFO, "nvn", "memory pools are placed device memory at their guest addresses (memory type %d: 0x%x)",
               t, (unsigned)g.memprops.memoryTypes[t].propertyFlags);
    }
    return out->gpu != 0;
}

/** @brief Gives a placement's range ordinary guest pages again, with its bytes when keep is set (see nvn_vk_unimport_keep). */
static void unplace(nvn_import *im, bool keep)
{
    uint64_t guest = im->place_guest, size = im->place_size, page = NVN_VM_HOST_PAGE;
    if (im->direct)
        placed_remove(guest);
    nvn_watch_release(guest, size);
    /* Only the pages that are not zero are kept: the pages given back read zero already. A page the guest made
     * unreadable is read through the kernel's view. */
    uint64_t k = 0, cap = 0, *where = NULL;
    uint8_t *bytes = NULL, *scratch = keep ? malloc(page) : NULL;
    bool lost = keep && !scratch;
    for (uint64_t at = 0; keep && scratch && at < size; at += page) {
        nvn_vm_kernel_read(scratch, guest + at, page);
        bool zero = true;
        for (uint64_t i = 0; i < page && zero; i += 8)
            zero = !*(const uint64_t *)(scratch + i);
        if (zero)
            continue;
        if (k == cap) {
            uint64_t c = cap ? 2 * cap : 64;
            uint64_t *w = realloc(where, c * sizeof *w);
            uint8_t *b = w ? realloc(bytes, c * page) : NULL;
            if (w)
                where = w;
            if (!w || !b) {
                lost = true;
                break;
            }
            bytes = b;
            cap = c;
        }
        where[k] = at;
        memcpy(bytes + k * page, scratch, page);
        k++;
    }
    free(scratch);
    if (lost)
        rl_log(RL_LOG_ERROR, "nvn", "out of memory keeping the bytes of placed pool memory at 0x%llx",
               (unsigned long long)guest);
    VkMemoryUnmapInfoKHR ui = { .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO,
                                .flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT,
                                .memory = (VkDeviceMemory)im->memory };
    pthread_mutex_lock(&vkf_placement_lock);
    VK(vkUnmapMemory2KHR)(g.dev, &ui);
    /* The memory is freed before the guest's pages come back: a driver may unmap a freed allocation's last placed
     * address, which would take the pages given back with it. */
    if (im->buf)
        VK(vkDestroyBuffer)(g.dev, (VkBuffer)im->buf, NULL);
    VK(vkFreeMemory)(g.dev, (VkDeviceMemory)im->memory, NULL);
    im->buf = NULL;
    im->memory = NULL;
    /* The guest's own pages come back with each block's state and permissions. */
    for (uint64_t at = guest; at < guest + size;) {
        rl_vm_block b = nvn_vm_query(at);
        uint64_t end = b.size && b.addr + b.size < guest + size ? b.addr + b.size : guest + size;
        if (end <= at)
            end = guest + size;
        nvn_vm_set(at, end - at, b.perm, b.tag, RL_VM_DISCARD);
        at = end;
    }
    for (uint64_t i = 0; i < k; i++)
        nvn_restore_pages(guest + where[i], bytes + i * page, page);
    pthread_mutex_unlock(&vkf_placement_lock);
    free(where);
    free(bytes);
}

void nvn_vk_unimport(nvn_import *im) { nvn_vk_unimport_keep(im, true); }

/**
 * @brief Imports released while work recorded before the release may still read them (nvn_vk_unimport_late): their
 * buffer and memory, the batch number up to which every batch must have finished before they go, and the guest range
 * whose pages the import held (nvn_watch_import), given back once it is freed.
 */
static struct {
    pthread_mutex_t mu;
    struct late_free {
        VkBuffer buf;
        VkDeviceMemory mem;
        uint64_t after;
        uint64_t imp_guest, imp_size;
        bool imp_watched;
    } *v;
    uint32_t n, cap;
    uint64_t freed;
} late_imports = { .mu = PTHREAD_MUTEX_INITIALIZER };

void nvn_vk_late_drain(void)
{
    if (!__atomic_load_n(&late_imports.n, __ATOMIC_ACQUIRE))
        return;
    uint64_t fin = nvn_vk_finished();
    uint64_t held[16][2];
    uint32_t nheld;
    do {
        nheld = 0;
        pthread_mutex_lock(&late_imports.mu);
        for (uint32_t i = 0; i < late_imports.n && nheld < 16;) {
            if (late_imports.v[i].after > fin) {
                i++;
                continue;
            }
            if (late_imports.v[i].buf)
                VK(vkDestroyBuffer)(g.dev, late_imports.v[i].buf, NULL);
            if (late_imports.v[i].mem)
                VK(vkFreeMemory)(g.dev, late_imports.v[i].mem, NULL);
            if (late_imports.v[i].imp_size) {
                __atomic_sub_fetch(&g_imports_live, 1, __ATOMIC_ACQ_REL);
                __atomic_sub_fetch(&g_imports_live_bytes, late_imports.v[i].imp_size, __ATOMIC_ACQ_REL);
                if (late_imports.v[i].imp_watched) {
                    held[nheld][0] = late_imports.v[i].imp_guest;
                    held[nheld++][1] = late_imports.v[i].imp_size;
                }
            }
            late_imports.freed++;
            late_imports.v[i] = late_imports.v[--late_imports.n];
        }
        pthread_mutex_unlock(&late_imports.mu);
        for (uint32_t k = 0; k < nheld; k++)
            nvn_watch_import(held[k][0], held[k][1], false);
    } while (nheld == 16);
}

uint32_t nvn_vk_late_count(void) { return __atomic_load_n(&late_imports.n, __ATOMIC_ACQUIRE); }

uint64_t nvn_vk_late_freed(void)
{
    pthread_mutex_lock(&late_imports.mu);
    uint64_t n = late_imports.freed;
    pthread_mutex_unlock(&late_imports.mu);
    return n;
}

void nvn_vk_unimport_late(nvn_import *im)
{
    /* A placement gives its range back to the guest now (its pages are the guest's): that path waits as before. */
    if (im->placed || !g.dev) {
        nvn_vk_unimport_keep(im, false);
        return;
    }
    if (im->stamped)
        placed_remove(im->place_guest);
    if (im->direct)
        __atomic_sub_fetch(&g_direct, 1, __ATOMIC_ACQ_REL);
    /* Any batch that may read the import was recorded by now: it is the one being recorded (it gets the next number
     * when it is submitted) or one submitted before it. A command looked the import up before its span went and may
     * record it into the next batch even when none is recording now, so that one counts too. */
    uint64_t after = nvn_vk_submitted() + 1;
    if (im->buf || im->memory) {
        pthread_mutex_lock(&late_imports.mu);
        if (late_imports.n == late_imports.cap) {
            uint32_t cap = late_imports.cap ? 2 * late_imports.cap : 64;
            struct late_free *v = realloc(late_imports.v, cap * sizeof *v);
            if (!v) {
                pthread_mutex_unlock(&late_imports.mu);
                nvn_vk_unimport_keep(im, false);
                return;
            }
            late_imports.v = v;
            late_imports.cap = cap;
        }
        late_imports.v[late_imports.n] =
            (struct late_free){ (VkBuffer)im->buf, (VkDeviceMemory)im->memory, after, im->imp_guest, im->imp_size,
                                im->imp_watched };
        __atomic_store_n(&late_imports.n, late_imports.n + 1, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&late_imports.mu);
    }
    memset(im, 0, sizeof *im);
    nvn_vk_late_drain();
}

void nvn_vk_unimport_keep(nvn_import *im, bool keep)
{
    if (im->buf || im->memory)
        nvn_vk_wait_idle();
    if (im->placed)
        unplace(im, keep);
    else if (im->stamped)
        placed_remove(im->place_guest);
    if (im->buf)
        VK(vkDestroyBuffer)(g.dev, (VkBuffer)im->buf, NULL);
    if (im->memory)
        VK(vkFreeMemory)(g.dev, (VkDeviceMemory)im->memory, NULL);
    if (im->direct)
        __atomic_sub_fetch(&g_direct, 1, __ATOMIC_ACQ_REL);
    if (im->imp_size) {
        __atomic_sub_fetch(&g_imports_live, 1, __ATOMIC_ACQ_REL);
        __atomic_sub_fetch(&g_imports_live_bytes, im->imp_size, __ATOMIC_ACQ_REL);
        if (im->imp_watched)
            nvn_watch_import(im->imp_guest, im->imp_size, false);
    }
    memset(im, 0, sizeof *im);
}

static bool staging_with(staging *s, uint64_t size, bool read, VkBufferUsageFlags extra);
static bool staging_make(staging *s, uint64_t size, bool read, bool gpu, VkBufferUsageFlags extra);
static void staging_destroy(staging *s);
bool nvn_vk_gpu_buffer(VkBuffer *buf, VkDeviceMemory *memory, uint64_t size)
{
    if (NVN_OWNER("a device buffer allocation"))
        return false;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, *buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, 0);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, memory) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, *buf, *memory, 0) != VK_SUCCESS) {
        VK(vkDestroyBuffer)(g.dev, *buf, NULL);
        *buf = NULL;
        return false;
    }
    return true;
}

void nvn_buffer_pass_free(nvn_buffer_pass *p)
{
    if (p->pipeline)
        VK(vkDestroyPipeline)(g.dev, p->pipeline, NULL);
    if (p->layout)
        VK(vkDestroyPipelineLayout)(g.dev, p->layout, NULL);
    if (p->pool)
        VK(vkDestroyDescriptorPool)(g.dev, p->pool, NULL);
    if (p->dsl)
        VK(vkDestroyDescriptorSetLayout)(g.dev, p->dsl, NULL);
    memset(p, 0, sizeof *p);
}

bool nvn_buffer_pass_make(nvn_buffer_pass *p, VkBuffer buffer, uint64_t bytes, const uint32_t *code,
                          size_t code_size, uint32_t push_size)
{
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 1, .pBindings = &binding };
    VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size };
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 1, .pSetLayouts = &p->dsl,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
    VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                        .poolSizeCount = 1, .pPoolSizes = &size };
    VkShaderModuleCreateInfo sm = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = code_size, .pCode = code };
    VkShaderModule shader;
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &ds, NULL, &p->dsl) != VK_SUCCESS ||
        VK(vkCreatePipelineLayout)(g.dev, &pl, NULL, &p->layout) != VK_SUCCESS ||
        VK(vkCreateDescriptorPool)(g.dev, &pool, NULL, &p->pool) != VK_SUCCESS)
        goto fail;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = p->pool, .descriptorSetCount = 1, .pSetLayouts = &p->dsl };
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &p->set) != VK_SUCCESS ||
        VK(vkCreateShaderModule)(g.dev, &sm, NULL, &shader) != VK_SUCCESS)
        goto fail;
    VkComputePipelineCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" },
                                       .layout = p->layout };
    VkResult rc = VK(vkCreateComputePipelines)(g.dev, NULL, 1, &pi, NULL, &p->pipeline);
    VK(vkDestroyShaderModule)(g.dev, shader, NULL);
    if (rc != VK_SUCCESS)
        goto fail;
    VkDescriptorBufferInfo info = { buffer, 0, bytes };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = p->set,
                                   .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &info };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &write, 0, NULL);
    return true;
fail:
    nvn_buffer_pass_free(p);
    return false;
}

void nvn_buffer_pass_run(VkCommandBuffer cb, const nvn_buffer_pass *p, const void *push, uint32_t push_size,
                         uint32_t x, uint32_t y)
{
    if (cb == g.cb) {
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, p->pipeline);
        nvn_cmd_bind_sets(VK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &p->set);
        nvn_cmd_push(p->layout, VK_SHADER_STAGE_COMPUTE_BIT, push_size, push);
    } else {
        VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipeline);
        VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &p->set, 0, NULL);
        VK(vkCmdPushConstants)(cb, p->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
    }
    VK(vkCmdDispatch)(cb, x, y, 1);
}

bool nvn_vk_xfb_scratch_new(staging *s, uint64_t size, uint64_t *gpu)
{
    memset(s, 0, sizeof *s);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = size,
                               .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &s->buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, s->buf, &req);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, host);
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    void *p = NULL;
    if (t < 0 || nvn_memsites_allocate(NVN_MEM_STAGING, &mai, &s->memory) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, s->buf, s->memory, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, s->memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        nvn_vk_staging_free(s);
        return false;
    }
    s->map = p;
    s->size = size;
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = s->buf };
    *gpu = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    return true;
}

bool nvn_vk_xfb_counters_new(staging *s)
{
    return staging_with(s, 4u * NVN_XFB_BUFFERS, true, g.transform_feedback ? NVN_BUFFER_USAGE_XFB_COUNTER : 0);
}

bool nvn_vk_staging_new(staging *s, uint64_t size)
{
    return staging_with(s, size, false, 0);
}

bool nvn_vk_readback_new(staging *s, uint64_t size)
{
    return staging_with(s, size, true, 0);
}

bool nvn_vk_read_bytes(void *dst, const void *map, size_t size)
{
    if (rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
        return false;
    memcpy(dst, map, size);
    rl_vkdev_read_end();
    return true;
}

void *nvn_vk_snapshot(const void *map, size_t size)
{
    void *copy = malloc(size);
    if (copy && !nvn_vk_read_bytes(copy, map, size)) {
        free(copy);
        return NULL;
    }
    return copy;
}

bool nvn_vk_staging_new_gpu(staging *s, uint64_t size)
{
    return staging_make(s, size, false, true, 0);
}

/**
 * @brief A memory type for a buffer of size bytes the CPU writes and the device reads, in device-local memory the
 * host can map (resizable BAR), or -1 where the device has none worth using. The CPU's reads of it (the arena's
 * speculative-read checks) are uncached there: exact, only slower. On a discrete GPU, host-visible system
 * memory is read over the bus at every cache miss: the upload arena's constant banks and the pool table, which every
 * global access of a translated program walks, cost a bus round trip per cold line (Longshot keeps its staging arenas in
 * VRAM behind a resizable BAR for this). A BAR heap is used only when it is large (a full resizable BAR, at least
 * 1 GiB) and the buffer is at most 1/16 of it, so a 256 MiB BAR is never exhausted. A device whose only memory is one
 * device-local heap (integrated, unified memory) gains nothing and keeps its host type.
 */
int32_t nvn_vk_gpu_staging_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, uint64_t size)
{
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    bool sysmem = false;
    for (uint32_t h = 0; h < mp->memoryHeapCount; h++)
        sysmem |= !(mp->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
    if (!sysmem)
        return -1;
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
        const VkMemoryType *m = &mp->memoryTypes[i];
        if (!(bits & (1u << i)) || (m->propertyFlags & want) != want || m->heapIndex >= mp->memoryHeapCount)
            continue;
        uint64_t heap = mp->memoryHeaps[m->heapIndex].size;
        if (heap >= (1ull << 30) && size <= heap / 16)
            return (int32_t)i;
    }
    return -1;
}

/**
 * @brief A host-visible, coherent buffer of size bytes, mapped; for a readback (the CPU reads what the device wrote)
 * from host-cached memory where the device has it, since reading uncached memory runs at a small fraction of the
 * speed.
 */
/**
 * @brief The staging pool: every staging buffer made without extra usages, kept when freed and handed out again to a
 * request of the same size class and kind (read or write), so steady replay makes and frees no device memory (each
 * allocation and release of write-combined memory changes page attributes in the kernel: a millisecond or more). A
 * buffer is freed by its holder only once the device is done with it (as before the pool), so an idle one is free to
 * hand out at once. A class is a power of two from POOL_MIN; a request above POOL_MAX is made and freed as before.
 * Idle buffers past POOL_IDLE_BUDGET bytes are freed, the longest idle first.
 */
#define POOL_MIN (64ull << 10)
#define POOL_MAX (256ull << 20)
#define POOL_IDLE_BUDGET (768ull << 20)

typedef struct pooled {
    VkBuffer buf;
    VkDeviceMemory memory;
    uint8_t *map;
    uint64_t cap, idle_since;
    bool read, busy;
} pooled;

static struct {
    pthread_mutex_t lock;
    pooled *v;
    uint32_t n, cap;
    uint64_t idle_bytes, tick;
    nvn_vk_pool_stats st;
} spool = { .lock = PTHREAD_MUTEX_INITIALIZER };

static uint64_t pool_class(uint64_t size)
{
    uint64_t c = POOL_MIN;
    while (c < size)
        c <<= 1;
    return c;
}

void nvn_vk_pool_stats_get(nvn_vk_pool_stats *out)
{
    pthread_mutex_lock(&spool.lock);
    *out = spool.st;
    out->idle_bytes = spool.idle_bytes;
    out->buffers = spool.n;
    pthread_mutex_unlock(&spool.lock);
}

/** @brief An idle pooled buffer of class c and kind read, taken (busy) into s; false when none. */
static bool pool_take(staging *s, uint64_t c, bool read, uint64_t size)
{
    bool got = false;
    pthread_mutex_lock(&spool.lock);
    for (uint32_t i = 0; i < spool.n; i++) {
        pooled *e = &spool.v[i];
        if (!e->busy && e->cap == c && e->read == read) {
            e->busy = true;
            spool.idle_bytes -= c;
            spool.st.reused++;
            *s = (staging){ .buf = e->buf, .memory = e->memory, .map = e->map, .size = size };
            got = true;
            break;
        }
    }
    pthread_mutex_unlock(&spool.lock);
    return got;
}

/** @brief Notes a buffer just made for the pool, busy. */
static void pool_add(const staging *s, uint64_t c, bool read)
{
    pthread_mutex_lock(&spool.lock);
    if (spool.n == spool.cap) {
        uint32_t nc = spool.cap ? spool.cap * 2 : 64;
        pooled *nv = realloc(spool.v, nc * sizeof *nv);
        if (!nv) {
            pthread_mutex_unlock(&spool.lock);
            return;
        }
        spool.v = nv;
        spool.cap = nc;
    }
    spool.v[spool.n++] = (pooled){ .buf = s->buf, .memory = s->memory, .map = s->map, .cap = c, .read = read, .busy = true };
    spool.st.made++;
    pthread_mutex_unlock(&spool.lock);
}

/** @brief Returns a pooled buffer and trims to budget. Without a buffer, reports whether it freed any idle entries. */
static bool pool_release_to(VkDeviceMemory memory, uint64_t budget)
{
    pooled drop[8];
    uint32_t ndrop = 0;
    bool found = false;
    pthread_mutex_lock(&spool.lock);
    for (uint32_t i = 0; i < spool.n; i++)
        if (spool.v[i].memory == memory && spool.v[i].busy) {
            spool.v[i].busy = false;
            spool.v[i].idle_since = ++spool.tick;
            spool.idle_bytes += spool.v[i].cap;
            found = true;
            break;
        }
    while ((found || !memory) && spool.idle_bytes > budget && ndrop < sizeof drop / sizeof *drop) {
        uint32_t old = UINT32_MAX;
        for (uint32_t i = 0; i < spool.n; i++)
            if (!spool.v[i].busy && (old == UINT32_MAX || spool.v[i].idle_since < spool.v[old].idle_since))
                old = i;
        if (old == UINT32_MAX)
            break;
        drop[ndrop++] = spool.v[old];
        spool.idle_bytes -= spool.v[old].cap;
        spool.v[old] = spool.v[--spool.n];
        spool.st.freed++;
    }
    pthread_mutex_unlock(&spool.lock);
    for (uint32_t i = 0; i < ndrop; i++) {
        VK(vkFreeMemory)(g.dev, drop[i].memory, NULL);
        VK(vkDestroyBuffer)(g.dev, drop[i].buf, NULL);
    }
    return memory ? found : ndrop != 0;
}

static bool pool_release(VkDeviceMemory memory) { return pool_release_to(memory, POOL_IDLE_BUDGET); }

bool nvn_vk_staging_release(VkBuffer buf, VkDeviceMemory memory)
{
    (void)buf;
    return memory && pool_release(memory);
}

/** @brief A mapped host-visible buffer of size bytes with the staging usages and extra (host-cached when read). */
static bool staging_with(staging *s, uint64_t size, bool read, VkBufferUsageFlags extra)
{
    bool pool = !extra && size <= POOL_MAX;
    uint64_t c = pool ? pool_class(size ? size : 4) : 0;
    if (pool && pool_take(s, c, read, size))
        return true;
    if (!staging_make(s, pool ? c : size, read, false, extra))
        return false;
    if (pool) {
        s->size = size;
        pool_add(s, c, read);
    }
    return true;
}

static bool memory_exhausted(VkResult result)
{
    return result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY;
}

/** @brief Makes a mapped host-visible buffer of size bytes with the staging usages (host-cached when read). */
static bool staging_make(staging *s, uint64_t size, bool read, bool gpu, VkBufferUsageFlags extra)
{
    memset(s, 0, sizeof *s);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = size ? size : 4,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | extra };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &s->buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, s->buf, &req);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int32_t t = read ? nvn_vk_mem_type(req.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : -1;
    int32_t dev = gpu ? nvn_vk_gpu_staging_type(&g.memprops, req.memoryTypeBits, req.size) : -1;
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, host);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)(dev >= 0 ? dev : t) };
    VkResult vr = dev < 0 && t < 0 ? VK_ERROR_FEATURE_NOT_PRESENT :
                                      nvn_memsites_allocate(NVN_MEM_STAGING, &mai, &s->memory);
    if (memory_exhausted(vr)) {
        while (pool_release_to(NULL, 0)) {
        }
        vr = nvn_memsites_allocate(NVN_MEM_STAGING, &mai, &s->memory);
        if (memory_exhausted(vr)) {
            uint32_t bits = req.memoryTypeBits;
            uint32_t heap = g.memprops.memoryTypes[mai.memoryTypeIndex].heapIndex;
            for (uint32_t i = 0; i < g.memprops.memoryTypeCount; i++)
                if (g.memprops.memoryTypes[i].heapIndex == heap)
                    bits &= ~(1u << i);
            int32_t other = nvn_vk_mem_type(bits, host);
            if (other >= 0) {
                mai.memoryTypeIndex = (uint32_t)other;
                vr = nvn_memsites_allocate(NVN_MEM_STAGING, &mai, &s->memory);
            }
        }
    }
    if (vr != VK_SUCCESS)
        s->memory = NULL;
    void *p = NULL;
    if (vr != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, s->buf, s->memory, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, s->memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        staging_destroy(s);
        return false;
    }
    s->map = p;
    s->size = size;
    return true;
}

void nvn_vk_staging_free(staging *s)
{
    if (s->memory && pool_release(s->memory))
        return;
    staging_destroy(s);
}

/** @brief Frees s's memory and buffer, pooled or not. */
static void staging_destroy(staging *s)
{
    if (s->memory)
        VK(vkFreeMemory)(g.dev, s->memory, NULL);
    if (s->buf)
        VK(vkDestroyBuffer)(g.dev, s->buf, NULL);
}

static void bar_note(void *at);

/* A producer can defer guest compute ordering only inside its uninterrupted recording slice. */
static _Thread_local VkCommandBuffer cs_recording_cb, cs_clean_cb;
static _Thread_local bool cs_guest_debt, cs_guest_next;

void nvn_vk_command_begin(void) { RC()->bar_cb = NULL; }
void nvn_vk_command_note(void) { RC()->command_seq++; }

void nvn_vk_barrier(VkCommandBuffer cb)
{
    bool own_batch = cb && cb == cs_recording_cb;
    if (own_batch)
        cs_guest_debt = cs_guest_next = false;
    /* A full barrier right after another in the same command buffer, with no producer command between them, orders
     * nothing the first did not: it is left out. */
    if (cb == RC()->bar_cb && RC()->command_seq == RC()->bar_seq) {
        if (own_batch)
            cs_clean_cb = cb;
        return;
    }
    /* Direct recordings need not start a recorder batch. The thread issuing
     * a full barrier is the producer for subsequent direct commands too. */
    if (!rc_cur && !__atomic_load_n(&nvn_rec_busy, __ATOMIC_RELAXED))
        nvn_rec_direct_producer(cb);
    bar_note(__builtin_return_address(0));
    VkMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                          .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b,
                             0, NULL, 0, NULL);
    if (own_batch)
        cs_clean_cb = cb;
    RC()->bar_cb = cb;
    RC()->bar_seq = RC()->command_seq;
}

/** @brief The size of nvn_vk_fill's pattern buffer, the length of each copy past NVN_VK_FILL_LIMIT. */
#define FILL_PATTERN (4ull << 20)

bool nvn_vk_fill(VkCommandBuffer cb, VkBuffer buf, uint64_t off, uint64_t size, uint32_t value)
{
    static VkBuffer pattern;
    static VkDeviceMemory pattern_mem;
    uint64_t low = off < NVN_VK_FILL_LIMIT ? (NVN_VK_FILL_LIMIT - off < size ? NVN_VK_FILL_LIMIT - off : size) : 0;
    if (low)
        VK(vkCmdFillBuffer)(cb, buf, off, low, value);
    if (low == size)
        return true;
    if (NVN_OWNER("an oversized buffer fill"))
        return false;
    if (!pattern && !nvn_vk_gpu_buffer(&pattern, &pattern_mem, FILL_PATTERN)) {
        pattern = NULL;
        rl_log(RL_LOG_ERROR, "nvn", "cannot make the buffer that fills past %llu MiB",
               (unsigned long long)(NVN_VK_FILL_LIMIT >> 20));
        return false;
    }
    nvn_vk_barrier(cb);
    VK(vkCmdFillBuffer)(cb, pattern, 0, FILL_PATTERN, value);
    nvn_vk_barrier(cb);
    VkBufferCopy cp[64];
    uint32_t n = 0;
    for (uint64_t at = off + low, end = off + size; at < end; at += FILL_PATTERN) {
        cp[n++] = (VkBufferCopy){ .srcOffset = 0, .dstOffset = at, .size = end - at < FILL_PATTERN ? end - at : FILL_PATTERN };
        if (n == sizeof cp / sizeof cp[0] || at + FILL_PATTERN >= end) {
            VK(vkCmdCopyBuffer)(cb, pattern, buf, n, cp);
            n = 0;
        }
    }
    nvn_vk_barrier(cb);
    return true;
}

void nvn_vk_dispatch_indirect(VkCommandBuffer cb, VkBuffer ibuf, uint64_t ioff, VkBuffer c0, uint64_t c0_off)
{
    if (c0) {
        VkBufferCopy cp = { .srcOffset = ioff, .dstOffset = c0_off, .size = 12 };
        VK(vkCmdCopyBuffer)(cb, ibuf, c0, 1, &cp);
        nvn_vk_barrier(cb);
    }
    VK(vkCmdDispatchIndirect)(cb, ibuf, ioff);
}

static bool wait_submitted(void);

void nvn_vk_pass_next_writes(uint32_t mask) { RC()->next_writes = mask & ALL_ATTACHMENTS; }

/** @brief The attachment bits of the open pass that op_reads holds. */
static uint32_t op_read_bits(void)
{
    if (RC()->op_reads.full)
        return ALL_ATTACHMENTS;
    uint32_t bits = 0;
    for (uint32_t j = 0; j < RC()->op_reads.n; j++)
        for (uint32_t i = 0; i <= MAX_RT; i++)
            if (RC()->open_pass.images[i] == RC()->op_reads.v[j])
                bits |= 1u << i;
    return bits;
}

static VkImageSubresourceRange range_of(const vimg *v);

/** @brief Whether g.cb holds commands not yet submitted (nvn_vk_recording). */
static bool g_recording;
static uint64_t batch_bytes;

static void cs_add(cs_set *s, uint64_t lo, uint64_t size, bool write)
{
    if (s->n == sizeof s->r / sizeof s->r[0]) {
        s->full = true;
        return;
    }
    s->r[s->n].lo = lo;
    s->r[s->n].hi = lo + (size ? size : 1);
    s->r[s->n++].write = write;
}

void nvn_vk_dispatch_reset(void)
{
    RC()->open_cs.next.n = 0;
    RC()->open_cs.next.full = false;
}

void nvn_vk_dispatch_buffer(uint64_t addr, uint64_t size, bool write) { cs_add(&RC()->open_cs.next, addr, size, write); }

void nvn_vk_dispatch_anywhere(void) { RC()->open_cs.next.full = true; }

bool nvn_dispatch_unbounded(uint32_t kind)
{
    return kind == NVN_IFACE_GLOBAL_MEMORY || kind == NVN_IFACE_GLOBAL_STORE || kind == NVN_IFACE_BINDLESS;
}

void nvn_vk_dispatch_image(const vimg *v, uint32_t level, bool one_level, uint32_t layer, uint32_t layers, bool write)
{
    if (!v)
        return;
    if (!rc_cur && write && nvn_flash_on())
        nvn_flash_wrote(v, level, layer);
    if (!rc_cur && write && !level && !layer)
        nvn_motion_ui_written(v);
    if (!rc_cur && write && !level && !layer && v->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32)
        nvn_motion_resolve(v);
    const nvn_tex_desc *d = &v->d;
    uint32_t nlev = d->levels ? d->levels : 1, nlay = range_of(v).layerCount;
    if (d->target == NVN_TARGET_3D || d->target == NVN_TARGET_BUFFER || !d->layer_stride || nlev > NVN_TEX_MAX_LEVELS ||
        level >= nlev || layer >= nlay) {
        cs_add(&RC()->open_cs.next, v->storage, d->size, write);
        return;
    }
    if (!layers || layers > nlay - layer)
        layers = nlay - layer;
    uint32_t last = one_level ? level : nlev - 1;
    uint64_t end = last + 1 < nlev ? d->level_offset[last + 1] : d->layer_stride;
    if (end <= d->level_offset[level] || end > d->layer_stride ||
        (uint64_t)(layer + layers) * d->layer_stride > d->size) {
        cs_add(&RC()->open_cs.next, v->storage, d->size, write);
        return;
    }
    if (layers > 8) {
        cs_add(&RC()->open_cs.next, v->storage + (uint64_t)layer * d->layer_stride + d->level_offset[level],
               (uint64_t)(layers - 1) * d->layer_stride + end - d->level_offset[level], write);
        return;
    }
    for (uint32_t k = layer; k < layer + layers; k++)
        cs_add(&RC()->open_cs.next, v->storage + (uint64_t)k * d->layer_stride + d->level_offset[level],
               end - d->level_offset[level], write);
}

/** @brief Whether the next dispatch may run beside the open ones: no range of it meets one of theirs that either writes. */
static bool cs_independent(void)
{
    if (RC()->open_cs.done.full || RC()->open_cs.next.full)
        return false;
    for (uint32_t i = 0; i < RC()->open_cs.next.n; i++)
        for (uint32_t j = 0; j < RC()->open_cs.done.n; j++)
            if ((RC()->open_cs.next.r[i].write || RC()->open_cs.done.r[j].write) && RC()->open_cs.next.r[i].lo < RC()->open_cs.done.r[j].hi &&
                RC()->open_cs.done.r[j].lo < RC()->open_cs.next.r[i].hi)
                return false;
    return true;
}

/** @brief Ends the open dispatches with a barrier on all commands. */
static void cs_close(void)
{
    if (!RC()->open_cs.open)
        return;
    RC()->open_cs.open = false;
    RC()->open_cs.done.n = 0;
    RC()->open_cs.done.full = false;
    nvn_vk_barrier(g.cb);
    nvn_gpuprof_mark_kinds();
}

void nvn_vk_before_cmd(unsigned cmd)
{
    if (rc_cur)
        return;
    if (cmd == VKG_vkCmdDispatch && !cs_guest_next)
        return;
    if (cs_guest_debt)
        cs_close();
    cs_clean_cb = NULL;
}

static void cs_guest_handoff(void)
{
    if (cs_guest_debt)
        cs_close();
    cs_recording_cb = cs_clean_cb = NULL;
}

/** @brief RELIFT_NVN_CS_BARRIER=narrow (default off): a dispatch that follows a dispatch waits with a compute-to-compute shader barrier instead of the all-commands one. */
static bool cs_narrow_barrier(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_CS_BARRIER");
        on = e && !strcmp(e, "narrow");
    }
    return on != 0;
}

static bool ubo_pending(void);

bool nvn_vk_begin_dispatch(replay *r)
{
    if (r && r->begin_failed)
        return false;
    if (g_recording && RC()->open_cs.open && cs_guest_next) {
        if (ubo_pending())
            return nvn_vk_begin(r);
        VkMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                               VK_ACCESS_UNIFORM_READ_BIT };
        /* The narrow barrier is not itself mixed work. Keep the broad dependency owed until mixed work or submit. */
        cs_guest_debt = cs_guest_next = false;
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b,
                                 0, NULL, 0, NULL);
        cs_clean_cb = g.cb;
        cs_guest_debt = true;
        RC()->open_cs.done.n = 0;
        RC()->open_cs.done.full = false;
        nvn_gpuprof_mark_kinds();
        return true;
    }
    if (g_recording && RC()->open_cs.open && r->st->compute_overlap && cs_independent())
        return true;
    if (g_recording && RC()->open_cs.open && !RC()->open_pass.open && cs_narrow_barrier()) {
        /* Dispatch after dispatch: only shader reads and writes need ordering, not every stage and access. */
        VkMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b,
                                 0, NULL, 0, NULL);
        RC()->open_cs.done.n = 0;
        RC()->open_cs.done.full = false;
        return true;
    }
    return nvn_vk_begin(r);
}

static inline __attribute__((always_inline)) void pass_drew(const char *vs, const char *fs, uint32_t count, bool mesh)
{
    for (uint32_t i = 0; i <= MAX_RT; i++)
        if (RC()->open_pass.open && RC()->open_pass.images[i] && (RC()->open_pass.op_writes & (1u << i))) {
            vimg *v = RC()->open_pass.images[i];
            bool bounded = !rc_cur && !i && RC()->open_pass.ncolor == 1 && v->black_border && v->damage.extent.width;
            nvn_vk_written(v);
            if (bounded)
                v->black_border = true;
        }
    if (!RC()->open_pass.draws++ && fs)
        snprintf(RC()->open_pass.fs, sizeof RC()->open_pass.fs, "%s", fs);
    if (!rc_cur)
        nvn_gpuprof_draw(vs, fs, RC()->open_pass.area.extent.width, RC()->open_pass.area.extent.height, count, mesh);
}

void nvn_vk_pass_drew(const char *vs, const char *fs, uint32_t count)
{
    pass_drew(vs, fs, count, false);
}

static uint64_t mesh_draws_kept;

void nvn_vk_mesh_drew(const char *ms, const char *fs, uint32_t count)
{
    if (RC()->open_pass.open)
        nvn_stat_add(&mesh_draws_kept, 1);
    pass_drew(ms, fs, count, true);
}

uint64_t nvn_vk_mesh_draws_kept(void) { return __atomic_load_n(&mesh_draws_kept, __ATOMIC_RELAXED); }

void nvn_vk_dispatched(void)
{
    RC()->op_reads.n = 0;
    RC()->op_reads.full = false;
    RC()->open_cs.open = true;
    for (uint32_t i = 0; i < RC()->open_cs.next.n; i++)
        cs_add(&RC()->open_cs.done, RC()->open_cs.next.r[i].lo, RC()->open_cs.next.r[i].hi - RC()->open_cs.next.r[i].lo, RC()->open_cs.next.r[i].write);
    RC()->open_cs.done.full |= RC()->open_cs.next.full;
    nvn_vk_dispatch_reset();
    if (nvn_flash_pending()) {
        cs_close();
        nvn_flash_thumbs(NULL, "dispatch");
    }
}

/** @brief The command run_cmd runs (NVN_CMD_COUNT between commands), and the pass ends by it. */
static _Thread_local uint32_t cur_op = NVN_CMD_COUNT;
static uint64_t pend_by_op[NVN_CMD_COUNT + 1], pend_reading;

void nvn_vk_reading(const vimg *v)
{
    if (!v)
        return;
    struct nvn_rctx *c = RC();
    if (!c->op_reads.full) {
        uint32_t i = 0;
        while (i < c->op_reads.n && c->op_reads.v[i] != v)
            i++;
        if (i == c->op_reads.n) {
            if (i < sizeof c->op_reads.v / sizeof *c->op_reads.v)
                c->op_reads.v[c->op_reads.n++] = v;
            else
                c->op_reads.full = true;
        }
    }
    if (!c->open_pass.open)
        return;
    for (uint32_t i = 0; i <= MAX_RT; i++)
        if (RC()->open_pass.images[i] == v) {
            if (RC()->open_pass.wrote & (1u << i)) {
                nvn_stat_add(&pend_reading, 1);
                nvn_vk_end_rendering();
            } else {
                RC()->open_pass.read |= 1u << i;
            }
            return;
        }
}

/**
 * @brief RELIFT_NVN_GBAR_BOUND, a measurement only (wrong where draws after the barrier read what the pass wrote): a game
 * barrier of bits 0x12 with a render pass open keeps the pass and records nothing. An upper bound on what a narrower
 * translation of such barriers can give.
 */
static bool gbar_bound(uint32_t bits)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return bits == 0x12 && RC()->open_pass.open && nvn_flag("RELIFT_NVN_GBAR_BOUND", &on, &is_ab);
}

void nvn_vk_game_barrier_bits(replay *r, uint32_t bits)
{
    if (gbar_bound(bits)) {
        nvn_stat_add(&nvn_ab_engaged, 1);
        return;
    }
    if (!rc_cur && bits == 0x20 && g_recording && RC()->open_cs.open && !RC()->open_pass.open && g.cb && cs_clean_cb == g.cb) {
        cs_guest_debt = cs_guest_next = true;
        return;
    }
    nvn_vk_game_barrier(r);
}

void nvn_vk_game_barrier(replay *r)
{
    (void)r;
    if (!g_recording)
        return;
    if (RC()->open_cs.open)
        cs_close();
    else if (RC()->open_pass.open)
        nvn_vk_end_rendering();
    else
        nvn_vk_barrier(g.cb);
}

/**
 * @brief Render passes begun and ended since the start (nvn_vk_pass_report); ended_rw: ended because an op writes an
 * attachment a draw of the pass sampled.
 */
static uint64_t passes_begun, passes_ended, passes_ended_rw;

/** @brief Chunk hand-offs made inside an open render pass (nvn_vk_chunk_split), for nvn_vk_pass_report. */
static uint64_t midpass_handoffs;

bool nvn_vk_pass_open(void) { return g_recording && RC()->open_pass.open; }

uint64_t nvn_vk_passes_begun(void) { return __atomic_load_n(&passes_begun, __ATOMIC_RELAXED); }

static void pass_sites_report(double frames);

void nvn_vk_pass_report(double frames)
{
    static uint64_t begun_was, ended_was, breaks_was, kept_was, mid_was, mesh_was, rw_was, rd_was;
    uint64_t rw = __atomic_load_n(&passes_ended_rw, __ATOMIC_RELAXED), rd = __atomic_load_n(&pend_reading, __ATOMIC_RELAXED);
    rl_log(RL_LOG_INFO, "nvn",
           "render passes ended per present for a sampled attachment: %.1f read after a write, %.1f written after a read",
           (double)(rd - rd_was) / frames, (double)(rw - rw_was) / frames);
    rw_was = rw;
    rd_was = rd;
    uint64_t mesh = __atomic_load_n(&mesh_draws_kept, __ATOMIC_RELAXED);
    uint64_t begun = __atomic_load_n(&passes_begun, __ATOMIC_RELAXED);
    uint64_t ended = __atomic_load_n(&passes_ended, __ATOMIC_RELAXED);
    uint64_t mid = __atomic_load_n(&midpass_handoffs, __ATOMIC_RELAXED);
    uint64_t breaks, kept;
    nvn_counters_pass_counts(&breaks, &kept);
    rl_log(RL_LOG_INFO, "nvn",
           "render passes per present: %.1f begun, %.1f ended (%.1f at a counter event, %.1f otherwise); %.1f counter "
           "events kept inside a pass; %.1f mid-pass hand-offs; %.1f mesh draws left in their pass",
           (double)(begun - begun_was) / frames, (double)(ended - ended_was) / frames,
           (double)(breaks - breaks_was) / frames, (double)(ended - ended_was - (breaks - breaks_was)) / frames,
           (double)(kept - kept_was) / frames, (double)(mid - mid_was) / frames, (double)(mesh - mesh_was) / frames);
    mesh_was = mesh;
    mid_was = mid;
    begun_was = begun;
    ended_was = ended;
    breaks_was = breaks;
    kept_was = kept;
    pass_sites_report(frames);
}

/** @brief Pass ends by their two calling frames and the in-run A/B arm (0 without one), for nvn_vk_pass_report. */
typedef struct pass_site {
    const void *at[2];
    uint64_t n[2];
} pass_site;
#define PASS_SITES 48
static pass_site pass_sites[PASS_SITES];

/** @brief Counts one pass end from (a0, a1) in arm; a full table drops new sites. Replay thread only. */
static void pass_site_note(const void *a0, const void *a1, int arm)
{
    for (uint32_t k = 0; k < PASS_SITES; k++) {
        pass_site *ps = &pass_sites[k];
        if (!ps->at[0]) {
            ps->at[0] = a0;
            ps->at[1] = a1;
        }
        if (ps->at[0] == a0 && ps->at[1] == a1) {
            ps->n[arm & 1]++;
            return;
        }
    }
}

/** @brief Logs the pass-end sites since the last report per present and arm, binary offsets for addr2line. */
static void pass_sites_report(double frames)
{
    static uint64_t was[PASS_SITES][2];
    double fr[2] = { frames, frames };
    if (ab.on > 0 && ab.n[0] + ab.n[1]) {
        /* in an in-run A/B the presents split between the arms about evenly */
        fr[0] = fr[1] = frames / 2;
    }
    char line[2400];
    size_t o = 0;
    for (uint32_t k = 0; k < PASS_SITES && pass_sites[k].at[0] && o < sizeof line - 200; k++) {
        pass_site *ps = &pass_sites[k];
        uint64_t d0 = ps->n[0] - was[k][0], d1 = ps->n[1] - was[k][1];
        was[k][0] = ps->n[0];
        was[k][1] = ps->n[1];
        if (!d0 && !d1)
            continue;
        uintptr_t rel[2];
        for (int j = 0; j < 2; j++) {
            rel[j] = rl_crash_os_module_offset(ps->at[j], NULL, NULL);
        }
        o += (size_t)snprintf(line + o, sizeof line - o, "%s0x%llx<0x%llx %.1f/%.1f", o ? "; " : "",
                              (unsigned long long)rel[0], (unsigned long long)rel[1], (double)d0 / fr[0],
                              (double)d1 / fr[1]);
    }
    if (o)
        rl_log(RL_LOG_INFO, "nvn", "render pass ends per present by site (caller<its caller, arm 0/arm 1): %s", line);
}

void nvn_vk_end_rendering(void)
{
    if (!RC()->open_pass.open)
        return;
    nvn_stat_add(&pend_by_op[cur_op < NVN_CMD_COUNT ? cur_op : NVN_CMD_COUNT], 1);
    RC()->open_pass.open = false;
    nvn_stat_add(&passes_ended, 1);
    /* The caller's caller by the frame chain (the runtime is built with frame pointers): saved frame, then return. */
    void *const *fp = __builtin_frame_address(0);
    void *const *up = fp ? (void *const *)fp[0] : NULL;
    if (!rc_cur)
        pass_site_note(__builtin_return_address(0), up ? up[1] : NULL, ab.on > 0 ? __atomic_load_n(&nvn_ab_arm, __ATOMIC_RELAXED) : 0);
    nvn_counters_close_query();
    VK(vkCmdEndRendering)(g.cb);
    if (!rc_cur)
        nvn_gpucount_pass_end("pass %ux%u c%u%s %u draws%s%.8s", RC()->open_pass.area.extent.width, RC()->open_pass.area.extent.height,
                          RC()->open_pass.ncolor, RC()->open_pass.depth ? " d" : "", RC()->open_pass.draws, RC()->open_pass.fs[0] ? " fs " : "",
                          RC()->open_pass.fs);
    nvn_vk_barrier(g.cb);
    if (!rc_cur)
        nvn_ssaa_end(RC()->open_pass.wrote);
    if (!rc_cur && nvn_flash_on()) {
        for (uint32_t i = 0; i < RC()->open_pass.ncolor; i++)
            nvn_flash_wrote(RC()->open_pass.images[i], RC()->open_pass.level[i], RC()->open_pass.layer[i]);
        nvn_flash_thumbs(NULL, RC()->open_pass.what ? RC()->open_pass.what : "pass");
    }
    if (!rc_cur)
        nvn_gpuprof_mark("pass %ux%u c%u%s %u draws%s%.8s", RC()->open_pass.area.extent.width, RC()->open_pass.area.extent.height,
                     RC()->open_pass.ncolor, RC()->open_pass.depth ? " d" : "", RC()->open_pass.draws, RC()->open_pass.fs[0] ? " fs " : "",
                     RC()->open_pass.fs);
}

bool nvn_vk_recording(void) { return g_recording; }

void nvn_vk_assume_recording(bool on) { g_recording = on; }

/** @brief When the batch being recorded began (host clock, ns); chunked submission measures its age from here. */
static int64_t g_batch_t0;
/** @brief Draws and dispatches replayed into the batch being recorded (reset when a batch begins; RELIFT_NVN_CHUNK_WORK). */

/**
 * @brief How long a command set's batch records before it is submitted at the next render-pass boundary, so the GPU
 * works on a set while the replay records the rest of it, as the console's driver hands work on while the game goes
 * on: 0.3 ms (measured on Ocarina's house: 26.6 ms a frame without, 21.5 with). RELIFT_NVN_CHUNK_MS=<ms> sets
 * another for a measurement, 0 none.
 */
static int64_t chunk_ns(void)
{
    static int64_t v = -1;
    if (v < 0) {
        const char *e = getenv("RELIFT_NVN_CHUNK_MS");
        v = e ? (int64_t)(atof(e) * 1e6) : 300000;
    }
    return v;
}

bool nvn_vk_tile_chunk(bool turnip_kgsl, uint32_t colors, bool depth, uint32_t draws)
{
    return turnip_kgsl && colors >= 5 && depth && draws >= 384;
}

bool nvn_vk_chunk_due(int64_t age_ns, bool pass_open, bool compute_open, int64_t limit_ns, bool device_busy)
{
    return limit_ns > 0 && !pass_open && (!compute_open || (!rc_cur && cs_guest_next)) && age_ns >= limit_ns &&
           !device_busy;
}

/**
 * @brief RELIFT_NVN_CHUNK_IDLE (on, 0 off): an early hand-off is made only while the device has nothing left to run
 * (the newest submitted batch wrote its done word). While batches are still queued the device has work, and a
 * hand-off only adds a batch, a slot wait and, inside a pass, a pass end and begin. Measured on the Thor's FE scene:
 * 77 chunk batches a present, each waiting for a slot. Only when batches are handed over changes, not their work.
 */
static bool chunk_idle_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_CHUNK_IDLE", &on, &is_ab) == 1;
}

/** @brief The slot of the newest submitted batch, or -1 before the first. */
static int g_newest_slot = -1;

static bool slot_done(uint32_t s);

/** @brief Whether the device still has submitted work to run, known without waiting; false when unsure. */
static bool device_busy_now(void)
{
    return chunk_idle_on() && g_newest_slot >= 0 && !slot_done((uint32_t)g_newest_slot);
}

/** @brief nvn_vk_midpass_force's value: -1 reads RELIFT_NVN_MIDPASS. */
static int midpass_forced = -1;

void nvn_vk_midpass_force(int on) { midpass_forced = on; }

/**
 * @brief RELIFT_NVN_MIDPASS (on, 0 off; measured on Ocarina -0.22 ms a present): a chunk that comes due inside an open render pass is
 * handed to the GPU there, not at the pass's end, so the GPU starts a long pass while the replay still records it.
 * Vulkan cannot resume a suspended pass in a later queue submit (VUID-VkSubmitInfo2-commandBuffer-06010: suspended
 * instances must be resumed later within the same pCommandBufferInfos), so the pass ends there and the next batch
 * begins it again on the same attachments, as Longshot's parts do (gpu/vk/vk_replay.cpp split_part). Exact: relift's
 * passes always load and store their attachments (begin_rendering), queries end at a pass end and their report sums
 * the slots (nvn_counters.c query_in_pass), and conditional rendering and transform feedback begin and end per draw.
 */
static bool midpass_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    if (midpass_forced >= 0)
        return midpass_forced != 0;
    return nvn_flag_on("RELIFT_NVN_MIDPASS", &on, &is_ab) == 1;
}

static bool ubo_pending(void) { return RC()->ubo_owed.owed; }

/** @brief Records the barrier owed after uniform buffer updates, if any. */
static void ubo_pay(void)
{
    if (!RC()->ubo_owed.owed)
        return;
    RC()->ubo_owed.owed = false;
    RC()->ubo_owed.n = 0;
    nvn_vk_barrier(g.cb);
}

#ifdef RL_NVN_BEGIN_TEST
static _Thread_local unsigned fail_begin_countdown;
static _Thread_local void (*fail_begin_observer)(unsigned);
_Thread_local void (*nvn_vk_test_failed_begin)(unsigned);

bool nvn_vk_test_fail_begin(unsigned nth, void (*unexpected)(unsigned))
{
    bool fired = nvn_vk_test_failed_begin != NULL;
    nvn_vk_test_failed_begin = NULL;
    fail_begin_countdown = nth;
    fail_begin_observer = unexpected;
    return fired;
}

void nvn_vk_test_after_failed_begin(unsigned cmd)
{
    const char *name = vkg_cmds[cmd].name;
    if (!strncmp(name, "vkCmd", 5) || !strncmp(name, "vkQueueSubmit", 13) || cmd == VKG_vkBeginCommandBuffer)
        nvn_vk_test_failed_begin(cmd);
}
#endif

bool nvn_vk_begin(replay *r)
{
    if (r && r->begin_failed)
        return false;
#ifdef RL_NVN_BEGIN_TEST
    if (fail_begin_countdown && --fail_begin_countdown == 0) {
        nvn_vk_test_failed_begin = fail_begin_observer;
        return false;
    }
#endif
    if (g_recording && !RC()->ubo_in_update)
        ubo_pay();
    if (g_recording) {
        nvn_vk_end_rendering();
        cs_close();
        return true;
    }
    if (NVN_OWNER("a new command buffer"))
        return false;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    nvn_vk_late_drain();
    nvn_dyn_reset();
    if (VK(vkResetCommandBuffer)(g.cb, 0) != VK_SUCCESS || VK(vkBeginCommandBuffer)(g.cb, &bi) != VK_SUCCESS)
        return false;
    nvn_rec_start(g.cb);
    nvn_counters_batch_begin(g.cb);
    cs_recording_cb = cs_clean_cb = g.cb;
    g_recording = true;
    batch_bytes = 0;
    g_batch_t0 = now_ns();
    RC()->batch_work = 0;
    if (!gpu_ts.pool && !gpu_ts.failed && gpu_ts.period_ns > 0 && !g.device_on_cpu) {
        VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                     .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                     .queryCount = 2 * NVN_SLOTS };
        gpu_ts.failed = VK(vkCreateQueryPool)(g.dev, &qi, NULL, &gpu_ts.pool) != VK_SUCCESS;
    }
    if (gpu_ts.pool) {
        VK(vkResetQueryPool)(g.dev, gpu_ts.pool, 2 * g.slot, 2);
        VK(vkCmdWriteTimestamp)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, gpu_ts.pool, 2 * g.slot);
    }
    nvn_gpuprof_batch_begin();
    return true;
}

bool nvn_vk_begin_report(replay *r, const char *tool)
{
    return nvn_vk_begin(r) || nvn_vk_begin_error(r, tool);
}

bool nvn_vk_begin_error(replay *r, const char *tool)
{
    if (r && r->begin_failed)
        return false;
    if (rc_cur) {
        nvn_vk_range_fail("the host device could not begin a command buffer");
    } else if (tool) {
        rl_log(RL_LOG_ERROR, "nvn", "%s: the host device could not begin a command buffer", tool);
    } else {
        if (r)
            r->begin_failed = true;
        if (r && r->c)
            nvn_vk_fatal(r->c, "the host device could not begin a command buffer");
        else
            rl_log(RL_LOG_ERROR, "nvn", "the host device could not begin a command buffer");
    }
    return false;
}

/**
 * @brief Logs what VK_EXT_device_fault tells about the lost device, once per process: its description, each faulting
 * address with what of the layer's pools held it (live, freed, or the nearest), and the vendor records.
 */
const char *nvn_vk_fault_type(int type)
{
    static const char *const names[] = { "no address",
                                         "an invalid read",
                                         "an invalid write",
                                         "an invalid instruction fetch",
                                         "a shader program counter, unknown",
                                         "a shader program counter, invalid",
                                         "a shader program counter at the fault" };
    return type >= 0 && type < (int)(sizeof names / sizeof names[0]) ? names[type] : "an unknown kind";
}

nvn_draw_history nvn_recent_draws;

void nvn_draw_remember(nvn_draw_history *history, uint64_t seq, const nvn_draw_crumb *draw)
{
    nvn_draw_batch *b = rc_cur ? &rc_cur->draw_tail
                                                               : &history->batches[seq % (NVN_SLOTS + 1)];
    if (b->seq != seq) {
        b->seq = seq;
        b->draws = 0;
    }
    b->tail[b->draws++ % NVN_DRAW_TAIL] = *draw;
}

static void draw_history_join(const nvn_draw_batch *tail)
{
    if (!tail->draws)
        return;
    nvn_draw_batch *b = &nvn_recent_draws.batches[tail->seq % (NVN_SLOTS + 1)];
    if (b->seq != tail->seq) {
        b->seq = tail->seq;
        b->draws = 0;
    }
    uint64_t start = tail->draws > NVN_DRAW_TAIL ? tail->draws - NVN_DRAW_TAIL : 0;
    for (uint64_t i = start; i < tail->draws; i++)
        b->tail[(b->draws + i) % NVN_DRAW_TAIL] = tail->tail[i % NVN_DRAW_TAIL];
    b->draws += tail->draws;
}

void nvn_draw_history_text(const nvn_draw_history *history, uint64_t finished, uint64_t submitted, char *out, size_t cap)
{
    size_t at = 0;
    if (cap)
        out[0] = 0;
    for (uint64_t seq = finished + 1; seq <= submitted + 1 && at < cap; seq++) {
        const nvn_draw_batch *b = &history->batches[seq % (NVN_SLOTS + 1)];
        if (b->seq != seq || !b->draws)
            continue;
        at += (size_t)snprintf(out + at, cap - at, "\nbatch %llu %s (%llu draws):", (unsigned long long)seq,
                               seq > submitted ? "not submitted" : "submitted", (unsigned long long)b->draws);
        uint64_t start = b->draws > NVN_DRAW_TAIL ? b->draws - NVN_DRAW_TAIL : 0;
        for (uint64_t i = start; i < b->draws && at < cap; i++) {
            const nvn_draw_crumb *d = &b->tail[i % NVN_DRAW_TAIL];
            at += (size_t)snprintf(out + at, cap - at,
                "\n  #%llu vs=%.16s fs=%.16s pipe=0x%llx count=%u instances=%u first=%u base=%d instanceBase=%u "
                "args=0x%llx index=0x%llx vertex=0x%llx+%llu indexBytes=%u",
                (unsigned long long)i + 1, d->vs, d->fs, (unsigned long long)d->pipe, d->count, d->instances,
                d->first, d->base, d->instance_base, (unsigned long long)d->args, (unsigned long long)d->index,
                (unsigned long long)d->vertex, (unsigned long long)d->vertex_size, d->index_bytes);
        }
    }
}

/** @brief The first device fault; subsequent stops reuse the same diagnosis. */
static char g_lost[1024];

const char *nvn_vk_lost_text(void) { return g_lost[0] ? g_lost : NULL; }

void nvn_vk_missing_signal(const char *kind, uintptr_t object, const char *unit, uint64_t want, uint64_t limit)
{
    if (!g_lost[0])
        snprintf(g_lost, sizeof g_lost, "rejected GPU wait without a prior signal: %s 0x%llx %s %llu (first missing %llu)",
                 kind, (unsigned long long)object, unit, (unsigned long long)want, (unsigned long long)limit);
}

void nvn_vk_lost_note(const char *desc, const int *types, const uint64_t *addrs, const char *const *where, uint32_t n)
{
    if (g_lost[0])
        return;
    size_t at = (size_t)snprintf(g_lost, sizeof g_lost, "the host device was lost%s%s", desc && desc[0] ? ": " : "",
                                 desc ? desc : "");
    for (uint32_t i = 0; i < n && at < sizeof g_lost; i++)
        at += (size_t)snprintf(g_lost + at, sizeof g_lost - at, "%s %s 0x%llx (%s)", i ? ";" : "; the fault:",
                               nvn_vk_fault_type(types[i]), (unsigned long long)addrs[i], where && where[i] ? where[i] : "");
    if (!n && at < sizeof g_lost)
        snprintf(g_lost + at, sizeof g_lost - at, "; the host gave no fault address");
}

static void fault_report(void)
{
    static int done;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_RELAXED))
        return;
    nvn_untile_report_lost();
    if (!g.device_fault) {
        nvn_vk_lost_note("the host has no device fault reports", NULL, NULL, NULL, 0);
        return;
    }
    VkDeviceFaultCountsEXT n = { .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };
    if (VK(vkGetDeviceFaultInfoEXT)(g.dev, &n, NULL) < 0) {
        rl_log(RL_LOG_ERROR, "nvn", "device fault: the host gives no fault information");
        nvn_vk_lost_note("the host gives no fault information", NULL, NULL, NULL, 0);
        return;
    }
    VkDeviceFaultAddressInfoEXT *a = calloc(n.addressInfoCount + 1, sizeof *a);
    VkDeviceFaultVendorInfoEXT *v = calloc(n.vendorInfoCount + 1, sizeof *v);
    if (!a || !v) {
        free(a);
        nvn_valid_touch_by(4);
        free(v);
        nvn_vk_lost_note(NULL, NULL, NULL, NULL, 0);
        return;
    }
    VkDeviceFaultInfoEXT info = { .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, .pAddressInfos = a, .pVendorInfos = v };
    n.vendorBinarySize = 0;
    if (VK(vkGetDeviceFaultInfoEXT)(g.dev, &n, &info) >= 0) {
        rl_log(RL_LOG_ERROR, "nvn", "device fault: %s (%u addresses, %u vendor records)", info.description,
               n.addressInfoCount, n.vendorInfoCount);
        enum { KEEP = 4 };
        int types[KEEP];
        uint64_t addrs[KEEP];
        static char where[KEEP][256];
        const char *wp[KEEP];
        uint32_t kept = 0;
        for (uint32_t i = 0; i < n.addressInfoCount; i++) {
            char w[512];
            nvn_gpu_describe(a[i].reportedAddress, w, sizeof w);
            rl_log(RL_LOG_ERROR, "nvn", "device fault address: %s, type %d, 0x%llx (precision 0x%llx): %s",
                   nvn_vk_fault_type((int)a[i].addressType), (int)a[i].addressType,
                   (unsigned long long)a[i].reportedAddress, (unsigned long long)a[i].addressPrecision, w);
            if (kept < KEEP) {
                types[kept] = (int)a[i].addressType;
                addrs[kept] = a[i].reportedAddress;
                snprintf(where[kept], sizeof where[kept], "%s", w);
                wp[kept] = where[kept];
                kept++;
            }
        }
        for (uint32_t i = 0; i < n.vendorInfoCount; i++)
            rl_log(RL_LOG_ERROR, "nvn", "device fault vendor record: %s (code 0x%llx, data 0x%llx)", v[i].description,
                   (unsigned long long)v[i].vendorFaultCode, (unsigned long long)v[i].vendorFaultData);
        nvn_vk_lost_note(info.description, types, addrs, wp, kept);
    } else {
        nvn_vk_lost_note("the host gives no fault information", NULL, NULL, NULL, 0);
    }
    free(a);
    nvn_valid_touch_by(4);
    free(v);
}

/**
 * @brief The batch each slot submitted and that was not yet waited for (see nvn_vk_submit): whether there is one, its
 * number (counted from 1), when it was submitted, and whether it may write guest memory (nvn_vk_mark_write). A slot's
 * command buffer, arena, descriptor pools and queries stay its batch's until wait_slot waits for it. g_finished is the
 * number of the last batch known finished.
 */
/**
 * @brief Guest byte ranges a batch's GPU work may write, kept exactly, sorted by address and merged where they touch:
 * the arrays grow as a batch notes more ranges (from WRITE_RANGES), so a batch that writes many places still names
 * them and a lookup is a binary search; only a failed allocation makes it all.
 */
#define WRITE_RANGES 64u
/** @brief The ranges of ranged write-anywhere marks a write set keeps (write_set rlo/rhi). */
#define RANGED_MARKS 8u

typedef struct write_set {
    /** @brief all: anything may be written; overflow: because the ranges could not be kept (not only by marking stores). */
    bool all, overflow;
    /**
     * @brief Any mirror page may be written, besides the ranges: the batch runs stores through built addresses that
     * mark their pages (nvn_vk_mark_store), and its written-page bitmap is not back yet. It names the mirrors as they
     * are when asked (nvn_mirror_guest); once the batch completes, the pages it marked wait for their readback, which
     * takes them as its exact ranges (nvn_mirror_batch_writes).
     */
    bool marks;
    uint32_t n, cap;
    uint64_t *lo, *hi;
    /** @brief For RELIFT_NVN_CODE_WAIT_LOG: the program (key prefix) and the line that first set all. */
    char all_key[24];
    int all_line;
    /**
     * @brief Of the marks that set all: all_marks counts them, ranged_marks those a compute dispatch of a program whose
     * NVN_IFACE_STORE_RANGE records hold every store then named by its ranges (rlo/rhi, guest addresses, rn of them);
     * unranged: all was set another way, or a ranged dispatch could not name its ranges. Only the texture id
     * evaluation of register-handle draws reads these (nvn_vk_unsettled_ranged).
     */
    uint32_t all_marks, ranged_marks, rn;
    bool unranged;
    uint64_t rlo[RANGED_MARKS], rhi[RANGED_MARKS];
    /**
     * @brief Ranges a dispatch's stores were given from c[1] words that a batch before it may still write
     * (nvn_vk_mark_write_verified): the words, their bytes as read and the CPU write stamp then. The set writes only
     * its ranges once no other batch may write the words and they still hold those bytes; until then anywhere.
     */
    uint32_t nv;
    /** @brief The verify entries held once (ws_verified): no batch before can change the words, so only CPU writes are checked again. */
    bool vok;
    nvn_store_input v[4];
} write_set;

static struct {
    bool on;
    /**
     * @brief readback: the batch recorded the mirror readback step (nvn_mirror_record_readback), applied when it is
     * waited for; lands: that step copies segments or a page bitmap (nvn_mirror_lands); copies: bytes waited for a
     * readback when it was submitted, so its submit waits.
     */
    bool readback, lands, copies;
    write_set w;
    /** @brief The timeline value the batch signals (0 without the timeline). */
    uint64_t seq, signal;
    int64_t t1;
    /** @brief The host signals the value once the fence signals (see tl). */
    bool host;
    /** @brief The number of the mirror readback the batch carries (nvn_mirror_recorded_gen when it was sent). */
    uint64_t gen;
} pending[NVN_SLOTS];
static uint64_t g_submitted, g_finished;

/** @brief The slot in flight whose mirror readback has not landed (pending.lands), or -1. */
static int landing_slot(void)
{
    /* a slot whose readback the landing thread landed already is done with it, though not waited for yet */
    uint64_t landed = nvn_mirror_landed_gen();
    int newest = -1;
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        if (pending[s].on && pending[s].lands && pending[s].gen > landed &&
            (newest < 0 || pending[s].gen > pending[newest].gen))
            newest = (int)s;
    return newest;
}

/** @brief The timeline value each recent batch signals, by sequence number (0 when it has none): what a lock-free SyncWait waits for. */
#define SEQ_RING 1024u
static uint64_t seq_signal[SEQ_RING];
/** @brief What the batch being recorded may write (nvn_vk_mark_write, nvn_vk_mark_write_range). */
static write_set g_writes;
/**
 * @brief The batch being recorded's ranged writes other than uniform updates (g_writes holds both), and its uniform
 * updates in record order with their bytes (nvn_vk_mark_uniform_update): nvn_vk_uniform_view lays these over guest
 * memory instead of submitting the batch and waiting for it (Longshot's ub_overlay).
 */
static write_set g_other;
#define UB_UPDATES 1024u
#define UB_ARENA (1u << 20)
static struct {
    uint32_t n, used;
    bool full;
    uint64_t at[UB_UPDATES], size[UB_UPDATES], off[UB_UPDATES];
    uint8_t *bytes;
} g_ub;
static bool marking_uniform;

/** @brief The call sites that made a batch one that may write anywhere (its first such mark), by count. */
static struct {
    const char *file[16];
    int line[16];
    uint64_t n[16];
} mark_sites;

/** @brief The program whose writes the next marks are for (nvn_vk_mark_program); "" when none. */
static _Thread_local char mark_key[24];

/** @brief Kinds of a range's logged write marks. */
enum { MARK_AT = 1, MARK_RANGED, MARK_STORE, MARK_RANGE, MARK_UNIFORM, MARK_PROGRAM };

/** @brief Appends n bytes to the range's mark log; false (the range fails) out of memory. */
static bool mark_log_put(const void *p, size_t n)
{
    nvn_rctx *c = rc_cur;
    if (c->marks.used + n > c->marks.cap) {
        size_t cap = c->marks.cap ? c->marks.cap * 2 : 4096;
        while (cap < c->marks.used + n)
            cap *= 2;
        uint8_t *b = realloc(c->marks.buf, cap);
        if (!b)
            return rctx_fail("no memory for the range's write marks");
        c->marks.buf = b;
        c->marks.cap = cap;
    }
    memcpy(c->marks.buf + c->marks.used, p, n);
    c->marks.used += n;
    return true;
}

typedef struct {
    uint32_t kind, line, n, marked;
    const char *file;
    uint64_t guest, size;
} mark_rec;

static void mark_log(uint32_t kind, const char *file, int line, uint32_t n, bool marked, uint64_t guest, uint64_t size,
                     const void *a, size_t an, const void *b, size_t bn)
{
    mark_rec m = { kind, (uint32_t)line, n, marked, file, guest, size };
    (void)(mark_log_put(&m, sizeof m) && (!an || mark_log_put(a, an)) && (!bn || mark_log_put(b, bn)));
}

void nvn_vk_mark_program(const char *key, int stage)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        /* the key goes with the range's marks (mark_write_at copies it) */
        char k[24];
        snprintf(k, sizeof k, "%.8s stage %d", key ? key : "", stage);
        mark_log(MARK_PROGRAM, NULL, 0, 0, false, 0, 0, k, sizeof k, NULL, 0);
        return;
    }
    snprintf(mark_key, sizeof mark_key, "%.8s stage %d", key ? key : "", stage);
}

/** @brief g_writes_gen counts the batches recorded (g_writes resets); ranged_arm is the one whose last mark is unclaimed. */
static uint64_t g_writes_gen = 1, ranged_arm;

static struct {
    const nvn_gfx *owner;
    uint64_t control, guest, offset, batch, pools;
    VkBuffer buffer;
    uint32_t stride;
    nvn_watch watch;
} xfb_begin;

static bool land_queued_at(const uint32_t *w);

static bool xfb_control_backing(uint64_t control, uint64_t *guest, VkBuffer *buffer, uint64_t *offset)
{
    if (!control || control > UINT64_MAX - 8 || !nvn_gpu_mapped(control, 4) || !nvn_gpu_mapped(control + 4, 4))
        return false;
    uint64_t at = nvn_gpu_guest(control), next = nvn_gpu_guest(control + 4);
    uint64_t off, next_off;
    void *buf, *next_buf;
    if (next != at + 4 || !nvn_guest_buffer(at, 4, &buf, &off) ||
        !nvn_guest_buffer(next, 4, &next_buf, &next_off) || buf != next_buf || off % 4 || next_off != off + 4)
        return false;
    *guest = at;
    *buffer = (VkBuffer)buf;
    *offset = off;
    return true;
}

void nvn_vk_xfb_begin(const nvn_gfx *owner, uint64_t control, VkBuffer buffer, VkDeviceSize offset, uint32_t stride)
{
    xfb_begin.stride = 0;
    uint64_t page = NVN_VM_HOST_PAGE;
    if (!g_recording || !stride || !page)
        return;
    uint64_t guest, off;
    VkBuffer buf;
    if (!xfb_control_backing(control, &guest, &buf, &off) || buf != buffer || off != offset ||
        !nvn_watch_start_exact(&xfb_begin.watch, guest / page * page, page))
        return;
    xfb_begin.owner = owner;
    xfb_begin.control = control;
    xfb_begin.guest = guest;
    xfb_begin.offset = off;
    xfb_begin.buffer = buf;
    xfb_begin.batch = g_writes_gen;
    xfb_begin.pools = nvn_pool_generation();
    xfb_begin.stride = stride;
}

bool nvn_vk_xfb_count(const nvn_gfx *owner, uint64_t control, VkBuffer *buffer, VkDeviceSize *offset, uint32_t *stride)
{
    if (!xfb_begin.stride || xfb_begin.owner != owner || xfb_begin.control != control ||
        !g_recording || xfb_begin.batch != g_writes_gen || xfb_begin.pools != nvn_pool_generation() ||
        nvn_vk_lost_text() || nvn_replay_writes_on() || g_writes.all || g_writes.marks || g_writes.nv || g_writes.overflow)
        return false;
    uint32_t known;
    uint64_t guest, off;
    VkBuffer buf;
    if (!nvn_xfb_stride_known(control, &known) || known != xfb_begin.stride ||
        !xfb_control_backing(control, &guest, &buf, &off) ||
        guest != xfb_begin.guest || buf != xfb_begin.buffer || off != xfb_begin.offset ||
        nvn_watch_cpu_changed(&xfb_begin.watch))
        return false;
    for (unsigned i = 0; i < 2; i++) {
        uint64_t word = guest + 4 * i;
        if (nvn_counters_report_due(word, 4) || land_queued_at((const uint32_t *)(rl_mem_base() + word)) ||
            nvn_vk_unsaved_over(word, 4, NULL, 0))
            return false;
    }
    *buffer = buf;
    *offset = off + 4;
    *stride = known;
    return true;
}

void nvn_vk_mark_write_at(const char *file, int line)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        mark_log(MARK_AT, file, line, 0, false, 0, 0, NULL, 0, NULL, 0);
        return;
    }
    nvn_xfb_stride_forget_all();
    g_writes.all_marks++;
    ranged_arm = g_writes_gen;
    if (!g_writes.all) {
        memcpy(g_writes.all_key, mark_key, sizeof mark_key);
        g_writes.all_line = line;
        uint32_t i = 0;
        while (i < 16 && mark_sites.file[i] && (mark_sites.file[i] != file || mark_sites.line[i] != line))
            i++;
        if (i < 16) {
            mark_sites.file[i] = file;
            mark_sites.line[i] = line;
            mark_sites.n[i]++;
        }
    }
    g_writes.all = true;
}

void nvn_vk_mark_write_ranged(const uint64_t *lo, const uint64_t *hi, uint32_t n)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        size_t bytes = n == UINT32_MAX ? 0 : (size_t)n * 8;
        mark_log(MARK_RANGED, NULL, 0, n, false, 0, 0, lo, bytes, hi, bytes);
        return;
    }
    bool armed = ranged_arm == g_writes_gen;
    ranged_arm = 0;
    if (!armed || !g_writes.all || n == UINT32_MAX || g_writes.rn + n > RANGED_MARKS) {
        g_writes.unranged = true;
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        g_writes.rlo[g_writes.rn] = lo[i];
        g_writes.rhi[g_writes.rn++] = hi[i];
    }
    g_writes.ranged_marks++;
}

static bool writes_into(const write_set *w, uint64_t lo, uint64_t hi);
static bool writes_into_read(const write_set *w, uint64_t lo, uint64_t hi);

/** @brief Whether w may write [lo, hi), taking a write-anywhere set all of whose marks were ranged by its ranges. */
static bool writes_into_ranged(const write_set *w, uint64_t lo, uint64_t hi, bool read)
{
    if (!w->all)
        return read ? writes_into_read(w, lo, hi) : writes_into(w, lo, hi);
    if (w->overflow || w->unranged || !w->all_marks || w->all_marks != w->ranged_marks)
        return true;
    for (uint32_t i = 0; i < w->rn; i++)
        if (w->rlo[i] < hi && w->rhi[i] > lo)
            return true;
    write_set k = *w;
    k.all = false;
    return writes_into(&k, lo, hi);
}

/** @brief Single admission check for CPU reads while preparing a range. Never settle on the
 * worker. Its append-only mark log is not a write_set until join: conservatively treat any
 * mark as writing anywhere. Use raw sets so even verifying a speculative range cannot read
 * unchecked guest words. The public report and writer queries themselves call this guard. */
static bool writes_into_raw(const write_set *w, uint64_t lo, uint64_t hi);
static bool worker_read_safe(uint64_t guest, uint64_t size)
{
    uint64_t end = guest + (size ? size : 1);
    if (end <= guest || rc_cur->marks.used)
        return rctx_fail("an unbounded guest read or a read after a range write");
    if (nvn_counters_overlap(guest, end - guest))
        return rctx_fail("a guest read before its counter report lands");
    if ((g_recording && writes_into_raw(&g_writes, guest, end)) || nvn_mirror_owed_at(guest, end - guest) ||
        (nvn_mirror_guest(guest, end - guest) && (nvn_mirror_readback_pending() || nvn_mirror_unsent_readback())))
        return rctx_fail("a guest read of bytes the batch or a mirror writes");
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        if (pending[s].on && writes_into_raw(&pending[s].w, guest, end))
            return rctx_fail("a guest read of bytes still in flight");
    return true;
}

bool nvn_vk_unsettled_ranged(uint64_t guest, uint64_t size)
{
    uint64_t lo = guest, hi = guest + (size ? size : 1);
    if (rc_cur)
        return !nvn_worker_read(guest, size);
    if (g_recording && writes_into_ranged(&g_writes, lo, hi, false))
        return true;
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        if (pending[s].on && writes_into_ranged(&pending[s].w, lo, hi, true))
            return true;
    return false;
}

bool nvn_vk_marks_cover_stores(void)
{
    return nvn_mirror_any() && !__atomic_load_n(&g_direct, __ATOMIC_ACQUIRE) && nvn_mirror_written_pages_address();
}

void nvn_vk_mark_store_at(bool marked, const char *file, int line)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        mark_log(MARK_STORE, file, line, 0, marked, 0, 0, NULL, 0, NULL, 0);
        return;
    }
    if (!marked || !nvn_vk_marks_cover_stores()) {
        nvn_vk_mark_write_at(file, line);
        return;
    }
    nvn_xfb_stride_forget_all();
    g_writes.marks = true;
}

void nvn_vk_store_batches(uint64_t *all, uint64_t *marked)
{
    *all = tm.all_store;
    *marked = tm.marked_store;
}

void nvn_vk_mark_reads(uint64_t *waited, uint64_t *skipped)
{
    *waited = __atomic_load_n(&g_mark_waited, __ATOMIC_RELAXED);
    *skipped = __atomic_load_n(&g_mark_skipped, __ATOMIC_RELAXED);
}

void nvn_vk_mark_sites_report(double frames)
{
    for (uint32_t i = 0; i < 16 && mark_sites.file[i]; i++)
        if (mark_sites.n[i])
            rl_log(RL_LOG_INFO, "nvn", "write-anywhere batches per present: %.1f marked at %s:%d", (double)mark_sites.n[i] / frames,
                   mark_sites.file[i], mark_sites.line[i]);
    memset(mark_sites.n, 0, sizeof mark_sites.n);
}

/** @brief The first range of the set (sorted by address, none touching another) that ends at or after lo, or n. */
static uint32_t first_ending_from(const write_set *w, uint64_t lo)
{
    uint32_t a = 0, b = w->n;
    while (a < b) {
        uint32_t m = a + (b - a) / 2;
        if (w->hi[m] < lo)
            a = m + 1;
        else
            b = m;
    }
    return a;
}

/** @brief Adds [lo, hi) to w's ranges, even after a write-anywhere mark that may be narrowed. */
static void ws_add(write_set *w, uint64_t lo, uint64_t hi)
{
    if (w->overflow)
        return;
    /* The ranges stay sorted and apart, so a range that touches the new one is next to its place: they merge. */
    uint32_t i = first_ending_from(w, lo), j = i;
    while (j < w->n && w->lo[j] <= hi) {
        lo = lo < w->lo[j] ? lo : w->lo[j];
        hi = hi > w->hi[j] ? hi : w->hi[j];
        j++;
    }
    if (j == i) {
        if (w->n == w->cap) {
            uint32_t cap = w->cap ? 2 * w->cap : WRITE_RANGES;
            uint64_t *l = realloc(w->lo, sizeof *l * cap);
            if (l)
                w->lo = l;
            uint64_t *h = l ? realloc(w->hi, sizeof *h * cap) : NULL;
            if (h)
                w->hi = h;
            if (!l || !h) {
                w->all = w->overflow = true;
                return;
            }
            w->cap = cap;
        }
        memmove(w->lo + i + 1, w->lo + i, sizeof *w->lo * (w->n - i));
        memmove(w->hi + i + 1, w->hi + i, sizeof *w->hi * (w->n - i));
        w->n++;
    } else if (j - i > 1) {
        memmove(w->lo + i + 1, w->lo + j, sizeof *w->lo * (w->n - j));
        memmove(w->hi + i + 1, w->hi + j, sizeof *w->hi * (w->n - j));
        w->n -= j - i - 1;
    }
    w->lo[i] = lo;
    w->hi[i] = hi;
}

void nvn_track_write_range(uint64_t guest, uint64_t size)
{
    nvn_wwatch_note(guest, size, "a GPU batch (storage buffer, uniform update or copy)");
    if (!size || g_writes.overflow)
        return;
    ws_add(&g_writes, guest, guest + size);
    if (!marking_uniform)
        ws_add(&g_other, guest, guest + size);
}

/** Reserve every landing here, including quiet and fault-driven copies. The
 * signal handler itself must not take locks or re-order earlier writes. */
static void note_readback(uint64_t guest, uint64_t size)
{
    nvn_notify_write(guest, size, NVN_WRITE_READBACK, NULL);
}

void nvn_vk_mark_write_range(uint64_t guest, uint64_t size)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        /* Log before notification: even a binding invalidates a baked XFB stride. */
        mark_log(MARK_RANGE, NULL, 0, NVN_WRITE_BOUND, false, guest, size, NULL, 0, NULL, 0);
        return;
    }
    nvn_notify_write(guest, size, NVN_WRITE_BOUND, NULL);
}

void nvn_vk_mark_uniform_update(uint64_t guest, uint64_t size, const void *data)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        mark_log(MARK_UNIFORM, NULL, 0, 0, false, guest, size, data, (size_t)size, NULL, 0);
        return;
    }
    marking_uniform = true;
    nvn_notify_write(guest, size, NVN_WRITE_DEVICE, NULL);
    marking_uniform = false;
    if (!g_ub.bytes && !(g_ub.bytes = malloc(UB_ARENA)))
        g_ub.full = true;
    if (g_ub.full || g_ub.n == UB_UPDATES || size > UB_ARENA - g_ub.used) {
        g_ub.full = true;
        return;
    }
    memcpy(g_ub.bytes + g_ub.used, data, (size_t)size);
    g_ub.at[g_ub.n] = guest;
    g_ub.size[g_ub.n] = size;
    g_ub.off[g_ub.n++] = g_ub.used;
    g_ub.used += (uint32_t)size;
}

/* Build ranged write sets in reusable private storage, not by running the
 * public mark callbacks after counters become visible. Those callbacks may
 * realloc, initialize a watch, or turn an allocation failure into write-all.
 * A write-all can require an immediate serial split; a uniform update needs
 * its ordered overlay. Neither is part of this worker's admitted language. */
typedef struct {
    write_set writes, other;
    bool staged;
    char key[sizeof mark_key];
} mark_plan;

static bool prepare_set(write_set *dst, const write_set *src)
{
    uint32_t cap = dst->cap;
    uint64_t *lo = dst->lo, *hi = dst->hi;
    if (cap < src->n) {
        cap = src->cap;
        lo = malloc(sizeof *lo * cap);
        hi = malloc(sizeof *hi * cap);
        if (!lo || !hi) {
            free(lo);
            free(hi);
            return false;
        }
        free(dst->lo);
        free(dst->hi);
    }
    *dst = *src;
    dst->lo = lo;
    dst->hi = hi;
    dst->cap = cap;
    if (src->n) {
        memcpy(lo, src->lo, sizeof *lo * src->n);
        memcpy(hi, src->hi, sizeof *hi * src->n);
    }
    return true;
}

static bool marks_prepare(mark_plan *p, const nvn_rctx *c)
{
    p->staged = false;
    memcpy(p->key, mark_key, sizeof p->key);
    for (size_t off = 0; off < c->marks.used;) {
        mark_rec m;
        if (sizeof m > c->marks.used - off)
            return false;
        memcpy(&m, c->marks.buf + off, sizeof m);
        off += sizeof m;
        if (m.kind == MARK_PROGRAM) {
            if (sizeof p->key > c->marks.used - off)
                return false;
            memcpy(p->key, c->marks.buf + off, sizeof p->key);
            off += sizeof p->key;
            continue;
        }
        /* A set swap must have exactly the effects of nvn_notify_write. A definite
         * fill also masks older reports; leave that case to the owner. No report
         * can be enqueued between preparation and publication on this thread. */
        if (m.kind != MARK_RANGE || m.size > UINT64_MAX - m.guest || nvn_wwatch_active() ||
            nvn_xfb_strides_active() ||
            (m.n != NVN_WRITE_BOUND && (m.n != NVN_WRITE_DEVICE || nvn_counters_have_reports())))
            return false;
        if (!m.size || g_writes.all)
            continue;
        if (!p->staged) {
            if (!prepare_set(&p->writes, &g_writes) || !prepare_set(&p->other, &g_other))
                return false;
            p->staged = true;
        }
        ws_add(&p->writes, m.guest, m.guest + m.size);
        ws_add(&p->other, m.guest, m.guest + m.size);
        if (p->writes.overflow || p->other.overflow)
            return false;
    }
    return true;
}

static void marks_publish(mark_plan *p)
{
    memcpy(mark_key, p->key, sizeof mark_key);
    if (p->staged) {
        write_set old = g_writes;
        g_writes = p->writes;
        p->writes = old;
        old = g_other;
        g_other = p->other;
        p->other = old;
    }
}

void nvn_vk_rctx_join_marks(const nvn_rctx *c)
{
    /* the range's marks, in order, through the functions it called (on the replay thread: they land) */
    const uint8_t *at = c->marks.buf, *end = at + c->marks.used;
    while (at < end) {
        mark_rec m;
        memcpy(&m, at, sizeof m);
        at += sizeof m;
        switch (m.kind) {
        case MARK_PROGRAM:
            memcpy(mark_key, at, sizeof mark_key);
            at += sizeof mark_key;
            break;
        case MARK_AT:
            nvn_vk_mark_write_at(m.file, (int)m.line);
            break;
        case MARK_RANGED: {
            size_t bytes = m.n == UINT32_MAX ? 0 : (size_t)m.n * 8;
            uint64_t *lo = bytes ? malloc(bytes) : NULL, *hi = bytes ? malloc(bytes) : NULL;
            if (bytes && (!lo || !hi)) {
                /* as a ranged mark the set cannot hold: the batch's write-anywhere mark stays unranged */
                free(lo);
                free(hi);
                nvn_vk_mark_write_ranged(NULL, NULL, UINT32_MAX);
            } else {
                if (bytes) {
                    memcpy(lo, at, bytes);
                    memcpy(hi, at + bytes, bytes);
                }
                nvn_vk_mark_write_ranged(lo, hi, m.n);
                free(lo);
                free(hi);
            }
            at += 2 * bytes;
            break;
        }
        case MARK_STORE:
            nvn_vk_mark_store_at(m.marked != 0, m.file, (int)m.line);
            break;
        case MARK_RANGE:
            nvn_notify_write(m.guest, m.size, (nvn_write_kind)m.n, NULL);
            break;
        case MARK_UNIFORM:
            nvn_vk_mark_uniform_update(m.guest, m.size, at);
            g.uniform_pending = true;
            at += m.size;
            break;
        default:
            return;
        }
    }
}

/** @brief Whether the set's ranges hold any byte of [lo, hi): a binary search over the sorted ranges. */
static bool ranges_into(const write_set *w, uint64_t lo, uint64_t hi)
{
    uint32_t i = first_ending_from(w, lo);
    while (i < w->n && w->hi[i] == lo)
        i++;
    return i < w->n && w->lo[i] < hi;
}

/** @brief Whether the set may write any byte of [lo, hi): anything, a mirror page while marks, or its ranges. */
/** @brief writes_into, taking a set with ranges still to verify (write_set.nv) as writing anywhere. */
static bool writes_into_raw(const write_set *w, uint64_t lo, uint64_t hi)
{
    if (w->all || w->nv)
        return true;
    return ranges_into(w, lo, hi) || (w->marks && nvn_mirror_guest(lo, hi - lo));
}

/** @brief The guest bytes a verified range compares (a test points it at its own bytes). */
static const uint8_t *verify_bytes(uint64_t addr) { return rl_mem_base() + addr; }
static const uint8_t *(*verify_mem)(uint64_t addr) = verify_bytes;

static bool ws_verified_d(const write_set *w, uint32_t depth);
static bool ws_verified(const write_set *w) { return ws_verified_d(w, 0); }

/**
 * @brief Whether o may write [lo, hi), taking a set with ranges to verify by its ranges once they verify (to depth
 * VERIFY_DEPTH), else as writing anywhere.
 */
#define VERIFY_DEPTH 4u
static bool writes_into_v(const write_set *o, uint64_t lo, uint64_t hi, uint32_t depth)
{
    if (o->all || (o->nv && (depth >= VERIFY_DEPTH || !ws_verified_d(o, depth + 1))))
        return true;
    return ranges_into(o, lo, hi) || (o->marks && nvn_mirror_guest(lo, hi - lo));
}

/** @brief The bytes write_set_check's verified words read: words at guest 0x9000. */
static const uint8_t *test_words;
static const uint8_t *test_word_bytes(uint64_t addr) { return test_words + (addr - 0x9000); }

static bool writes_into(const write_set *w, uint64_t lo, uint64_t hi)
{
    if (w->all || (w->nv && !ws_verified(w)))
        return true;
    return ranges_into(w, lo, hi) || (w->marks && nvn_mirror_guest(lo, hi - lo));
}

/**
 * @brief Whether the ranges of w that came from c[1] words still to verify are its whole writes: no batch in flight or
 * being recorded besides w may write the words, the CPU wrote none of them since they were read, and they hold the
 * bytes the ranges came from. The dispatch read the words, bound in place, after every batch before it, so it read
 * these bytes and wrote only its ranges.
 */
static bool ws_verified_d(const write_set *w, uint32_t depth)
{
    /* Dirty-page verification harvests watches and memoizes the answer in a
     * pending batch. A worker treats this dependency as unverified. */
    if (rc_cur)
        return false;
    if (w->vok) {
        for (uint32_t i = 0; i < w->nv; i++)
            if (verify_mem == verify_bytes && nvn_watch_cpu_after(w->v[i].addr, w->v[i].size, w->v[i].stamp))
                return false;
        return true;
    }
    for (uint32_t i = 0; i < w->nv; i++) {
        uint64_t lo = w->v[i].addr, hi = lo + w->v[i].size;
        if (g_recording && &g_writes != w && writes_into_v(&g_writes, lo, hi, depth))
            return false;
        for (uint32_t s = 0; s < NVN_SLOTS; s++)
            if (pending[s].on && &pending[s].w != w && writes_into_v(&pending[s].w, lo, hi, depth))
                return false;
        if (verify_mem == verify_bytes && nvn_watch_cpu_after(lo, w->v[i].size, w->v[i].stamp))
            return false;
        if (memcmp(verify_mem(lo), w->v[i].b, w->v[i].size))
            return false;
    }
    /* a batch in flight is verified for good: every batch before it is older than any that may still be submitted */
    if (w != &g_writes)
        ((write_set *)(uintptr_t)w)->vok = true;
    return true;
}

/** All chained inputs come from mirrors. The landing thread can have delivered
 * every input before the recorder retires the corresponding slots. Check their
 * bytes then too, but never trust a partial readback or an outstanding chain. */
static bool chained_inputs_landed(void)
{
    if (nvn_mirror_readback_pending() || nvn_mirror_settled_gen() < nvn_mirror_recorded_gen())
        return false;
    for (uint32_t i = 0; i < g_writes.nv; i++) {
        uint64_t lo = g_writes.v[i].addr, size = g_writes.v[i].size;
        for (uint32_t s = 0; s < NVN_SLOTS; s++)
            if (pending[s].on && writes_into_v(&pending[s].w, lo, lo + size, 0) &&
                (!pending[s].lands || pending[s].gen > nvn_mirror_settled_gen()))
                return false;
        nvn_mirror_resolve(lo, size);
        if (nvn_watch_cpu_after(lo, size, g_writes.v[i].stamp) || memcmp(verify_bytes(lo), g_writes.v[i].b, size))
            return false;
    }
    return true;
}

/** @brief The newest batch in flight, besides the one holding w, that may write a word w verifies; 0 for none. */
static uint64_t ws_holder(const write_set *w)
{
    uint64_t seq = 0;
    for (uint32_t i = 0; i < w->nv; i++)
        for (uint32_t s = 0; s < NVN_SLOTS; s++)
            if (pending[s].on && &pending[s].w != w && pending[s].seq > seq &&
                writes_into_v(&pending[s].w, w->v[i].addr, w->v[i].addr + w->v[i].size, 0))
                seq = pending[s].seq;
    return seq;
}

bool nvn_vk_mark_write_verified(const uint64_t *lo, const uint64_t *hi, uint32_t n, uint64_t word, uint32_t size,
                                const uint8_t *bytes, uint64_t stamp)
{
    if (__builtin_expect(rc_cur != NULL, 0))
        return rctx_fail("a verified write mark");
    if (g_writes.all || g_writes.nv == sizeof g_writes.v / sizeof g_writes.v[0] || !size ||
        size > sizeof g_writes.v[0].b ||
        (g_writes.nv ? ranges_into(&g_writes, word, word + size) || (g_writes.marks && nvn_mirror_guest(word, size))
                     : writes_into_raw(&g_writes, word, word + size)))
        return false;
    for (uint32_t i = 0; i < n; i++)
        if (lo[i] < word + size && hi[i] > word)
            return false;
    uint32_t k = g_writes.nv;
    /* The predicted range is conditional until verification; a baked draw stride cannot be repaired then. */
    nvn_xfb_stride_forget_all();
    g_writes.v[k].addr = word;
    g_writes.v[k].size = size;
    g_writes.v[k].stamp = stamp;
    memcpy(g_writes.v[k].b, bytes, size);
    for (uint32_t i = 0; i < n; i++)
        nvn_vk_mark_write_range(lo[i], hi[i] - lo[i]);
    g_writes.nv = k + 1;
    g_writes.vok = false;
    return true;
}

/** @brief The slot whose mirror readback lands now (wait_slot), for RELIFT_NVN_WR_PROOF; -1 when none. */
static int wr_proof_slot = -1;

bool nvn_vk_wr_proof_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_WR_PROOF", &on, &is_ab);
}

uint64_t nvn_vk_wr_proof_seq(void) { return wr_proof_slot < 0 ? 0 : pending[wr_proof_slot].seq; }

bool nvn_vk_wr_predicted(uint64_t lo, uint64_t hi, bool *anywhere)
{
    *anywhere = false;
    if (wr_proof_slot < 0)
        return false;
    uint64_t seq = pending[wr_proof_slot].seq;
    bool in = false;
    for (uint32_t o = 0; o < NVN_SLOTS; o++) {
        const write_set *w = &pending[o].w;
        if (!pending[o].seq || pending[o].seq > seq)
            continue;
        *anywhere = *anywhere || w->all || w->overflow;
        in = in || ranges_into(w, lo, hi) || (w->marks && nvn_mirror_guest(lo, hi - lo));
    }
    return in;
}

static bool wait_slot(uint32_t s);
static void land_fire(void);
static void finished_raise(void);
static void dev_waited(int64_t ns);
static bool flush_once(replay *r);
static bool wait_through(uint64_t seq);
static bool writes_into_read(const write_set *w, uint64_t lo, uint64_t hi);

/** @brief Makes slot s the one recorded into: its command buffer, fence, arena and the modules' per-batch state. */
static void use_slot(uint32_t s)
{
    if (s == g.slot)
        return;
    g.arenas[g.slot] = g.arena;
    g.arena_used_of[g.slot] = g.arena_used;
    g.slot = s;
    g.cb = g.cbs[s];
    g.fence = g.fences[s];
    g.arena = g.arenas[s];
    g.arena_used = g.arena_used_of[s];
    nvn_draw_slot(s);
    nvn_untile_slot(s);
    nvn_astc_gpu_slot(s);
    nvn_texset_slot(s);
    nvn_dlss_slot(s);
    nvn_motion_slot(s);
    nvn_counters_slot(s);
}

/**
 * @brief Each slot's last finished batch number, written by the GPU at the end of the batch after all its work
 * (done_mark). The CPU learns that a batch finished by reading it: on kgsl every driver query (vkGetFenceStatus,
 * vkGetSemaphoreCounterValue) blocks until the GPU gets there, so it cannot be asked without waiting. The word only
 * picks the next slot; reusing one still waits for its fence (wait_slot), which stays the authority. It may read done
 * before the batch's other writes are visible to the host (only a host wait makes them so), so nothing may read a
 * batch's results on the word's say: wait for the fence first.
 */
static staging done_buf;

/** @brief Records the write of batch number seq into slot s's word of done_buf, after all the batch's work. */
static void done_mark(uint32_t s, uint64_t seq)
{
    if (!done_buf.buf) {
        if (!nvn_vk_readback_new(&done_buf, 4 * NVN_SLOTS))
            return;
        memset(done_buf.map, 0, 4 * NVN_SLOTS);
    }
    VkMemoryBarrier all = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &all, 0, NULL, 0,
                             NULL);
    VK(vkCmdFillBuffer)(g.cb, done_buf.buf, 4 * s, 4, (uint32_t)seq);
    VkMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}

/** @brief Whether slot s's batch is known finished without waiting (the GPU wrote its number); false when unsure. */
static bool slot_done(uint32_t s)
{
    if (!pending[s].on)
        return true;
    if (!done_buf.map || rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
        return false;
    uint32_t v = __atomic_load_n((const uint32_t *)(const void *)done_buf.map + s, __ATOMIC_ACQUIRE);
    rl_vkdev_read_end();
    return (int32_t)(v - (uint32_t)pending[s].seq) >= 0;
}

/** @brief Makes slot s's command buffer, fence, upload arena and per-module state; false when the device refused. */
static bool make_slot(uint32_t s)
{
    if (!g.arenas[s].buf && !nvn_vk_staging_new_gpu(&g.arenas[s], 64ull << 20))
        return false;
    return nvn_draw_slot_ready(s);
}

/**
 * @brief The slot after s to record into: the next one in use when its batch finished, else a new slot (up to
 * NVN_SLOTS), else the next one, which the caller waits for. RELIFT_NVN_SLOTS caps the slots for A/B runs.
 */
static uint32_t next_slot(uint32_t s, bool deferred)
{
    static uint32_t cap;
    if (!cap) {
        const char *e = getenv("RELIFT_NVN_SLOTS");
        cap = e && atoi(e) >= 2 && (uint32_t)atoi(e) <= NVN_SLOTS ? (uint32_t)atoi(e) : NVN_SLOTS;
    }
    uint32_t next = (s + 1) % g.slots_made;
    /* A speculative input still belongs to its landing. Recycling that slot
     * immediately would synchronously settle the prediction at batch end.
     * Prefer a free slot, or grow under the same cap as a busy GPU. */
    bool keep = deferred && pending[next].on && pending[next].lands;
    if (keep)
        for (uint32_t i = 0; i < g.slots_made; i++)
            if (!pending[i].on)
                return i;
    if (next == s || ((keep || !slot_done(next)) && g.slots_made < cap)) {
        if (g.slots_made < cap && make_slot(g.slots_made)) {
            next = g.slots_made++;
            if (g.slots_made > g.slots_peak) {
                g.slots_peak = g.slots_made;
                rl_log(RL_LOG_INFO, "nvn", "batch slots grow to %u: the host device is %u batches behind", g.slots_made,
                       g.slots_made - 1);
            }
        }
    }
    return next;
}

/** @brief A timeline semaphore value the next submit waits for (nvn_vk_hold_next_submit), or none. */
static struct {
    VkSemaphore sem;
    uint64_t value;
} hold;

void nvn_vk_hold_next_submit(VkSemaphore sem, uint64_t value)
{
    hold.sem = sem;
    hold.value = value;
}

/** @brief Submits still to fail with a lost device, set by nvn_vk_test_fail_submit (tests only). */
static uint32_t g_fail_submits;

void nvn_vk_test_fail_submit(uint32_t n) { g_fail_submits = n; }

#ifdef RL_CHECKS
bool nvn_vk_test_handed(uint64_t value)
{
    return submit_handed_to(value);
}

bool nvn_vk_test_probe_done(void) { return !__atomic_load_n(&tl_probing, __ATOMIC_ACQUIRE); }
#endif

uint64_t nvn_vk_test_submit_batch(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok || !g.timeline_ok)
        return 0;
    nvn_lock();
    replay r = { 0 };
    uint64_t seq = 0;
    if (nvn_vk_settle() && nvn_vk_begin(&r)) {
        nvn_vk_barrier(g.cb);
        if (nvn_vk_submit(&r))
            seq = nvn_vk_submitted();
    }
    nvn_unlock();
    return seq;
}

static void spec_clear(void);

void nvn_vk_test_clear_lost(void)
{
    g_fail_submits = 0;
    g_lost[0] = 0;
    spec_clear();
}

static bool spec_check(void);

/**
 * @brief Set around a submit within a command set (the early hand-off after chunk_ns of recording, the end of a batch
 * that may write anywhere): it carries no mirror
 * readback and waits for none. The readback goes with the next submit that is not one, or with the flush a read of
 * guest memory makes first (g_readback_deferred), so no read and no completion the game sees comes before it lands.
 */
static bool g_chunk_submit;
/** @brief A batch went without the mirror readback it could have carried (g_chunk_submit) and none went since. */
static bool g_readback_deferred;

/** @brief Ends the command buffer and submits it with the slot's fence; false (logged) when the device refuses. */
static bool submit_recorded(replay *r)
{
    (void)r;
    if (!spec_check())
        return false;
    nvn_vk_end_rendering();
    cs_close();
    ubo_pay();
    nvn_label_close();
    cs_recording_cb = cs_clean_cb = NULL;
    g_recording = false;
    xfb_begin.stride = 0;
    nvn_counters_close(g.cb);
    nvn_gpuprof_note("batch end");
    nvn_gpuprof_mark_kinds();
    if (gpu_ts.pool)
        VK(vkCmdWriteTimestamp)(g.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, gpu_ts.pool, 2 * g.slot + 1);
    bool chunk = g_chunk_submit && nvn_mirror_any();
    if (chunk)
        g_readback_deferred = true;
    /* No readback for a prediction. If the input is still in flight, let that
     * landing check its own bytes, without waiting for its fence here. A hit has
     * already requested a bitmap; a miss that cannot be verified needs one too. */
    bool deferred = false;
    if (g_writes.nv && !ws_verified(&g_writes)) {
        if (!nvn_mirror_spans_pending() && landing_slot() >= 0)
            deferred = nvn_mirror_defer_inputs(g_writes.v, g_writes.nv, nvn_vk_submitted() + 1);
        if (!deferred && !chained_inputs_landed())
            nvn_mirror_written_marked();
    }
    bool copies = !chunk && !deferred && nvn_mirror_readback_pending();
    bool appended = copies && landing_slot() >= 0 && nvn_mirror_append_readback(g.cb);
    if (copies && !appended && nvn_vk_land_outstanding())
        nvn_vk_land_note(NVN_LANDRULE_BATCH_END);
    const char *end_site = nvn_wait_site;
    nvn_wait_site = "batch end: the readback in flight lands first";
    if (copies && !appended && !nvn_vk_land_mirrors())
        rl_log(RL_LOG_ERROR, "nvn", "the host device failed the batch whose mirror readback was in flight");
    nvn_wait_site = end_site;
    /* Never attach a redirect discovered concurrently by the landing thread to
     * the very batch whose bitmap it needs. The chain consumes it after submit. */
    bool readback = nvn_mirror_unsent_readback() ||
                    (!chunk && !deferred && landing_slot() < 0 && nvn_mirror_record_readback(g.cb));
    if (!chunk)
        g_readback_deferred = false;
    bool lands = readback && nvn_mirror_lands();
    /* Mirror readback covers earlier writes, not another writer after Begin. */
    if (readback && nvn_mirror_batch_writes(note_readback))
        g_writes.marks = true;
    done_mark(g.slot, __atomic_load_n(&g_submitted, __ATOMIC_ACQUIRE) + 1);
    if (NVN_ATTR_ON())
        nvn_attr_mark("submit: close the batch");
    VkResult vr = VK(vkEndCommandBuffer)(g.cb);
    if (vr != VK_SUCCESS) {
        rl_log(RL_LOG_ERROR, "nvn", "vkEndCommandBuffer failed (%d)", (int)vr);
        nvn_gpuprof_abandon(g.slot);
        nvn_counters_abandon();
        if (readback)
            nvn_mirror_readback_sent(NULL);
        return false;
    }
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g.cb };
    uint64_t signal = g.timeline_value + 1;
    VkTimelineSemaphoreSubmitInfo tsi = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    bool host = g.timeline_ok && !tl_gpu();
    if (g.timeline_ok && !host) {
        si.pNext = &tsi;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &g.timeline;
        tsi.signalSemaphoreValueCount = 1;
        tsi.pSignalSemaphoreValues = &signal;
    }
    VkPipelineStageFlags hold_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSemaphore hold_sem = hold.sem;
    if (hold_sem && g.timeline_ok) {
        si.pNext = &tsi;
        tsi.waitSemaphoreValueCount = 1;
        tsi.pWaitSemaphoreValues = &hold.value;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &hold_sem;
        si.pWaitDstStageMask = &hold_stage;
    }
    hold.sem = 0;
    int64_t t0 = now_ns();
    nvn_gpuprof_queued(g.slot);
    si.pNext = nvn_gpucount_submit_next(si.pNext);
    bool injected = g_fail_submits && g_fail_submits--;
    if (injected)
        vr = VK_ERROR_DEVICE_LOST;
    else if ((vr = VK(vkResetFences)(g.dev, 1, &g.fence)) == VK_SUCCESS)
        vr = submit_threaded() ? submit_queue(g.cb, g.fence, g.timeline_ok && !host ? signal : 0, host ? signal : 0, g.slot)
                               : guest_submit(&si);
    if (vr == VK_SUCCESS && sth.on && ((readback && nvn_mirror_unsent_readback()) || nvn_counters_need_submit()))
        vr = submit_result(g.slot);
    if (vr == VK_SUCCESS && host && !submit_threaded())
        tl_retire(g.fence, signal);
    if (!submit_threaded())
        nvn_gpuprof_handed(g.slot);
    if (vr != VK_SUCCESS) {
        rl_log(RL_LOG_ERROR, "nvn", "the host device refused a submit (%d)", (int)vr);
        nvn_gpuprof_abandon(g.slot);
        /* The batch never reached the device: its counter reports and queries will not complete, and nothing later
         * may read them as pending. */
        nvn_counters_abandon();
        if (readback)
            nvn_mirror_readback_sent(NULL);
        if (injected) {
            nvn_vk_lost_note("a test made the submit fail", NULL, NULL, NULL, 0);
            nvn_untile_report_lost();
        } else if (vr == VK_ERROR_DEVICE_LOST) {
            fault_report();
        }
        return false;
    }
    uint32_t s = g.slot;
    pending[s].t1 = now_ns();
    if (g.timeline_ok)
        g.timeline_value = signal;
    pending[s].signal = g.timeline_ok ? signal : 0;
    pending[s].host = host;
    g.timeline_host = host;
    nvn_counters_submitted(g.timeline_ok ? g.timeline_value : 0);
    tm.submit_ns += (uint64_t)(pending[s].t1 - t0);
    pending[s].on = true;
    pending[s].readback = readback;
    if (readback) {
        nvn_mirror_readback_seq(__atomic_load_n(&g_submitted, __ATOMIC_ACQUIRE) + 1);
        nvn_mirror_readback_sent(g.fence);
        pending[s].gen = nvn_mirror_recorded_gen();
    }
    pending[s].lands = lands;
    pending[s].copies = copies;
    /* The slot takes the recorded set; the recording keeps the slot's old arrays for the next batch. */
    write_set spare = pending[s].w;
    pending[s].w = g_writes;
    tm.all_store += g_writes.all && !g_writes.overflow;
    tm.marked_store += g_writes.marks && !g_writes.all;
    tm.all_ranges += g_writes.overflow;
    rl_gpumem_count(RL_GPUMEM_FALLBACK_ALL_STORE, g_writes.all && !g_writes.overflow);
    rl_gpumem_count(RL_GPUMEM_FALLBACK_OVERFLOW, g_writes.overflow);
    if (!g.unused_while_pending) {
        pending[s].w.all = true;
        pending[s].w.unranged = true;
        tm.all_device++;
        rl_gpumem_count(RL_GPUMEM_FALLBACK_DEVICE, 1);
    }
    g_writes = (write_set){ .cap = spare.cap, .lo = spare.lo, .hi = spare.hi };
    g_writes_gen++;
    g.uniform_pending = false;
    g_other.n = 0;
    g_other.all = g_other.overflow = false;
    g_ub.n = g_ub.used = 0;
    g_ub.full = false;
    pending[s].seq = __atomic_add_fetch(&g_submitted, 1, __ATOMIC_ACQ_REL);
#ifdef RL_CHECKS
    nvn_diff_submit(pending[s].seq, g_chunk_submit);
#endif
    g_newest_slot = (int)s;
    __atomic_store_n(&seq_signal[pending[s].seq % SEQ_RING], pending[s].signal, __ATOMIC_RELEASE);
    if (tline_on())
        tline_put("S %llu %lld %lld\n", (unsigned long long)pending[s].seq, (long long)g_batch_t0,
                  (long long)pending[s].t1);
    g.arena_used = 0;
    g.flushes++;
    g.memo_gen++;
    nvn_gpuprof_batch_site();
    if (NVN_ATTR_ON())
        nvn_attr_mark("submit: after the queue submit");
    uint32_t next = next_slot(s, deferred);
    if (NVN_ATTR_ON())
        nvn_attr_mark("submit: pick the next slot");
    const char *site = nvn_wait_site;
    nvn_wait_site = "the next batch slot";
    bool ok = wait_slot(next);
    if (NVN_ATTR_ON())
        nvn_attr_mark("submit: slot wait (cpu)");
    nvn_wait_site = site;
    use_slot(next);
    if (NVN_ATTR_ON())
        nvn_attr_mark("submit: use the slot");
    return ok;
}

/** @brief RELIFT_NVN_BATCH_LOG=1: a log line per batch with its submit time and device times (see wait_slot). */
static bool batch_log_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_BATCH_LOG");
        on = e && *e == '1';
    }
    return on;
}

/** @brief Device timestamp ticks to the host's monotonic ns, through a calibrated pair renewed at each present. */
static int64_t tline_host(uint64_t ticks)
{
    return (int64_t)tline.cal_ns + (int64_t)(((double)ticks - (double)tline.cal_gpu) * gpu_ts.period_ns);
}

/** @brief Time this thread spent blocked in fence waits (wait_slot), for the replay figures. */
static __thread uint64_t thr_wait_ns;

double nvn_vk_replay_per_1000(uint64_t replay_ns, uint64_t wait_ns, uint64_t cmds)
{
    if (!cmds)
        return 0.0;
    uint64_t work = wait_ns < replay_ns ? replay_ns - wait_ns : 0;
    return (double)work / 1e6 * 1000.0 / (double)cmds;
}

/**
 * @brief A game thread replaying (inside a pump of nvn_vk_run,
 * nvn_vk_pump or nvn_vk_queue_sync) lets go of the NVN lock while it waits for a batch's fence. Meanwhile another
 * game thread's nvn_vk_run or nvn_vk_pump takes the lock and only queues its run for the waiter to replay (lp_take):
 * it touches nothing the waiting command holds (an image, a texture slot, the recording, the pending slots), and
 * every other taker waits until the waiter has the lock again (lp_wait_off). Exact: the waiter's command goes on with
 * the state it had, and a queued run replays after it, in submit order, as when its thread waited for the lock.
 * Measured in a house scene on the RTX 3090 (lk1, 140 pairs): frame -0.92 ms, 95% [-1.43, -0.46]. On by default;
 * RELIFT_NVN_LOCK_POLL=0 only for the A/B (nvn_flag reads it).
 */
static int lock_poll_cache = -1;
static int8_t lock_poll_ab = -1;

static bool lock_poll_on(void)
{
    if (__builtin_expect(lock_poll_cache < 0, 0)) {
        const char *v = getenv("RELIFT_NVN_LOCK_POLL");
        lock_poll_cache = v && !strcmp(v, "0") ? 0 : 1;
    }
    return nvn_flag("RELIFT_NVN_LOCK_POLL", &lock_poll_cache, &lock_poll_ab) > 0;
}

/** @brief The lock let go by a fence wait (on), whose replay context queued runs take, and what they asked for. */
static struct {
    bool on, repump, submit;
    rl_ctx *c;
    const uint8_t *mem;
    pthread_cond_t cv;
    uint64_t drops, drop_ns, deferred;
} lp = { .cv = PTHREAD_COND_INITIALIZER };

/** @brief This thread's pump (pump_all): its replay context, and how deep. */
static __thread struct {
    rl_ctx *c;
    const uint8_t *mem;
    uint32_t depth;
} t_pump;

/** @brief Tests: called on the waiting thread with the lock let go, before the fence wait. */
void (*nvn_vk_lock_poll_hook)(void);

static bool lock_held_here(void);

/** @brief The cache of RELIFT_NVN_BOUND (read once; tests set it). */
static int bound_flag = -1;

bool nvn_vk_bound_on(void)
{
    if (bound_flag < 0) {
        const char *e = getenv("RELIFT_NVN_BOUND");
        bound_flag = e && *e == '1';
    }
    return bound_flag > 0;
}

_Thread_local bool nvn_bound_guest_sync;

/**
 * @brief RELIFT_NVN_BOUND_KEEP=<text>[,<text>...]: with RELIFT_NVN_BOUND, the read and writer waits whose site names
 * one of the texts still wait (a measurement, to find which skipped wait the picture needs).
 */
bool nvn_vk_bound_keeps(const char *site);
static bool bound_keeps(const char *site) { return nvn_vk_bound_keeps(site); }
bool nvn_vk_bound_keeps(const char *site)
{
    const char *k = getenv("RELIFT_NVN_BOUND_KEEP");
    if (!k || !*k || !site)
        return false;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", k);
    char *sv = NULL;
    for (char *t = strtok_r(buf, ",", &sv); t; t = strtok_r(NULL, ",", &sv))
        if (*t && strstr(site, t))
            return true;
    return false;
}

#define BOUND_SITES 64

/**
 * @brief RELIFT_NVN_BOUND's counts by site since the last log line: device waits made (and their time) and waits
 * skipped; guest marks a sync the guest asked for, worker a wait made on the render thread, not a game thread.
 */
static struct {
    pthread_mutex_t mu;
    const char *site[BOUND_SITES];
    bool guest[BOUND_SITES], worker[BOUND_SITES];
    uint64_t waits[BOUND_SITES], skipped[BOUND_SITES], ns[BOUND_SITES];
    uint32_t n;
    uint64_t total_skipped, presents_at;
    int64_t t_last;
} bnd = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void bound_note(const char *site, uint64_t waits, uint64_t skipped, int64_t ns)
{
    if (!nvn_vk_bound_on())
        return;
    site = site ? site : "(no site)";
    bool guest = nvn_bound_guest_sync, worker = nvn_async_on_worker();
    pthread_mutex_lock(&bnd.mu);
    uint32_t i = 0;
    while (i < bnd.n && (strcmp(bnd.site[i], site) || bnd.guest[i] != guest || bnd.worker[i] != worker))
        i++;
    if (i == bnd.n) {
        if (bnd.n == BOUND_SITES) {
            i = BOUND_SITES - 1;
            bnd.site[i] = "(more sites)";
        } else {
            bnd.n++;
            bnd.site[i] = site;
            bnd.guest[i] = guest;
            bnd.worker[i] = worker;
        }
    }
    bnd.waits[i] += waits;
    bnd.skipped[i] += skipped;
    bnd.ns[i] += (uint64_t)(ns > 0 ? ns : 0);
    bnd.total_skipped += skipped;
    pthread_mutex_unlock(&bnd.mu);
}

void nvn_vk_bound_skip(const char *site) { bound_note(site, 0, 1, 0); }

uint64_t nvn_vk_bound_skipped(void)
{
    pthread_mutex_lock(&bnd.mu);
    uint64_t n = bnd.total_skipped;
    pthread_mutex_unlock(&bnd.mu);
    return n;
}

/**
 * @brief With RELIFT_NVN_BOUND, every 5 s at a present: the waits per present by site since the last line, the
 * game threads' in-frame waits apart from the guest's own syncs and from the render thread's.
 */
static void bound_tick(void)
{
    if (!nvn_vk_bound_on())
        return;
    int64_t t = now_ns();
    pthread_mutex_lock(&bnd.mu);
    if (!bnd.t_last) {
        bnd.t_last = t;
        bnd.presents_at = g.presents;
    }
    if (t - bnd.t_last < 5000000000ll || g.presents <= bnd.presents_at) {
        pthread_mutex_unlock(&bnd.mu);
        return;
    }
    double frames = (double)(g.presents - bnd.presents_at);
    uint64_t game = 0, guest = 0, worker = 0, skipped = 0;
    double game_ns = 0;
    for (uint32_t i = 0; i < bnd.n; i++) {
        skipped += bnd.skipped[i];
        if (bnd.guest[i])
            guest += bnd.waits[i];
        else if (bnd.worker[i])
            worker += bnd.waits[i];
        else {
            game += bnd.waits[i];
            game_ns += (double)bnd.ns[i];
        }
    }
    rl_log(RL_LOG_INFO, "nvn",
           "bound: waits per present by site (%.0f presents): game threads in frame %.2f (%.2f ms), guest's own syncs "
           "%.2f, render thread %.2f, skipped %.2f",
           frames, (double)game / frames, game_ns / 1e6 / frames, (double)guest / frames, (double)worker / frames,
           (double)skipped / frames);
    for (uint32_t i = 0; i < bnd.n; i++) {
        if (bnd.waits[i] || bnd.skipped[i])
            rl_log(RL_LOG_INFO, "nvn", "bound:   %s%s%s: %.2f waited (%.2f ms), %.2f skipped", bnd.site[i],
                   bnd.guest[i] ? " [guest sync]" : "", bnd.worker[i] ? " [render thread]" : "",
                   (double)bnd.waits[i] / frames, (double)bnd.ns[i] / 1e6 / frames, (double)bnd.skipped[i] / frames);
        bnd.waits[i] = bnd.skipped[i] = bnd.ns[i] = 0;
    }
    bnd.t_last = t;
    bnd.presents_at = g.presents;
    pthread_mutex_unlock(&bnd.mu);
}

/** @brief Waits for slot s's batch and frees what it held; true when there was none. */
static bool wait_slot(uint32_t s)
{
    if (!pending[s].on)
        return true;
    pending[s].on = false;
    nvn_core_leave();
    bool drop = t_pump.depth && lock_held_here() && !nvn_async_on_worker() && lock_poll_on();
    if (drop) {
        cs_guest_handoff();
        lp.on = true;
        lp.c = t_pump.c;
        lp.mem = t_pump.mem;
        pthread_mutex_unlock(&g.lock);
        if (nvn_vk_lock_poll_hook)
            nvn_vk_lock_poll_hook();
    }
    /* Timed around the wait itself: on kgsl even vkGetFenceStatus blocks until the fence signals. */
    int64_t w0 = now_ns();
    VkResult vr = submit_result(s);
    if (vr == VK_SUCCESS) {
        vr = rl_vkdev_result(VK(vkWaitForFences)(g.dev, 1, &g.fences[s], VK_TRUE, UINT64_MAX));
        if (pending[s].host)
            tl_retired(pending[s].signal);
    }
    int64_t w1 = now_ns();
    if (drop) {
        pthread_mutex_lock(&g.lock);
        lp.on = false;
        lp.drops++;
        lp.drop_ns += (uint64_t)(w1 - w0);
        pthread_cond_broadcast(&lp.cv);
    } else {
        dev_waited(w1 - w0);
    }
    thr_wait_ns += (uint64_t)(w1 - w0);
    if (tline_on())
        tline_put("W %llu %lld %lld %ld %s\n", (unsigned long long)pending[s].seq, (long long)w0, (long long)w1,
                  tline_tid(), nvn_wait_site ? nvn_wait_site : "-");
    if (w1 - w0 > 50000)
        nvn_gpuprof_waited(w0, w1);
    bound_note(nvn_wait_site, 1, 0, w1 - w0);
    fence_wait_total += (uint64_t)(w1 - w0);
    nvn_counters_settle(s);
    tm.wait_ns += (uint64_t)(now_ns() - pending[s].t1);
    tm.flushes++;
    bool ok = vr == VK_SUCCESS;
    uint64_t ts[2];
    if (ok && gpu_ts.pool &&
        VK(vkGetQueryPoolResults)(g.dev, gpu_ts.pool, 2 * s, 2, sizeof ts, ts, sizeof ts[0], VK_QUERY_RESULT_64_BIT) ==
            VK_SUCCESS)
    {
        tm.gpu_ns += (uint64_t)((double)(ts[1] - ts[0]) * gpu_ts.period_ns);
        int64_t off, spread;
        if (tline_on() && tline.cal)
            tline_put("G %llu %lld %lld\n", (unsigned long long)pending[s].seq, (long long)tline_host(ts[0]),
                      (long long)tline_host(ts[1]));
        else if (tline_on() && nvn_gpuprof_host_offset(&off, &spread))
            /* placed by the GPU profile's batch bounds: a fourth field gives the placement's spread in ns */
            tline_put("G %llu %lld %lld %lld\n", (unsigned long long)pending[s].seq,
                      (long long)((double)ts[0] * gpu_ts.period_ns) + off,
                      (long long)((double)ts[1] * gpu_ts.period_ns) + off, (long long)spread);
    }
    if (ok && gpu_ts.pool && batch_log_on()) {
        /* One line per batch: when it was handed to the driver (host clock), and when the device ran it (device
         * clock, microseconds; only differences within one present mean anything). */
        rl_log(RL_LOG_INFO, "nvn", "batch %u: submitted at %.3f ms, device %.3f to %.3f ms (%.3f ms long)", s,
               (double)pending[s].t1 / 1e6, (double)ts[0] * gpu_ts.period_ns / 1e6, (double)ts[1] * gpu_ts.period_ns / 1e6,
               (double)(ts[1] - ts[0]) * gpu_ts.period_ns / 1e6);
    }
    bool all_placed = pending[s].w.overflow;
    if (ok && __atomic_load_n(&placed.n, __ATOMIC_ACQUIRE) && pending[s].w.all) {
        pthread_mutex_lock(&placed.lock);
        bool marked = nvn_mirror_marks_take(placed_marked, NULL);
        pthread_mutex_unlock(&placed.lock);
        if (!marked) {
            if (rl_vkdev_lost()) {
                vr = VK_ERROR_DEVICE_LOST;
                ok = false;
            } else {
                all_placed = true;
            }
        }
    }
    if (ok)
        nvn_gpuprof_done(s);
    else
        nvn_gpuprof_abandon(s);
    if (!ok)
        rl_log(RL_LOG_ERROR, "nvn", "the host device failed while running a submit (%d: -4 is a lost device)", (int)vr);
    if (vr == VK_ERROR_DEVICE_LOST)
        fault_report();
    if (ok && __atomic_load_n(&placed.n, __ATOMIC_ACQUIRE)) {
        if (all_placed)
            placed_written(0, UINT64_MAX);
        else
            for (uint32_t i = 0; i < pending[s].w.n; i++)
                placed_written(pending[s].w.lo[i], pending[s].w.hi[i]);
    }
    if (ok && pending[s].readback) {
        wr_proof_slot = (int)s;
        /* this batch's own readback only: with the landing thread it may have landed already, and a later one may be
         * recorded (or in flight) by now, which this batch's completion says nothing about */
        nvn_mirror_apply_readback_gen(pending[s].gen);
        wr_proof_slot = -1;
    }
    else if (pending[s].readback)
        nvn_mirror_drop_readback();
    /* the event signals queued behind this readback (land) are written before the batch is said to be done */
    land_fire();
    /* a device on the host CPU wrote imported guest pages with faults: their watches are armed again */
    nvn_watch_rearm_layer_opened();
    if (!NVN_OWNER("watch retirement on a range worker"))
        nvn_watch_scan();
    nvn_watch_objects();
    nvn_mirror_stage_retire(s);
    finished_raise();
    nvn_untile_release(s);
    nvn_astc_gpu_release(s);
    nvn_texset_release(s);
    nvn_draw_reset(s);
    nvn_dlss_reset(s);
    nvn_motion_reset(s);
    return ok;
}

/** @brief g_finished: every batch before the oldest still in flight. */
static void finished_raise(void)
{
    uint64_t done = __atomic_load_n(&g_submitted, __ATOMIC_ACQUIRE);
    for (uint32_t o = 0; o < NVN_SLOTS; o++)
        if (pending[o].on && pending[o].seq - 1 < done)
            done = pending[o].seq - 1;
    if (done > __atomic_load_n(&g_finished, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_finished, done, __ATOMIC_RELEASE);
}

/** @brief Waits for every batch in flight, oldest first. */
static bool wait_submitted(void)
{
    bool ok = true;
    for (;;) {
        int oldest = -1;
        for (uint32_t s = 0; s < NVN_SLOTS; s++)
            if (pending[s].on && (oldest < 0 || pending[s].seq < pending[oldest].seq))
                oldest = (int)s;
        if (oldest < 0)
            return ok;
        ok = wait_slot((uint32_t)oldest) && ok;
    }
}

/** @brief After a guest-visible wait through seq: the bitmap chain of a batch through seq lands too (land). */
static bool settle_chain(uint64_t seq)
{
    uint64_t os = nvn_mirror_owe_seq();
    if (!os || os > seq) {
        land_fire();
        return true;
    }
    nvn_vk_land_note(NVN_LANDRULE_SYNC);
    return nvn_vk_land_complete_here();
}

bool(nvn_vk_settle)(void)
{
    bool ok = wait_submitted() && settle_chain(UINT64_MAX);
#ifdef RL_CHECKS
    if (ok && !g_recording && getenv("NVN_FIXTURE_MEMORY") && getenv("NVN_DIFF_TRACE"))
        nvn_diff_readback(rl_mem_base());
#endif
    return ok;
}

/** @brief Waits for the batches in flight up to and including the one with sequence number seq, oldest first; later batches keep running. */
static bool wait_through(uint64_t seq)
{
    bool ok = true;
    for (;;) {
        int oldest = -1;
        for (uint32_t s = 0; s < NVN_SLOTS; s++)
            if (pending[s].on && pending[s].seq <= seq && (oldest < 0 || pending[s].seq < pending[oldest].seq))
                oldest = (int)s;
        if (oldest < 0)
            return ok;
        ok = wait_slot((uint32_t)oldest) && ok;
    }
}

bool(nvn_vk_settle_through)(uint64_t seq) { return wait_through(seq) && settle_chain(seq); }

bool nvn_vk_land_mirrors(void)
{
    int s = landing_slot();
    return s < 0 || wait_through(pending[s].seq);
}

/**
 * @brief The landing thread (RELIFT_NVN_LAND_THREAD, on; 0 for the path before, RELIFT_NVN_AB can name it): a mirror
 * readback whose batch the render thread would wait for only to land it (the end of a submit, an event signal behind a
 * deferred readback) is handed here instead, and the render thread records on. The thread waits for the batch's
 * timeline value and lands the readback (nvn_mirror_land_gen); the event signals the replay reaches while a handed
 * landing is outstanding are queued (land.q) and written, in replay order, only once every landing handed before them
 * is in guest memory. Whoever lands a readback first (this thread, the slot's wait, a change of the map) lands it; the
 * others find it landed. Exactness, as without it:
 * - a CPU read of the layer's waits through the newest batch in flight that writes the range, and the handed batch
 *   writes its readback's pages (nvn_mirror_batch_writes), so the read waits for it and lands it (wait_slot);
 * - an upload (nvn_mirror_sync) lands the readback in flight first (nvn_vk_land_mirrors), as before;
 * - a change of the guest map over its pieces lands it early (readback_change), as before;
 * - an event wait of the replay on a word with a queued signal waits for the landings and the signals first;
 * - syncs are met at their batch's wait (wait_slot), which lands and writes the queued signals before it says done.
 */
static int land_flag = -1;
static int8_t land_ab = -1;

static bool land_on(void) { return nvn_flag_on("RELIFT_NVN_LAND_THREAD", &land_flag, &land_ab) != 0; }

void nvn_vk_land_force(int on) { land_flag = on; }

/** @brief An event signal the replay reached behind a handed landing: written once landing gate has landed. */
typedef struct land_signal {
    const uint32_t *word;
    uint32_t value;
    bool add;
    uint64_t gate;
} land_signal;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool started;
    /** @brief The landing handed last: its readback number, timeline value and batch sequence number; want: not yet taken by the thread. */
    uint64_t gen, value, seq;
    bool want;
    /** @brief Test hook (nvn_vk_land_hold): the thread takes a landing but does not land it while set. */
    bool hold;
    /** @brief Queued event signals, [head, n) waiting. */
    land_signal *q;
    uint32_t head, n, cap;
    /** @brief Since the last per-present line: landings handed, landed by the thread, signals queued, the fallbacks to waiting, and the waits each rule forced. */
    uint64_t handed, landed, queued, fallback, rule[NVN_LANDRULE_RULES + 3];
} land = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

/** @brief A readback recorded has not landed with the pages its bitmap marked (a handed landing, the bitmap chain). */
bool nvn_vk_land_outstanding(void) { return nvn_mirror_settled_gen() < nvn_mirror_recorded_gen(); }


void nvn_vk_land_note(int rule) { __atomic_add_fetch(&land.rule[rule], 1, __ATOMIC_RELAXED); }

/** @brief Writes the queued signals whose landings have landed, in order. Any thread. */
static void land_fire(void)
{
    if (__atomic_load_n(&land.head, __ATOMIC_ACQUIRE) == __atomic_load_n(&land.n, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&land.mu);
    uint64_t landed = nvn_mirror_settled_gen();
    while (land.head < land.n && land.q[land.head].gate <= landed) {
        land_signal *e = &land.q[land.head];
        nvn_signal_word(nvn_guest((const uint8_t *)e->word), 0, e->value, e->add, NVN_WRITE_LANDING);
        __atomic_store_n(&land.head, land.head + 1, __ATOMIC_RELEASE);
    }
    if (land.head == land.n) {
        __atomic_store_n(&land.head, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&land.n, 0, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&land.mu);
}

static void *land_main(void *arg)
{
    rl_thread_name("relift-land");
    (void)arg;
    pthread_mutex_lock(&land.mu);
    for (;;) {
        while (!land.want)
            pthread_cond_wait(&land.cv, &land.mu);
        land.want = false;
        uint64_t gen = land.gen, value = land.value;
        while (land.hold)
            pthread_cond_wait(&land.cv, &land.mu);
        pthread_mutex_unlock(&land.mu);
        VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                   .semaphoreCount = 1,
                                   .pSemaphores = &g.timeline,
                                   .pValues = &value };
        /* a failed wait (a lost device) lands nothing: the slot's own wait reports it */
        if (rl_vkdev_result(VK(vkWaitSemaphores)(g.dev, &wi, UINT64_MAX)) == VK_SUCCESS && nvn_mirror_land_gen(gen))
            __atomic_add_fetch(&land.landed, 1, __ATOMIC_RELAXED);
        land_fire();
        /* A page bitmap landed and queued its marked pages: this thread records nothing (a command buffer is the
         * replay's, whoever holds or skips the layer's lock). The replay's next batch end or upload records their copy
         * back; a guest sync, a CPU read, an event read or a map change that needs them lands them first. */
        pthread_mutex_lock(&land.mu);
    }
    return NULL;
}

/**
 * @brief Hands the landing of the readback in flight to the landing thread when that is all the caller would wait for:
 * the readback recorded last is in a submitted batch with a timeline value and no other readback is still to record
 * (a page bitmap's or the rest of the noted bytes). True when handed or nothing is left to land.
 */
static bool land_hand(void)
{
    /* a page bitmap in flight may be handed: its marked pages are sent back after it lands (the bitmap chain) */
    if (!land_on() || g_recording || nvn_mirror_spans_pending())
        return false;
    int s = landing_slot();
    uint64_t gen = nvn_mirror_recorded_gen();
    if (s < 0)
        return true;
    if (!pending[s].signal || !gen)
        return false;
    if (nvn_mirror_landed_gen() >= gen)
        return true;
    pthread_mutex_lock(&land.mu);
    if (!land.started) {
        pthread_t th;
        land.started = pthread_create(&th, NULL, land_main, NULL) == 0;
        if (land.started)
            pthread_detach(th);
    }
    bool ok = land.started;
    if (ok) {
        land.value = pending[s].signal;
        land.seq = pending[s].seq;
        __atomic_store_n(&land.gen, gen, __ATOMIC_RELEASE);
        land.want = true;
        land.handed++;
        pthread_cond_broadcast(&land.cv);
    }
    pthread_mutex_unlock(&land.mu);
    if (ok)
        nvn_stat_add(&nvn_ab_engaged, 1);
    return ok;
}

/** @brief Whether a queued signal writes the word at w. */
static bool land_queued_at(const uint32_t *w)
{
    if (__atomic_load_n(&land.head, __ATOMIC_ACQUIRE) == __atomic_load_n(&land.n, __ATOMIC_ACQUIRE))
        return false;
    pthread_mutex_lock(&land.mu);
    bool at = false;
    for (uint32_t i = land.head; i < land.n && !at; i++)
        at = land.q[i].word == w;
    pthread_mutex_unlock(&land.mu);
    return at;
}

bool nvn_vk_land_complete_here(void)
{
    bool ok = true;
    if (nvn_vk_land_outstanding() || nvn_mirror_owe_seq() ||
        __atomic_load_n(&land.head, __ATOMIC_ACQUIRE) != __atomic_load_n(&land.n, __ATOMIC_ACQUIRE)) {
        const char *site = nvn_wait_site;
        nvn_wait_site = "land: the bitmap chain and the queued signals land";
        ok = flush_once(NULL);
        while (ok && nvn_mirror_readback_pending())
            ok = nvn_vk_begin(NULL) && flush_once(NULL);
        nvn_wait_site = site;
        finished_raise();
    }
    land_fire();
    return ok;
}

/** @brief Lands every readback and writes every queued signal (an event wait on a queued word). */
static bool land_drain(void) { return nvn_vk_land_complete_here(); }

void nvn_vk_land_for_change(void)
{
    bool held = lock_held_here();
    if (!held)
        nvn_lock();
    nvn_vk_land_note(NVN_LANDRULE_MAP);
    if (!nvn_vk_land_complete_here())
        rl_log(RL_LOG_ERROR, "nvn", "the host device failed landing mirror pages before a change of the guest map");
    if (!held)
        nvn_unlock();
}

/**
 * @brief An event signal the replay reached (nvn_sched_ops.defer): queued when a handed landing is outstanding or
 * signals are queued already (their order is kept), else written by the caller now.
 */
static bool land_defer(const uint32_t *word, uint32_t value, bool add)
{
    if (!land_on() || (__atomic_load_n(&land.head, __ATOMIC_ACQUIRE) == __atomic_load_n(&land.n, __ATOMIC_ACQUIRE) &&
                       !nvn_vk_land_outstanding()))
        return false;
    pthread_mutex_lock(&land.mu);
    if (land.n == land.cap) {
        uint32_t cap = land.cap ? land.cap * 2 : 64;
        land_signal *q = realloc(land.q, cap * sizeof *q);
        if (!q) {
            pthread_mutex_unlock(&land.mu);
            return false;
        }
        land.q = q;
        land.cap = cap;
    }
    land.q[land.n] = (land_signal){ word, value, add, nvn_mirror_recorded_gen() };
    __atomic_store_n(&land.n, land.n + 1, __ATOMIC_RELEASE);
    land.queued++;
    pthread_mutex_unlock(&land.mu);
    /* the landing may have come between the look and the queueing */
    land_fire();
    return true;
}

bool nvn_vk_event_reserve(uint64_t addr, uint32_t *value, bool *add)
{
    /* An ADD consumes the previous word. A deferred report is logically there
     * already, but the physical atomic would otherwise still see the old bytes. */
    if (*add && nvn_counters_have_reports()) {
        uint32_t prior = 0;
        unsigned mask;
        /* The scheduler has no draw state, but bytes superseded since the
         * report must come from the same guest memory as the event word. */
        replay r = { .mem = rl_mem_base() };
        if (!nvn_counters_read_words(&r, addr, 1, &prior, &mask))
            return false;
        if (mask) {
            *value += prior;
            *add = false;
        }
    }
    nvn_notify_write(addr, sizeof *value, NVN_WRITE_TRACKED, NULL);
    return true;
}

bool nvn_vk_land_defer(const uint32_t *word, uint32_t value, bool add)
{
    return nvn_vk_event_reserve((uintptr_t)word - (uintptr_t)rl_mem_base(), &value, &add) && land_defer(word, value, add);
}

void nvn_vk_land_fire_now(void) { land_fire(); }

bool nvn_vk_land_word(const uint32_t *word)
{
    if (!land_queued_at(word))
        return true;
    nvn_vk_land_note(NVN_LANDRULE_EVENT_WAIT);
    /* the signal usually waits only for the landing in flight: wait for that batch alone (it lands the readback and
     * writes the signals queued behind it), not for the work recorded after it; still queued, everything lands */
    if (!nvn_vk_land_mirrors())
        return false;
    return !land_queued_at(word) || land_drain();
}

void nvn_vk_land_event_read(const uint32_t *word)
{
    if (!land_queued_at(word))
        return;
    bool held = lock_held_here();
    if (!held)
        nvn_lock();
    nvn_vk_land_word(word);
    if (!held)
        nvn_unlock();
}

void nvn_vk_land_hold(int on)
{
    pthread_mutex_lock(&land.mu);
    land.hold = on == 1;
    pthread_cond_broadcast(&land.cv);
    pthread_mutex_unlock(&land.mu);
}

uint64_t nvn_vk_land_count(int what)
{
    if (what < NVN_LANDRULE_RULES)
        return __atomic_load_n(&land.rule[what], __ATOMIC_RELAXED);
    pthread_mutex_lock(&land.mu);
    uint64_t n = what == NVN_LANDRULE_RULES ? land.handed : what == NVN_LANDRULE_RULES + 1 ? land.queued
                 : land.rule[NVN_LANDRULE_RULES + 2];
    pthread_mutex_unlock(&land.mu);
    return n;
}

/** @brief The per-present line of the landing thread (land), then clears its counts. */
static void land_report(double frames)
{
    pthread_mutex_lock(&land.mu);
    uint64_t h = land.handed, l = land.landed, q = land.queued, f = land.fallback, r[NVN_LANDRULE_RULES + 3];
    for (uint32_t i = 0; i < NVN_LANDRULE_RULES + 3; i++)
        r[i] = __atomic_exchange_n(&land.rule[i], 0, __ATOMIC_RELAXED);
    land.handed = land.landed = land.queued = land.fallback = 0;
    pthread_mutex_unlock(&land.mu);
    rl_log(RL_LOG_INFO, "nvn",
           "mirror landings per present (RELIFT_NVN_LAND_THREAD %s): %.1f handed to the landing thread, %.1f landed "
           "there, %.1f event signals queued behind them, %.1f waited for as before (more bytes to read back than one "
           "readback holds); bitmap chains: %.1f marked-page readbacks recorded ahead of an upload; waits the exactness rules forced: CPU reads %.1f, uploads %.1f, map changes %.1f, event "
           "waits on a queued word %.1f, batch ends with a readback in flight %.1f, guest syncs %.1f; %.1f chain units "
           "the guest wrote before their bitmap landed with no merge base",
           land_on() ? "on" : "off", (double)h / frames, (double)l / frames, (double)q / frames, (double)f / frames,
           (double)r[NVN_LANDRULE_RULES + 2] / frames, (double)r[NVN_LANDRULE_READ] / frames,
           (double)r[NVN_LANDRULE_UPLOAD] / frames, (double)r[NVN_LANDRULE_MAP] / frames,
           (double)r[NVN_LANDRULE_EVENT_WAIT] / frames, (double)r[NVN_LANDRULE_BATCH_END] / frames,
           (double)r[NVN_LANDRULE_SYNC] / frames, (double)nvn_mirror_owe_nobase() / frames);
}

static bool settle_writers(void);

bool(nvn_vk_settle_writers)(void) { return settle_writers(); }

/**
 * @brief Waits for the batches in flight when any of them may write guest memory anywhere (a program that stores
 * through addresses it builds, a mirrored pool, a device without update-while-pending descriptors), before replay
 * reads guest memory at all; batches that write known ranges are waited for by the reads that touch them
 * (nvn_vk_reading_guest).
 */
/**
 * @brief RELIFT_NVN_WAIT_ALL=1: a read of guest memory a batch in flight writes waits for every batch in flight, not
 * only through the newest writer (the path before).
 */
static bool wait_all_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_WAIT_ALL");
        on = e && *e == '1';
    }
    return on;
}

/** @brief Waits through the newest batch in flight that may write [lo, hi) (all: any batch that may write anywhere). */
/**
 * @brief RELIFT_NVN_WA_LOOSE=1, a measurement only (wrong where a program that writes anywhere wrote the range): a
 * CPU read of guest memory waits only for the batches whose noted ranges hold it, not for every batch that may write
 * anywhere. It says how much of the frame those waits hold, as an upper bound for range-exact waits.
 */
static bool wa_loose(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_WA_LOOSE", &on, &is_ab);
}

/** @brief writes_into, or with RELIFT_NVN_WA_LOOSE only the set's noted ranges. */
static bool writes_into_read(const write_set *w, uint64_t lo, uint64_t hi)
{
    if (!w->all || !wa_loose() || w->overflow)
        return writes_into(w, lo, hi);
    uint32_t i = first_ending_from(w, lo);
    while (i < w->n && w->hi[i] == lo)
        i++;
    return i < w->n && w->lo[i] < hi;
}

/**
 * @brief Why the replay's checks of event words (sched_settled) waited, since the last per-present line: the write set
 * that held the word, of the batch being recorded or of the newest batch in flight that may write it (anywhere, a
 * noted range, a mirror page while its page marks are not back), the waits that flushed everything for a mirror
 * readback a batch deferred (g_readback_deferred), the words held that lie in a mirror, and the time the waits took.
 */
enum { EW_REC_ALL, EW_REC_RANGE, EW_REC_MARKS, EW_FLY_ALL, EW_FLY_RANGE, EW_FLY_MARKS, EW_REASONS };
static struct {
    uint64_t settles, held[EW_REASONS], signals, deferred, past, mirror, ns;
    /**
     * @brief in: set while sched_settled reads a word, so wait_writers counts its deferred readback flush; lands: the
     * read is a signal's, which the deferred readback lands before.
     */
    bool in, lands;
} evw;

/** @brief The cache of RELIFT_NVN_READ_PAST_READBACK (nvn_flag), which nvn_vk_read_past_readback_check sets. */
static int read_past_flag = -1;
static int8_t read_past_ab = -1;

/**
 * @brief RELIFT_NVN_READ_PAST_READBACK (on; 0 for the path before, RELIFT_NVN_AB can name it): a read of guest memory
 * that touches no mirror, held by a batch in flight while a mirror readback is deferred (g_readback_deferred), waits
 * through its writer only, not for the recording batch and the readback as well: the readback lands only mirror pages.
 */
static bool read_past_readback_on(void)
{
    return nvn_flag_on("RELIFT_NVN_READ_PAST_READBACK", &read_past_flag, &read_past_ab) != 0;
}

static bool wait_writers(uint64_t lo, uint64_t hi, bool all)
{
    uint64_t seq = 0;
    /* A set that writes [lo, hi) only while its ranges are not verified waits for the batch that may write their
     * words instead (ws_holder), and is asked again: that wait is the one the read makes anyway when those words are
     * written by a batch that may write anywhere. */
    for (uint32_t round = 0;; round++) {
        uint64_t held = 0, conditional = 0;
        for (uint32_t s = 0; s < NVN_SLOTS; s++) {
            const write_set *w = &pending[s].w;
            if (!pending[s].on || !(all ? w->all : writes_into_read(w, lo, hi)))
                continue;
            uint64_t h = !all && round < 8 && w->nv && !w->all && !ranges_into(w, lo, hi) &&
                                 !(w->marks && nvn_mirror_guest(lo, hi - lo))
                             ? ws_holder(w)
                             : 0;
            if (h && h < pending[s].seq) {
                held = held > h ? held : h;
                conditional = conditional > pending[s].seq ? conditional : pending[s].seq;
                continue;
            }
            seq = seq > pending[s].seq ? seq : pending[s].seq;
        }
        if (seq >= conditional)
            break;
        if (!(wait_all_on() ? wait_submitted() : wait_through(held)))
            return false;
    }
    if (!seq)
        return true;
    /* A writer may have written mirrors whose readback no batch carries yet: it goes now, and lands. A readback
     * writes only mirror pages, so a read that touches none waits through its writer alone; an event signal's does
     * not, as the guest sees the writer's work done once the word changes (evw.lands). */
    if (g_readback_deferred && (all || evw.lands || !read_past_readback_on() || nvn_mirror_guest(lo, hi - lo))) {
        if (evw.in)
            evw.deferred++;
        return (nvn_vk_flush)(NULL);
    }
    if (g_readback_deferred && evw.in)
        evw.past++;
    if (nvn_vk_bound_on() && !bound_keeps(nvn_wait_site)) {
        nvn_vk_bound_skip(nvn_wait_site);
        return true;
    }
    if (nvn_mirror_landed_gen() < nvn_mirror_recorded_gen() && seq >= land.seq)
        nvn_vk_land_note(NVN_LANDRULE_READ);
    /* Batches finish in the order they were submitted on the device's timeline, but each slot is waited for on its
     * own fence: waiting through the writer waits for it and every older batch, and for no later one. */
    return wait_all_on() ? wait_submitted() : wait_through(seq);
}

static bool settle_writers(void) { return wait_writers(0, 0, true); }

/** @brief The EW_* reason a read of [lo, hi) waits for (the recording batch first, else the newest writer in flight), or -1. */
static int event_hold_reason(uint64_t lo, uint64_t hi)
{
    const write_set *w = NULL;
    bool rec = g_recording && writes_into(&g_writes, lo, hi);
    if (rec) {
        w = &g_writes;
    } else {
        uint64_t seq = 0;
        for (uint32_t s = 0; s < NVN_SLOTS; s++)
            if (pending[s].on && writes_into_read(&pending[s].w, lo, hi) && pending[s].seq > seq) {
                seq = pending[s].seq;
                w = &pending[s].w;
            }
    }
    if (!w)
        return -1;
    int k = w->all ? 0 : ranges_into(w, lo, hi) ? 1 : 2;
    return (rec ? EW_REC_ALL : EW_FLY_ALL) + k;
}

/**
 * @brief sched_settled's read of the event word at addr, counted by why it waits (evw). A signal (signal) lets the
 * guest see the work before it as done, so it waits as a read of a mirror page does: a deferred mirror readback lands.
 */
static bool event_settled(uint64_t addr, bool signal)
{
    evw.settles++;
    int why = event_hold_reason(addr, addr + 4);
    if (why < 0)
        return nvn_vk_reading_guest(addr, 4);
    evw.held[why]++;
    if (signal)
        evw.signals++;
    if (nvn_mirror_guest(addr, 4))
        evw.mirror++;
    nvn_vk_wait_why("event word", addr, addr + 4);
    int64_t t0 = now_ns();
    /* A signal behind a deferred mirror readback: the readback goes with the batch now and the landing thread lands
     * it; the signal is queued behind it (sched_defer). Else, as before, the flush below waits for it. */
    if (signal && g_readback_deferred && land_on()) {
        bool ok = (g_recording || nvn_vk_begin(NULL)) && submit_recorded(NULL);
        /* handed only when the batch just submitted, the newest (so every writer of the word), carries the readback */
        int s = ok && !g_readback_deferred && land_hand() ? landing_slot() : -1;
        if (s >= 0 && pending[s].seq == nvn_vk_submitted() && nvn_vk_land_outstanding()) {
            evw.ns += (uint64_t)(now_ns() - t0);
            return true;
        }
        __atomic_add_fetch(&land.fallback, 1, __ATOMIC_RELAXED);
        /* as before: everything lands (more bytes to read back, a page bitmap) before the signal */
        if (!ok || !(nvn_vk_flush)(NULL))
            return false;
    }
    evw.in = true;
    evw.lands = signal;
    bool ok = nvn_vk_reading_guest(addr, 4);
    evw.in = evw.lands = false;
    evw.ns += (uint64_t)(now_ns() - t0);
    return ok;
}

/** @brief The per-present line of the event word waits (evw), then clears them. */
static void event_wait_report(double frames)
{
    uint64_t held = 0;
    for (uint32_t i = 0; i < EW_REASONS; i++)
        held += evw.held[i];
    rl_log(RL_LOG_INFO, "nvn",
           "event word waits per present: %.1f of %.1f checks (%.2f ms, %.1f for signals); held by the recording "
           "batch: %.1f anywhere, %.1f range, %.1f mirror marks; by a batch in flight: %.1f anywhere, %.1f range, %.1f "
           "mirror marks; %.1f flushed for a deferred mirror readback, %.1f waited past one "
           "(RELIFT_NVN_READ_PAST_READBACK); %.1f words in a mirror",
           (double)held / frames, (double)evw.settles / frames, (double)evw.ns / 1e6 / frames,
           (double)evw.signals / frames,
           (double)evw.held[EW_REC_ALL] / frames, (double)evw.held[EW_REC_RANGE] / frames,
           (double)evw.held[EW_REC_MARKS] / frames, (double)evw.held[EW_FLY_ALL] / frames,
           (double)evw.held[EW_FLY_RANGE] / frames, (double)evw.held[EW_FLY_MARKS] / frames,
           (double)evw.deferred / frames, (double)evw.past / frames, (double)evw.mirror / frames);
    memset(&evw, 0, sizeof evw);
}

bool nvn_vk_recording_writes(uint64_t guest, uint64_t size)
{
    if (rc_cur)
        return !nvn_worker_read(guest, size);
    return g_recording && writes_into(&g_writes, guest, guest + (size ? size : 1));
}

bool nvn_vk_unsettled(uint64_t guest, uint64_t size)
{
    return nvn_vk_recording_writes(guest, size) || nvn_vk_pending_write(guest, size);
}

/**
 * @brief RELIFT_NVN_CODE_WAIT_LOG=<present>, a measurement: why a CPU read of [lo, hi) waits, one line per pending
 * batch that holds it (sequence, write-anywhere with the program and line that set it, or the noted range it
 * overlaps), for the first 300 reads that wait from that present on (the house, not the boot); what names the read.
 */
bool nvn_vk_wait_why_on(void)
{
    static long long from = -2;
    if (from == -2) {
        const char *e = getenv("RELIFT_NVN_CODE_WAIT_LOG");
        from = e && *e ? strtoll(e, NULL, 10) : -1;
    }
    return from >= 0 && (long long)g.presents >= from;
}

void nvn_vk_wait_why(const char *what, uint64_t lo, uint64_t hi)
{
    if (nvn_vk_range_worker())
        return;
    static uint32_t logged;
    if (!nvn_vk_wait_why_on() || __atomic_load_n(&logged, __ATOMIC_RELAXED) >= 3000 || !nvn_vk_pending_write(lo, hi - lo))
        return;
    __atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED);
    for (uint32_t s = 0; s < NVN_SLOTS; s++) {
        const write_set *w = &pending[s].w;
        if (!pending[s].on || !writes_into_read(w, lo, hi))
            continue;
        if (w->all) {
            rl_log(RL_LOG_INFO, "nvn", "wait why: present %llu: %s [0x%llx, 0x%llx) held by batch %llu: anywhere%s, set by %s at line %d",
                   (unsigned long long)g.presents, what, (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)pending[s].seq,
                   w->overflow ? " (too many ranges)" : "", w->all_key[0] ? w->all_key : "-", w->all_line);
            continue;
        }
        for (uint32_t i = 0; i < w->n; i++)
            if (w->lo[i] < hi && w->hi[i] > lo)
                rl_log(RL_LOG_INFO, "nvn", "wait why: %s [0x%llx, 0x%llx) held by batch %llu: range [0x%llx, 0x%llx)%s", what,
                       (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)pending[s].seq,
                       (unsigned long long)w->lo[i], (unsigned long long)w->hi[i], w->marks ? ", marks" : "");
    }
}

bool nvn_vk_pending_write(uint64_t guest, uint64_t size)
{
    if (rc_cur)
        return !nvn_worker_read(guest, size);
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        if (pending[s].on && writes_into_read(&pending[s].w, guest, guest + (size ? size : 1)))
            return true;
    return false;
}

/** @brief The caches of RELIFT_NVN_SPEC_KEY and RELIFT_NVN_SPEC_CODE (nvn_flag), which nvn_vk_spec_check sets. */
static int spec_key_flag = -1, spec_code_flag = -1;
static int8_t spec_key_ab = -1, spec_code_ab = -1;
/** @brief The cache of RELIFT_NVN_POOL_TEX_DEVICE (nvn_flag), which nvn_vk_spec_check sets. */
static int pool_dev_flag = -1;
static int8_t pool_dev_ab = -1;

bool nvn_vk_spec_key_on(void) { return nvn_flag("RELIFT_NVN_SPEC_KEY", &spec_key_flag, &spec_key_ab); }

bool nvn_vk_pool_tex_device_on(void) { return nvn_flag_on("RELIFT_NVN_POOL_TEX_DEVICE", &pool_dev_flag, &pool_dev_ab); }

bool nvn_vk_spec_code_on(void) { return nvn_flag("RELIFT_NVN_SPEC_CODE", &spec_code_flag, &spec_code_ab); }

static uint64_t bytes_hash(const uint8_t *p, uint64_t n);

#define SPEC_CHECKS 64u

/**
 * @brief The reads taken without waiting, to check before the next submit (spec_check): guest bytes [lo, lo + n) at
 * src, the batch they wait through (seq), and either the program key taken from them (code) or the hash of the bytes
 * copied to the upload arena of slot at off. poisoned: a program key differed, so no batch is submitted again.
 */
/*
 * A buffer texture's entry also holds what tells the guest CPU's writes after the read from the writers' (spec_check):
 * the host pages [plo, phi) around the bytes, watched exactly from write stamp since on, and the part [wlo, whi) of the
 * bytes the writers in flight may write (wall: any of them).
 */
static struct {
    struct {
        uint64_t lo, n, seq, hash, off;
        uint64_t plo, phi, since, wlo, whi;
        const uint8_t *src;
        uint32_t slot;
        bool code, wall;
        char key[65];
    } e[SPEC_CHECKS];
    uint32_t n;
    bool poisoned;
    uint64_t reads, code_reads, checks, mismatches, wait_ns, cpu_kept, unwatched, pool_reads;
    uint64_t all_checks, all_mismatches, all_cpu_kept, all_unwatched, all_pool_reads;
} spec;

static void spec_clear(void)
{
    spec.n = 0;
    spec.poisoned = false;
}

/**
 * @brief The newest batch in flight that may write [lo, hi), when a read of the bytes may be taken without waiting for
 * it: 0 when none does, the batch being recorded may write them, or they are in a pool mirror.
 */
static uint64_t writer_in_flight(uint64_t lo, uint64_t hi)
{
    uint64_t seq = 0;
    if ((g_recording && writes_into(&g_writes, lo, hi)) || nvn_mirror_guest(lo, hi - lo))
        return 0;
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        if (pending[s].on && writes_into_read(&pending[s].w, lo, hi) && pending[s].seq > seq)
            seq = pending[s].seq;
    return seq;
}

uint64_t nvn_vk_spec_writer(uint64_t guest, uint64_t size)
{
    return spec.n == SPEC_CHECKS ? 0 : writer_in_flight(guest, guest + (size ? size : 1));
}

/**
 * @brief Before a read of [lo, lo + n) taken without waiting: watches the host pages around the bytes exactly
 * ([*plo, *phi), from write stamp *since on), so the check sees a guest CPU write that lands after the read. False when
 * the pages cannot be watched; the read then waits as without RELIFT_NVN_SPEC_KEY.
 */
static bool spec_arm(uint64_t lo, uint64_t n, uint64_t *plo, uint64_t *phi, uint64_t *since)
{
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    nvn_watch w;
    *plo = lo / hp * hp;
    *phi = (lo + n + hp - 1) / hp * hp;
    if (!nvn_watch_start_exact(&w, *plo, *phi - *plo))
        return false;
    *since = w.stamp;
    return true;
}

void nvn_vk_spec_code(uint64_t seq, const uint8_t *mem, uint64_t code, const char key[65])
{
    if (NVN_OWNER("publish a code dependency"))
        return;
    if (spec.n == SPEC_CHECKS)
        return;
    spec.e[spec.n].lo = code;
    spec.e[spec.n].n = 0;
    spec.e[spec.n].seq = seq;
    spec.e[spec.n].src = mem;
    spec.e[spec.n].code = true;
    memcpy(spec.e[spec.n].key, key, 65);
    spec.n++;
    spec.reads++;
    spec.code_reads++;
}

/**
 * @brief Notes n guest bytes at guest (src) copied to the arena at off without waiting for batch seq, with the pages
 * spec_arm watches for them and the part of the bytes the batches through seq may write.
 */
static void spec_bytes(uint64_t seq, const uint8_t *src, uint64_t guest, uint64_t n, uint64_t off, uint64_t plo,
                       uint64_t phi, uint64_t since)
{
    if (spec.n == SPEC_CHECKS) {
        /* no room: the read is made exact now, as a waiting read would have been */
        const char *site = nvn_wait_site;
        nvn_wait_site = "spec_bytes: no room for the check";
        wait_through(seq);
        nvn_wait_site = site;
        memcpy(g.arena.map + off, src, n);
        return;
    }
    spec.e[spec.n].lo = guest;
    spec.e[spec.n].n = n;
    spec.e[spec.n].seq = seq;
    spec.e[spec.n].src = src;
    spec.e[spec.n].off = off;
    spec.e[spec.n].slot = g.slot;
    spec.e[spec.n].code = false;
    if (rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS) {
        spec.poisoned = true;
        return;
    }
    spec.e[spec.n].hash = bytes_hash(g.arena.map + off, n);
    rl_vkdev_read_end();
    spec.e[spec.n].plo = plo;
    spec.e[spec.n].phi = phi;
    spec.e[spec.n].since = since;
    uint64_t lo = guest, hi = guest + n, wlo = UINT64_MAX, whi = 0;
    bool wall = false;
    for (uint32_t s = 0; s < NVN_SLOTS; s++) {
        const write_set *w = &pending[s].w;
        if (!pending[s].on || pending[s].seq > seq)
            continue;
        if (w->all || w->overflow) {
            wall = true;
            continue;
        }
        for (uint32_t i = first_ending_from(w, lo); i < w->n && w->lo[i] < hi; i++) {
            uint64_t a = w->lo[i] > lo ? w->lo[i] : lo, b = w->hi[i] < hi ? w->hi[i] : hi;
            if (a < b) {
                wlo = a < wlo ? a : wlo;
                whi = b > whi ? b : whi;
            }
        }
    }
    spec.e[spec.n].wlo = wlo;
    spec.e[spec.n].whi = whi;
    spec.e[spec.n].wall = wall;
    spec.n++;
    spec.reads++;
}

/**
 * @brief The check of entry i, whose host pages the guest CPU wrote after the read (another guest thread, after the
 * draw), its writers waited for. The waiting read takes the bytes at the draw after the writers before it, not the
 * CPU's later bytes. On a page the CPU did not write the guest bytes are those: they are copied over the arena's. On
 * a page it wrote, bytes the writers may not write are those of the read, kept in the arena. Bytes on a page the CPU
 * wrote that a writer may also have written cannot be told from the CPU's: the replay stops there (false, the batch
 * not submitted, the reason as the device's loss text), never a wrong picture.
 */
static bool spec_cpu_written(uint32_t i)
{
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096, lo = spec.e[i].lo, hi = lo + spec.e[i].n;
    bool changed = false;
    for (uint64_t p = spec.e[i].plo; p < spec.e[i].phi; p += hp) {
        uint64_t a = p > lo ? p : lo, b = p + hp < hi ? p + hp : hi;
        if (a >= b)
            continue;
        if (!nvn_watch_cpu_after(p, hp, spec.e[i].since)) {
            uint8_t *to = g.arena.map + spec.e[i].off + (a - lo);
            const uint8_t *from = spec.e[i].src + (a - lo);
            if (spec.e[i].slot == g.slot) {
                /* The guest source may fault. Never touch it with the reader held. */
                void *before = nvn_vk_snapshot(to, b - a);
                if (!before)
                    return false;
                if (memcmp(before, from, b - a)) {
                    memcpy(to, from, b - a);
                    changed = true;
                }
                free(before);
            }
            continue;
        }
        if (!spec.e[i].wall && (spec.e[i].wlo >= b || spec.e[i].whi <= a))
            continue;
        spec.mismatches++;
        spec.all_mismatches++;
        spec.poisoned = true;
        snprintf(g_lost, sizeof g_lost,
                 "RELIFT_NVN_SPEC_KEY: the guest CPU wrote the page at 0x%llx of the buffer texture bytes [0x%llx, "
                 "0x%llx) after they were read without waiting, and batch %llu may also write [0x%llx, 0x%llx) of "
                 "them, so the bytes after that batch cannot be told from the CPU's later write; the batch that holds "
                 "the copy was not submitted (RELIFT_NVN_SPEC_KEY=0 waits for the batch)",
                 (unsigned long long)p, (unsigned long long)lo, (unsigned long long)hi,
                 (unsigned long long)spec.e[i].seq,
                 (unsigned long long)(spec.e[i].wall || spec.e[i].wlo < a ? a : spec.e[i].wlo),
                 (unsigned long long)(spec.e[i].wall || spec.e[i].whi > b ? b : spec.e[i].whi));
        rl_log(RL_LOG_ERROR, "nvn", "%s", g_lost);
        return false;
    }
    spec.cpu_kept++;
    spec.all_cpu_kept++;
    if (changed) {
        spec.mismatches++;
        spec.all_mismatches++;
    }
    return true;
}

/**
 * @brief Before the batch being recorded is submitted: waits through the writers of the reads taken without waiting
 * since the last submit and takes each again. Changed buffer bytes are copied over the arena bytes the batch's copy
 * reads; a changed program key stops the replay (false, the batch not submitted, the reason as the device's loss
 * text so every stop names it).
 */
static bool spec_check(void)
{
    if (spec.poisoned)
        return false;
    if (!spec.n)
        return true;
    if (nvn_vk_bound_on()) {
        nvn_vk_bound_skip("the check of a read taken without waiting (RELIFT_NVN_SPEC_KEY)");
        spec.n = 0;
        return true;
    }
    uint64_t seq = 0;
    for (uint32_t i = 0; i < spec.n; i++)
        seq = spec.e[i].seq > seq ? spec.e[i].seq : seq;
    const char *site = nvn_wait_site;
    nvn_wait_site = "the check of a read taken without waiting (RELIFT_NVN_SPEC_KEY)";
    int64_t t0 = now_ns();
    bool ok = wait_all_on() ? wait_submitted() : wait_through(seq);
    spec.wait_ns += (uint64_t)(now_ns() - t0);
    nvn_wait_site = site;
    for (uint32_t i = 0; i < spec.n; i++) {
        spec.checks++;
        spec.all_checks++;
        if (spec.e[i].code) {
            char key[65];
            uint64_t len;
            if (nvn_shader_key(spec.e[i].src, spec.e[i].lo, key, &len) && !memcmp(key, spec.e[i].key, 65))
                continue;
            spec.mismatches++;
            spec.all_mismatches++;
            /* RELIFT_NVN_SPEC_CODE=count, a measurement for the bound of in-frame waits only: the mismatch is counted
             * and the batch goes out with the program keyed from the bytes before the change (a wrong picture). */
            if (!strcmp(getenv("RELIFT_NVN_SPEC_CODE") ? getenv("RELIFT_NVN_SPEC_CODE") : "", "count"))
                continue;
            spec.poisoned = true;
            snprintf(g_lost, sizeof g_lost,
                     "RELIFT_NVN_SPEC_CODE: the program at 0x%llx changed under batch %llu after it was keyed without "
                     "waiting (key %.16s); the batch that holds its work was not submitted (RELIFT_NVN_SPEC_CODE=0 "
                     "waits for the batch)",
                     (unsigned long long)spec.e[i].lo, (unsigned long long)spec.e[i].seq, spec.e[i].key);
            rl_log(RL_LOG_ERROR, "nvn", "%s", g_lost);
            return false;
        }
        if (nvn_watch_cpu_after(spec.e[i].plo, spec.e[i].phi - spec.e[i].plo, spec.e[i].since)) {
            if (!spec_cpu_written(i))
                return false;
            continue;
        }
        if (bytes_hash(spec.e[i].src, spec.e[i].n) == spec.e[i].hash)
            continue;
        spec.mismatches++;
        spec.all_mismatches++;
        if (spec.e[i].slot == g.slot)
            memcpy(g.arena.map + spec.e[i].off, spec.e[i].src, spec.e[i].n);
    }
    spec.n = 0;
    return ok;
}

void nvn_vk_spec_pool_counts(uint64_t *pool_reads, uint64_t *unwatched, uint64_t *cpu_kept)
{
    *pool_reads = spec.all_pool_reads;
    *unwatched = spec.all_unwatched;
    *cpu_kept = spec.all_cpu_kept;
}

void nvn_vk_spec_counts(uint64_t *checks, uint64_t *mismatches)
{
    *checks = spec.all_checks;
    *mismatches = spec.all_mismatches;
}

void nvn_vk_spec_report(double frames)
{
    if (spec.reads || spec.checks || spec.unwatched)
        rl_log(RL_LOG_INFO, "nvn",
               "reads without waiting per present: %.1f (%.1f program keys), %.1f checked, %.2f mismatched, %.2f ms "
               "waited at the checks, %.2f kept past a later CPU write, %.2f waited (pages not watchable)",
               (double)spec.reads / frames, (double)spec.code_reads / frames, (double)spec.checks / frames,
               (double)spec.mismatches / frames, (double)spec.wait_ns / 1e6 / frames, (double)spec.cpu_kept / frames,
               (double)spec.unwatched / frames);
    if (spec.pool_reads)
        rl_log(RL_LOG_INFO, "nvn", "buffer textures copied from their pool without waiting per present: %.1f",
               (double)spec.pool_reads / frames);
    spec.reads = spec.code_reads = spec.checks = spec.mismatches = spec.wait_ns = 0;
    spec.cpu_kept = spec.unwatched = spec.pool_reads = 0;
}

/**
 * @brief A CPU read of [lo, hi) that the batch being recorded may write only by its marking stores (write_set.marks):
 * the batch is submitted and waited for, which brings its written-page bitmap back and queues the pages it marked.
 * When the read touches none of them, their readback is submitted on its own and runs on: a batch whose write set is
 * exactly those pages, which later reads of them wait for (and nvn_vk_submit and the next upload, see
 * nvn_vk_land_mirrors). Otherwise the readbacks land first, as nvn_vk_flush lands them.
 */
static bool read_past_marks(uint64_t lo, uint64_t hi)
{
    tm.mark_waited++;
    __atomic_add_fetch(&g_mark_waited, 1, __ATOMIC_RELAXED);
    if (!flush_once(NULL))
        return false;
    if (!nvn_mirror_readback_pending())
        return true;
    if (nvn_mirror_queued(lo, hi - lo)) {
        bool ok = true;
        while (ok && nvn_mirror_readback_pending())
            ok = nvn_vk_begin(NULL) && flush_once(NULL);
        return ok;
    }
    tm.mark_skipped++;
    __atomic_add_fetch(&g_mark_skipped, 1, __ATOMIC_RELAXED);
    return nvn_vk_begin(NULL) && submit_recorded(NULL);
}

/**
 * @brief Counts a read of [lo, hi) that no batch in flight writes, while a mirror readback in flight lands pages of a
 * mirror it touches: before the bitmap named the pages, the read waited for every mirror.
 */
static void note_skipped(uint64_t lo, uint64_t hi)
{
    int s = landing_slot();
    if (s < 0 || !nvn_mirror_guest(lo, hi - lo))
        return;
    for (uint32_t o = 0; o < NVN_SLOTS; o++)
        if (pending[o].on && writes_into_read(&pending[o].w, lo, hi))
            return;
    tm.mark_skipped++;
    __atomic_add_fetch(&g_mark_skipped, 1, __ATOMIC_RELAXED);
}

bool(nvn_vk_reading_guest)(uint64_t guest, uint64_t size)
{
    if (rc_cur)
        return nvn_worker_read(guest, size);
    uint64_t lo = guest, hi = guest + (size ? size : 1);
    bool held = nvn_vk_unsettled(guest, size);
    if (held) {
        __atomic_add_fetch(&ab.read_waits, 1, __ATOMIC_RELAXED);
        nvn_vk_range_hazard(NVN_HZ_READ);
    }
    /* RELIFT_NVN_BOUND: the read takes guest memory as it is now, under the batch recorded or in flight. */
    if (nvn_vk_bound_on() && !bound_keeps(nvn_wait_site)) {
        if (held)
            nvn_vk_bound_skip(nvn_wait_site);
        return true;
    }
    /* The batch being recorded writes the range too (a write-back moved on the GPU): it is submitted and waited for
     * with the rest. The flush reads nothing of its replay argument here. */
    if (g_recording && writes_into(&g_writes, lo, hi)) {
        /* An unresolved address may redirect into this read. Unlike ordinary
         * marks, its bitmap is not even recorded until the input has landed;
         * read_past_marks cannot decide that the requested page is clear yet. */
        if (g_writes.all || g_writes.nv || ranges_into(&g_writes, lo, hi))
            return (nvn_vk_flush)(NULL);
        return read_past_marks(lo, hi);
    }
    note_skipped(lo, hi);
    bool ok = wait_writers(lo, hi, false);
    /* pages a landed bitmap marked and no readback holds yet (the bitmap chain) */
    if (ok && nvn_mirror_owed_at(lo, hi - lo)) {
        nvn_vk_land_note(NVN_LANDRULE_READ);
        ok = nvn_vk_land_complete_here();
    }
    return ok;
}

uint64_t nvn_vk_submitted(void) { return __atomic_load_n(&g_submitted, __ATOMIC_ACQUIRE); }

uint64_t nvn_vk_fence_seq(void)
{
    /* A fence is met when the work before it finished. That work is in the batch being recorded, which will be the
     * next one submitted, or, with nothing recorded, in the batches already submitted: a fence behind no recorded
     * work waits for a batch that never comes, and a poll of it would say "not yet" for ever. */
    return nvn_vk_submitted() + (g_recording ? 1 : 0);
}

uint64_t nvn_vk_finished(void) { return __atomic_load_n(&g_finished, __ATOMIC_ACQUIRE); }

bool nvn_vk_seq_met(uint64_t seq)
{
    /* a batch whose page bitmap landed while the pages it marked have not (the bitmap chain) is not met for the guest */
    uint64_t os = nvn_mirror_owe_seq();
    return seq <= nvn_vk_finished() && !(os && os <= seq);
}

/**
 * @brief RELIFT_NVN_SUBMIT_LAZY=1, a measurement only (wrong where the guest or a later upload meets mirror pages a
 * batch wrote before their readback lands): a submit whose batch copies mirrors back returns without waiting for it;
 * the readback lands when its slot is next waited for. It says how much of the frame the submit's landing holds, as
 * an upper bound for landing it lazily and exactly.
 */
static int submit_lazy_flag = -1;
static int8_t submit_lazy_ab = -1;

static bool submit_lazy(void) { return nvn_flag("RELIFT_NVN_SUBMIT_LAZY", &submit_lazy_flag, &submit_lazy_ab) == 1; }

void nvn_vk_submit_lazy_force(int on) { submit_lazy_flag = on; }

/** @brief Submits with nothing recorded by what kept their wait: 0 deferred readback, 1 staging in use, 2 a landing,
 * 3 a readback pending, 4 a batch in flight copying mirrors back, 5 none (returned at once). */
static uint64_t submit_idle_why[6];

static bool submit_idle_ok(void)
{
    int why = g_readback_deferred ? 0 : g.arena_used ? 1 : landing_slot() >= 0 ? 2 : nvn_mirror_readback_pending() ? 3 : 5;
    for (uint32_t s = 0; why == 5 && s < NVN_SLOTS; s++)
        if (pending[s].on && pending[s].copies)
            why = 4;
    submit_idle_why[why]++;
    return why == 5;
}

bool(nvn_vk_submit)(replay *r)
{
    if (r && r->begin_failed)
        return false;
    if (__builtin_expect(rc_cur != NULL, 0))
        return rctx_fail("a submit inside the range");
    /* An earlier batch end may have submitted the last command already. As for a nonempty submit, leave
     * outstanding batches to their readers and sync waits unless staging or mirror work needs settling. */
    if (!g_recording)
        return submit_idle_ok() || (nvn_vk_flush)(r);
    uint32_t s = g.slot;
    if (!submit_recorded(r))
        return false;
    if (g_chunk_submit && nvn_mirror_any())
        return true;
    /* A batch that copies pool mirrors back waits here, and so does one a CPU read let run on (read_past_marks): the
     * guest reads those bytes at its next sync. */
    if (!pending[s].copies && landing_slot() < 0)
        return true;
    /* RELIFT_NVN_BOUND: the mirrors land when their slot is next waited for. */
    if (nvn_vk_bound_on() && !bound_keeps(nvn_wait_site)) {
        nvn_vk_bound_skip(nvn_wait_site);
        return true;
    }
    if (submit_lazy()) {
        nvn_stat_add(&nvn_ab_engaged, 1);
        return true;
    }
    /* the landing alone is what this wait is for: the landing thread takes it (land) */
    if (land_hand())
        return true;
    if (land_on())
        __atomic_add_fetch(&land.fallback, 1, __ATOMIC_RELAXED);
    const char *site = nvn_wait_site;
    nvn_wait_site = pending[s].copies ? "nvn_vk_submit: a batch that copies mirrors back" : "nvn_vk_submit: a readback let run on";
    bool ok = pending[s].copies ? wait_submitted() : nvn_vk_land_mirrors();
    nvn_wait_site = "nvn_vk_submit: the readback batches after it";
    while (ok && nvn_mirror_readback_pending())
        ok = nvn_vk_begin(r) && flush_once(r);
    nvn_wait_site = site;
    return ok;
}

/** @brief Submits what is recorded, by any replay, and waits for it and every batch before it, then brings the bytes the device wrote to pool mirrors into guest memory. */
static uint64_t g_flush_epoch;

uint64_t nvn_vk_flush_epoch(void) { return __atomic_load_n(&g_flush_epoch, __ATOMIC_ACQUIRE); }

bool(nvn_vk_flush)(replay *r)
{
    if (r && r->begin_failed)
        return false;
    if (__builtin_expect(rc_cur != NULL, 0))
        return rctx_fail("a flush inside the range");
    bool recorded = g_recording || g_readback_deferred;
    bool ok = flush_once(r);
    if (ok && g_readback_deferred && !g_recording)
        ok = nvn_vk_begin(r) && flush_once(r);
    while (ok && (recorded || nvn_mirror_owe_seq()) && nvn_mirror_readback_pending())
        ok = nvn_vk_begin(r) && flush_once(r);
    /* Everything recorded before this call has been submitted and waited for. */
    if (ok && !g_recording)
        __atomic_add_fetch(&g_flush_epoch, 1, __ATOMIC_ACQ_REL);
    return ok;
}

static bool flush_once(replay *r)
{
    if (g_recording && !submit_recorded(r))
        return false;
    if (!g_recording && g.arena_used) {
        g.arena_used = 0;
        g.flushes++;
    g.memo_gen++;
    }
    return wait_submitted();
}

bool(nvn_vk_sync_uniforms)(replay *r)
{
    if (g.uniform_pending)
        return (nvn_vk_flush)(r);
    return true;
}

/**
 * @brief RELIFT_NVN_UB_OVERLAY (dev flag, off by default): CPU reads of uniform bytes while the recording batch holds
 * uniform updates take guest memory with the batch's updates laid over it in record order, instead of submitting the
 * batch and waiting for the device (2.8 waits a present, 1.3 ms in Ocarina's house on the 3090). =check also submits
 * and waits, and compares the bytes.
 */
static int ub_overlay_flag = -1;
static int8_t ub_overlay_ab = -1;
static uint64_t ub_stat[4];

static int ub_overlay_mode(void) { return nvn_flag("RELIFT_NVN_UB_OVERLAY", &ub_overlay_flag, &ub_overlay_ab); }

void nvn_vk_ub_overlay_force(int mode)
{
    ub_overlay_flag = mode;
    ub_overlay_ab = mode < 0 ? -1 : 0;
}

void nvn_vk_ub_overlay_counts(uint64_t out[4]) { memcpy(out, ub_stat, sizeof ub_stat); }

/** @brief Lays the recording batch's uniform updates over [guest, guest + size) of dst, in record order. */
static void ub_apply(uint64_t guest, uint64_t size, uint8_t *dst)
{
    for (uint32_t i = 0; i < g_ub.n; i++) {
        uint64_t lo = g_ub.at[i] > guest ? g_ub.at[i] : guest;
        uint64_t hi = g_ub.at[i] + g_ub.size[i] < guest + size ? g_ub.at[i] + g_ub.size[i] : guest + size;
        if (lo < hi)
            memcpy(dst + (lo - guest), g_ub.bytes + g_ub.off[i] + (lo - g_ub.at[i]), (size_t)(hi - lo));
    }
}

const uint8_t *nvn_vk_uniform_view(replay *r, uint64_t guest, uint64_t size, bool wait, uint8_t *scratch)
{
    /* A worker never waits or applies the owner's overlay. Only settled live bytes may
     * be read; nvn_rd validates them against both the private and shared writers. */
    if (rc_cur)
        return nvn_rd("uniform bytes", r->mem, guest, size);
    uint64_t lo = guest, hi = guest + (size ? size : 1);
    int mode = g.uniform_pending ? ub_overlay_mode() : 0;
    /* only uniform updates of this batch may have written the range, and earlier batches' writers are waited for */
    bool exact = mode && g_recording && !g_ub.full && !g_writes.all && !g_other.all && !ranges_into(&g_other, lo, hi) &&
                 !(g_writes.marks && nvn_mirror_guest(lo, hi - lo));
    if (!exact) {
        if (g.uniform_pending) {
            ub_stat[2]++;
            if (!(nvn_vk_sync_uniforms)(r))
                return NULL;
        }
        if (wait && !(nvn_vk_reading_guest)(guest, size))
            return NULL;
        return nvn_rd("uniform bytes", r->mem, guest, size);
    }
    uint64_t gen = g_writes_gen;
    if (!wait_writers(lo, hi, false))
        return NULL;
    if (nvn_mirror_owed_at(lo, hi - lo)) {
        nvn_vk_land_note(NVN_LANDRULE_READ);
        if (!nvn_vk_land_complete_here())
            return NULL;
    }
    const uint8_t *live = nvn_rd("uniform bytes", r->mem, guest, size);
    /* a wait that submitted the batch leaves its updates in guest memory */
    if (gen != g_writes_gen || !g_recording) {
        ub_stat[3]++;
        return live;
    }
    memcpy(scratch, live, (size_t)size);
    ub_apply(guest, size, scratch);
    ub_stat[0]++;
    if (mode == 2) {
        if (!(nvn_vk_flush)(r))
            return NULL;
        if (memcmp(scratch, nvn_rd("uniform bytes", r->mem, guest, size), (size_t)size)) {
            ub_stat[1]++;
            static uint32_t told;
            if (told++ < 16)
                rl_log(RL_LOG_WARN, "nvn", "uniform overlay check: bytes at 0x%llx+0x%llx differ from the device's",
                       (unsigned long long)guest, (unsigned long long)size);
        }
        return nvn_rd("uniform bytes", r->mem, guest, size);
    }
    return scratch;
}

int nvn_vk_keep_check(void)
{
    nvn_lock();
    int rc = 0;
    replay r;
    memset(&r, 0, sizeof r);
    staging s;
    if (!nvn_vk_settle() || !nvn_vk_begin(&r) || !nvn_vk_staging_new(&s, 4096))
        rc = 1;
    /* A copy from a kept buffer runs when the batch runs, and the buffer lives until then without a wait. */
    staging out;
    if (!rc && !nvn_vk_readback_new(&out, 4096))
        rc = 2;
    if (!rc) {
        memset(s.map, 0x5a, 4096);
        VkBufferCopy bc = { 0, 0, 4096 };
        VK(vkCmdCopyBuffer)(g.cb, s.buf, out.buf, 1, &bc);
        nvn_vk_barrier(g.cb);
        if (!nvn_untile_keep_buffer(s.buf, s.memory) || !g_recording)
            rc = 3;
        if (!rc && (!nvn_vk_flush(&r) || out.map[0] != 0x5a || out.map[4095] != 0x5a))
            rc = 4;
        nvn_vk_staging_free(&out);
    }
    nvn_vk_settle();
    nvn_unlock();
    return rc;
}

/** @brief The byte the writer of nvn_vk_spec_check leaves k bytes into its 0x10000 guest bytes. */
static uint8_t spec_writer_byte(uint64_t k) { return (uint8_t)(k * 7 + 3); }

int nvn_vk_spec_check(const uint8_t *mem, uint64_t pool, uint64_t at, int mode)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return -1;
    nvn_lock();
    nvn_vk_spec_key_on();
    nvn_vk_spec_code_on();
    nvn_vk_pool_tex_device_on();
    int key_was = spec_key_flag, code_was = spec_code_flag, pool_was = pool_dev_flag;
    spec_key_flag = spec_code_flag = 1;
    pool_dev_flag = mode == 2;
    int rc = 0;
    replay r = { .mem = mem };
    VkSemaphore gate = 0;
    bool held = false;
    /* Modes 0, 1, 5 and 6 put the texture 2 bytes off its texel size, so its bytes are copied through the upload arena
     * on the CPU; 5 and 6 also 126 bytes before a host page's end, so a CPU write can land on the second page alone.
     * Modes 2 and 4 put it at the pool's start, where the device copies it from the pool. */
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096, edge = (at + hp - 1) / hp * hp + hp;
    bool split = mode == 5 || mode == 6, pooled = mode == 2 || mode == 4;
    uint64_t storage = split ? edge - 126 : at + (pooled ? 0 : 2);
    nvn_fill(nvn_guest(mem), at, 0, 0x10000);
    for (uint32_t i = 0; mode != 3 && i < 256; i++)
        nvn_st8(nvn_guest(mem), storage + i, (uint8_t)i);
    if (mode == 3) {
        /* a program's end (a branch to itself), so the key covers [at, at + 0x90) */
        static const uint8_t bra_self[12] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
        nvn_copy(nvn_guest(mem), at + 0x80, bra_self, sizeof bra_self);
    }
    /* What the writer fills, on the device and in the guest bytes it notes: the texture's bytes in modes 1, 2, 4 and 6,
     * its bytes on the first page only in mode 5; nothing in modes 0 and 3, whose writer may write anywhere. */
    uint64_t wlo = 0, whi = 0;
    if (mode == 1 || pooled)
        wlo = at, whi = at + 0x200;
    else if (split)
        wlo = edge - 128, whi = mode == 5 ? edge : edge + 132;
    void *pbuf;
    uint64_t poff;
    if (!nvn_vk_settle() || !nvn_guest_buffer(at, 0x10000, &pbuf, &poff) || nvn_mirror_guest(at, 0x10000) ||
        edge + 256 > at + 0x10000)
        rc = 1;
    /* a read through the arena that cannot watch its pages waits, for a writer held until after the read: fail first */
    uint64_t plo, phi, since;
    if (!rc && !pooled && mode != 3 && !spec_arm(storage, 256, &plo, &phi, &since))
        rc = 16;
    nvn_tex_desc d = { .target = NVN_TARGET_BUFFER, .format = 0x25, .width = 64, .height = 1, .depth = 1, .levels = 1,
                       .storage = storage, .size = 256, .pool = pool, .offset = storage - at };
    vimg *v = rc || mode == 3 ? NULL : nvn_vk_image_desc(&r, &d, 0);
    if (!rc && mode != 3 && (!v || v->storage != storage))
        rc = 2;
    VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
    if (!rc && mode != 3 && (!g.timeline_ok || VK(vkCreateSemaphore)(g.dev, &sci, NULL, &gate) != VK_SUCCESS))
        rc = 3;
    /* The writer: a batch in flight, held by a semaphore until the read below is done (mode 4: until just before it).
     * Where it notes ranges it really fills them in their imported pool on the device. */
    uint64_t checks0, mis0, pool0, unw0, kept0;
    nvn_vk_spec_counts(&checks0, &mis0);
    nvn_vk_spec_pool_counts(&pool0, &unw0, &kept0);
    if (!rc && !nvn_vk_begin(&r))
        rc = 4;
    if (!rc && whi) {
        uint8_t fill[0x200];
        for (uint64_t a = wlo; a < whi; a++)
            fill[a - wlo] = spec_writer_byte(a - at);
        VK(vkCmdUpdateBuffer)(g.cb, (VkBuffer)pbuf, poff + (wlo - at), whi - wlo, fill);
        nvn_vk_barrier(g.cb);
    }
    if (!rc && gate) {
        nvn_vk_hold_next_submit(gate, 1);
        held = true;
    }
    if (!whi)
        nvn_vk_mark_write();
    else
        nvn_vk_mark_write_range(wlo, whi - wlo);
    if (!rc && !nvn_vk_submit(&r))
        rc = 6;
    uint64_t seq = nvn_vk_submitted();
    if (!rc && nvn_vk_spec_writer(storage, 256) != seq)
        rc = 7;
    uint64_t fin = nvn_vk_finished();
    VkSemaphoreSignalInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = gate, .value = 1 };
    if (mode == 3) {
        /* A program key taken without waiting that the check takes differently: the batch is not submitted. */
        char key[65];
        uint64_t len;
        if (!nvn_shader_key(mem, at, key, &len))
            memset(key, 'a', 64);
        key[64] = 0;
        key[0] = key[0] == 'b' ? 'c' : 'b';
        if (!rc && !nvn_vk_begin(&r))
            rc = 8;
        nvn_vk_barrier(g.cb);
        nvn_vk_spec_code(seq, mem, at, key);
        if (!rc && (nvn_vk_finished() != fin || nvn_vk_submit(&r) || nvn_vk_submitted() != seq || !g_recording ||
                    !nvn_vk_lost_text() || !strstr(nvn_vk_lost_text(), "RELIFT_NVN_SPEC_CODE")))
            rc = 9;
        uint64_t c1, m1;
        nvn_vk_spec_counts(&c1, &m1);
        if (!rc && (c1 != checks0 + 1 || m1 != mis0 + 1))
            rc = 10;
        nvn_vk_test_clear_lost();
    } else if (!rc) {
        /* Mode 4 (no RELIFT_NVN_POOL_TEX_DEVICE) waits for the writer at the read: it is let run first. */
        if (mode == 4 && held && VK(vkSignalSemaphore)(g.dev, &si) == VK_SUCCESS)
            held = false;
        /* The read: no wait for the writer, which the device has not run yet, but in mode 4. */
        if (!nvn_vk_refresh(&r, v))
            rc = 11;
        bool in_flight = false;
        for (uint32_t s = 0; s < NVN_SLOTS; s++)
            in_flight = in_flight || (pending[s].on && pending[s].seq == seq);
        if (!rc && mode != 4 && (nvn_vk_finished() != fin || !in_flight || spec.n != (pooled ? 0u : 1u)))
            rc = 12;
        if (!rc && mode == 4 && (in_flight || spec.n))
            rc = 12;
        /* Another guest thread writes the texture's second page after the draw: not the layer's write. */
        if (split) {
            bool was = nvn_watch_internal(false);
            nvn_st8(nvn_guest(mem), edge + 10, 0x77);
            nvn_watch_internal(was);
        }
        if (held && VK(vkSignalSemaphore)(g.dev, &si) == VK_SUCCESS)
            held = false;
        if (mode == 6) {
            /* The writer may have written the bytes the CPU wrote after the draw: the submit stops, naming it. */
            if (!rc && (nvn_vk_submit(&r) || !g_recording || !nvn_vk_lost_text() ||
                        !strstr(nvn_vk_lost_text(), "RELIFT_NVN_SPEC_KEY") ||
                        !strstr(nvn_vk_lost_text(), "cannot be told from the CPU's later write")))
                rc = 17;
            uint64_t c1, m1;
            nvn_vk_spec_counts(&c1, &m1);
            if (!rc && (c1 != checks0 + 1 || m1 != mis0 + 1))
                rc = 18;
            nvn_vk_test_clear_lost();
        } else {
            /* The image's texels, as the layer reads an image back: what a read after the writer's end and before
             * any later CPU write takes. */
            uint8_t *px = rc ? NULL : nvn_vk_read_rgba8(&r, v);
            if (!rc && !px)
                rc = 13;
            for (uint32_t i = 0; !rc && i < 256; i++) {
                uint64_t a = storage + i;
                uint8_t want = a >= wlo && a < whi ? spec_writer_byte(a - at) : (uint8_t)i;
                if (px[i] != want)
                    rc = 14;
            }
            free(px);
            uint64_t c1, m1, p1, u1, k1;
            nvn_vk_spec_counts(&c1, &m1);
            nvn_vk_spec_pool_counts(&p1, &u1, &k1);
            uint64_t arena = !pooled;
            if (!rc && (c1 != checks0 + arena || m1 != mis0 + (mode == 1 || mode == 5)))
                rc = 15;
            if (!rc && (p1 != pool0 + (mode == 2) || u1 != unw0 || k1 != kept0 + (mode == 5)))
                rc = 19;
        }
    }
    if (held)
        VK(vkSignalSemaphore)(g.dev, &si);
    nvn_vk_settle();
    if (gate)
        VK(vkDestroySemaphore)(g.dev, gate, NULL);
    spec_key_flag = key_was;
    spec_code_flag = code_was;
    pool_dev_flag = pool_was;
    nvn_unlock();
    return rc;
}

int nvn_vk_open_write_check(void)
{
    nvn_lock();
    int rc = 0;
    replay r;
    memset(&r, 0, sizeof r);
    if (!nvn_vk_settle() || !nvn_vk_begin(&r))
        rc = 1;
    /* The open batch writes [0x10004000, 0x10005000): a read beside it leaves the batch open, a read over it
     * submits the batch and waits for it. */
    nvn_vk_mark_write_range(0x10004000ull, 0x1000);
    if (!rc && (!nvn_vk_reading_guest(0x10005000ull, 0x100) || !g_recording))
        rc = 2;
    if (!rc && (!nvn_vk_reading_guest(0x10004ff0ull, 0x20) || g_recording || nvn_vk_finished() != nvn_vk_submitted()))
        rc = 3;
    nvn_vk_settle();
    nvn_unlock();
    return rc;
}

/**
 * @brief For nvn_vk_read_past_readback_check: records a batch that may write anywhere, ends it as a set's batch does
 * (its mirror readback deferred), and opens the next; the writer's number, or 0 when that did not hold.
 */
static uint64_t deferred_writer(replay *r)
{
    if (!nvn_vk_begin(r))
        return 0;
    nvn_vk_mark_write();
    g_chunk_submit = true;
    bool ok = nvn_vk_submit(r);
    g_chunk_submit = false;
    uint64_t writer = nvn_vk_submitted();
    if (!ok || g_recording || !g_readback_deferred || !nvn_vk_begin(r))
        return 0;
    return writer;
}

int nvn_vk_read_past_readback_check(uint64_t mirror, uint64_t other)
{
    nvn_lock();
    int rc = 0, was = read_past_flag;
    replay r;
    memset(&r, 0, sizeof r);
    for (int arm = 1; arm >= 0 && !rc; arm--) {
        read_past_flag = arm;
        uint64_t writer = nvn_vk_settle() ? deferred_writer(&r) : 0;
        if (!writer)
            rc = 1;
        /* a read of bytes in no mirror waits through the writer only (with the setting off, flushes all) */
        if (!rc && (!nvn_vk_reading_guest(other, 4) || nvn_vk_finished() < writer))
            rc = 2;
        if (!rc && arm && (!g_recording || !g_readback_deferred))
            rc = 3;
        if (!rc && !arm && (g_recording || g_readback_deferred))
            rc = 4;
        nvn_vk_settle();
        if (!arm)
            continue;
        /* an event signal on those bytes lands the readback first: the guest sees the writer's work done */
        if (!rc &&
            (!(writer = deferred_writer(&r)) || !event_settled(other, true) || g_recording || g_readback_deferred))
            rc = 5;
        nvn_vk_settle();
        /* so does a read of a mirror page */
        if (!rc && (!(writer = deferred_writer(&r)) || !nvn_vk_reading_guest(mirror, 4) || g_recording ||
                    g_readback_deferred))
            rc = 6;
        nvn_vk_settle();
    }
    read_past_flag = was;
    nvn_unlock();
    return rc;
}

int nvn_vk_chunk_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return -1;
    nvn_lock();
    nvn_vk_settle();
    staging a, out;
    if (!nvn_vk_staging_new(&a, 4096) || !nvn_vk_readback_new(&out, 4096)) {
        nvn_unlock();
        return 1;
    }
    memset(out.map, 0, 4096);
    replay r = { 0 };
    int rc = 0;
    uint64_t sub = nvn_vk_submitted();
    /* Chunk one fills a; the chunk submit ends it, chunk two copies a to out. The second reads what the first wrote, and each chunk is its own batch with its own timeline value. */
    nvn_vk_begin(&r);
    VK(vkCmdFillBuffer)(g.cb, a.buf, 0, 4096, 0x11223344u);
    nvn_vk_barrier(g.cb);
    uint64_t v1 = g.timeline_value;
    if (!nvn_vk_submit(&r) || g_recording || nvn_vk_submitted() != sub + 1)
        rc = 2;
    uint64_t v2 = g.timeline_value;
    if (!rc && g.timeline_ok && v2 != v1 + 1)
        rc = 3;
    if (!rc) {
        nvn_vk_begin(&r);
        VkBufferCopy bc = { 0, 0, 4096 };
        VK(vkCmdCopyBuffer)(g.cb, a.buf, out.buf, 1, &bc);
        nvn_vk_barrier(g.cb);
        if (!nvn_vk_submit(&r) || nvn_vk_submitted() != sub + 2)
            rc = 4;
    }
    /* A queue submit after the final chunk has nothing to hand over. It must leave that chunk in flight until
     * the guest waits for its sequence, at which point the copied bytes must be visible. */
    if (!rc && (!nvn_vk_submit(&r) || nvn_vk_submitted() != sub + 2 || nvn_vk_finished() >= sub + 2))
        rc = 7;
    if (!nvn_vk_settle_through(sub + 2) || nvn_vk_finished() != nvn_vk_submitted())
        rc = 5;
    if (!rc && (((uint32_t *)out.map)[0] != 0x11223344u || ((uint32_t *)out.map)[1023] != 0x11223344u))
        rc = 6;
    nvn_vk_staging_free(&a);
    nvn_vk_staging_free(&out);
    nvn_unlock();
    return rc;
}

static bool finish_queue_submit(replay *r, bool adjacent, uint64_t bytes)
{
    const uint64_t budget = 64 * 1024;
    if (adjacent && g_recording && bytes && bytes < budget - batch_bytes && !r->nsyncs && !g_readback_deferred &&
        !nvn_mirror_readback_pending() && landing_slot() < 0 && device_busy_now()) {
        batch_bytes += bytes;
        nvn_vk_end_rendering();
        cs_close();
        ubo_pay();
        nvn_vk_barrier(g.cb);
        return true;
    }
    return nvn_vk_submit(r);
}

int nvn_vk_chunk_idle_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok || !g.timeline_ok)
        return -1;
    nvn_lock();
    if (!done_buf.buf) {
        staging old;
        if (nvn_vk_readback_new(&old, 4 * NVN_SLOTS)) {
            memset(old.map, 0x40, 4 * NVN_SLOTS);
            nvn_vk_staging_free(&old);
        }
    }
    int rc = nvn_vk_settle() ? 0 : 1;
    if (!rc && device_busy_now())
        rc = 2;
    VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
    VkSemaphore gate = 0;
    if (!rc && VK(vkCreateSemaphore)(g.dev, &sci, NULL, &gate) != VK_SUCCESS)
        rc = 3;
    replay r = { 0 };
    if (!rc && !nvn_vk_begin(&r))
        rc = 4;
    if (!rc) {
        nvn_vk_barrier(g.cb);
        nvn_vk_hold_next_submit(gate, 1);
        if (!nvn_vk_submit(&r))
            rc = 5;
    }
    /* The held batch cannot run: the device has queued work, and a chunk that came due is not handed over. */
    if (!rc && !device_busy_now())
        rc = 6;
    if (!rc && nvn_vk_chunk_due(9000000, false, false, 300000, device_busy_now()))
        rc = 7;
    uint64_t held = nvn_vk_submitted();
    for (unsigned i = 0; !rc && i < 16; i++) {
        if (!nvn_vk_begin(&r)) {
            rc = 10;
            break;
        }
        nvn_vk_barrier(g.cb);
        if (!finish_queue_submit(&r, i != 15, 64) || nvn_vk_submitted() != held + (i == 15))
            rc = 11;
    }
    if (!rc && nvn_vk_finished() >= held)
        rc = 12;
    if (gate) {
        VkSemaphoreSignalInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = gate, .value = 1 };
        VK(vkSignalSemaphore)(g.dev, &si);
    }
    if (!nvn_vk_settle() && !rc)
        rc = 8;
    /* Once it ran, the device is idle and the chunk is due again. */
    if (!rc && (device_busy_now() || !nvn_vk_chunk_due(9000000, false, false, 300000, device_busy_now())))
        rc = 9;
    if (gate)
        VK(vkDestroySemaphore)(g.dev, gate, NULL);
    nvn_unlock();
    return rc;
}

/** @brief The second thread of nvn_vk_lock_poll_check: takes the lock while the first waits for a fence. */
static struct {
    pthread_t th;
    bool started;
    int took;
} lpc;

static void *lpc_main(void *arg)
{
    rl_thread_name("relift-lpc");
    (void)arg;
    __atomic_store_n(&lpc.took, nvn_vk_lock_poll_try() + 1, __ATOMIC_RELEASE);
    return NULL;
}

static void lpc_hook(void)
{
    if (lpc.started)
        return;
    lpc.started = pthread_create(&lpc.th, NULL, lpc_main, NULL) == 0;
    /* The first thread waits here, the lock let go, until the second took it (or 2 s passed: the check fails). */
    for (int i = 0; lpc.started && i < 2000 && !__atomic_load_n(&lpc.took, __ATOMIC_ACQUIRE); i++)
        rl_sleep_ns(1000000);
}

/** @brief One fill-then-copy pair of batches flushed with a replay's pump depth; the copy's first and last words. */
static int lpc_round(uint32_t out[2])
{
    staging a, o;
    if (!nvn_vk_staging_new(&a, 4096) || !nvn_vk_readback_new(&o, 4096))
        return 1;
    memset(o.map, 0, 4096);
    replay r = { 0 };
    t_pump.depth++;
    nvn_vk_begin(&r);
    VK(vkCmdFillBuffer)(g.cb, a.buf, 0, 4096, 0x5eedf00du);
    nvn_vk_barrier(g.cb);
    bool ok = nvn_vk_submit(&r);
    nvn_vk_begin(&r);
    VkBufferCopy bc = { 0, 0, 4096 };
    VK(vkCmdCopyBuffer)(g.cb, a.buf, o.buf, 1, &bc);
    nvn_vk_barrier(g.cb);
    ok = ok && nvn_vk_flush(&r);
    t_pump.depth--;
    out[0] = ((uint32_t *)o.map)[0];
    out[1] = ((uint32_t *)o.map)[1023];
    nvn_vk_staging_free(&a);
    nvn_vk_staging_free(&o);
    return ok ? 0 : 2;
}

int nvn_vk_lock_poll_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return -1;
    int was = lock_poll_cache;
    uint32_t locked[2], let_go[2];
    nvn_vk_lock_poll_force(0);
    nvn_lock();
    nvn_vk_settle();
    int rc = lpc_round(locked);
    nvn_unlock();
    /* The same work with the lock let go at the fence waits: a second thread takes the lock meanwhile. */
    uint64_t d0, q0, d1, q1;
    nvn_vk_lock_poll_counts(&d0, &q0);
    memset(&lpc, 0, sizeof lpc);
    nvn_vk_lock_poll_force(1);
    nvn_vk_lock_poll_hook = lpc_hook;
    nvn_lock();
    if (!rc)
        rc = lpc_round(let_go) ? 3 : 0;
    nvn_vk_lock_poll_hook = NULL;
    nvn_unlock();
    if (lpc.started)
        pthread_join(lpc.th, NULL);
    nvn_vk_lock_poll_counts(&d1, &q1);
    lock_poll_cache = was;
    if (!rc && (!lpc.started || lpc.took != 2))
        rc = 4; /* the second thread did not take the lock during the wait */
    if (!rc && (d1 == d0 || q1 != q0 + 1))
        rc = 5;
    if (!rc && (locked[0] != 0x5eedf00du || locked[1] != 0x5eedf00du || let_go[0] != locked[0] || let_go[1] != locked[1]))
        rc = 6;
    return rc;
}

/**
 * @brief How long a check waits for the host device before it gives up: only a guard against a hang, never a timing
 * margin (a check whose answer depends on a duration is wrong), so it is far above any load the tests meet.
 */
#define CHECK_GUARD_MS 300000
#define CHECK_GUARD_NS (120ll * 1000000000ll)

/** @brief Records a batch of n 64 MiB fills of big (long GPU work) and submits it; its fence, or NULL. */
static VkFence long_batch(replay *r, staging *big, uint32_t n, int writer)
{
    nvn_vk_begin(r);
    for (uint32_t i = 0; i < n; i++) {
        VK(vkCmdFillBuffer)(g.cb, big->buf, 0, big->size, i);
        nvn_vk_barrier(g.cb);
    }
    if (writer == 1)
        nvn_vk_mark_write();
    else if (writer == 2)
        nvn_vk_mark_write_range(0x10000000ull, 0x2000);
    VkFence f = g.fence;
    return nvn_vk_submit(r) ? f : NULL;
}

int nvn_vk_done_word_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return -1;
    nvn_lock();
    nvn_vk_settle();
    staging big, out;
    if (!nvn_vk_staging_new(&big, 64ull << 20) || !nvn_vk_readback_new(&out, 4096)) {
        nvn_unlock();
        return 1;
    }
    memset(out.map, 0, 4096);
    replay r = { 0 };
    nvn_vk_begin(&r);
    for (uint32_t i = 0; i < 64; i++) {
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, i);
        nvn_vk_barrier(g.cb);
    }
    VK(vkCmdFillBuffer)(g.cb, out.buf, 0, 4096, 0x5a5a5a5au);
    uint32_t s = g.slot;
    VkFence f = g.fence;
    int rc = nvn_vk_submit(&r) ? 0 : 2;
    bool seen_running = false, early = false;
    /* Until the fence signals the word only hints: Vulkan makes device writes visible to the host at a host wait, so
     * the word may say done before the batch's other writes are (MoltenVK shows it). Nothing reads results by the
     * word; it only picks a slot, and reuse waits for the fence. */
    for (int64_t t0 = now_ns(); !rc && VK(vkGetFenceStatus)(g.dev, f) == VK_NOT_READY;) {
        bool done = slot_done(s);
        uint32_t last = __atomic_load_n((const uint32_t *)(const void *)out.map + 1023, __ATOMIC_ACQUIRE);
        early |= done && last != 0x5a5a5a5au;
        seen_running |= !done;
        if (now_ns() - t0 > CHECK_GUARD_NS)
            rc = 4;
    }
    if (!rc && !slot_done(s))
        rc = 5; /* the fence signaled and the word still says running */
    if (!rc && !seen_running)
        printf("  done word: the batch finished before the first poll\n");
    if (early)
        printf("  done word: read done before the batch's last write was visible (allowed before the fence)\n");
    if (!nvn_vk_settle() && !rc)
        rc = 6;
    /* after the fence and a settle, the batch's writes are visible */
    if (!rc && __atomic_load_n((const uint32_t *)(const void *)out.map + 1023, __ATOMIC_ACQUIRE) != 0x5a5a5a5au)
        rc = 3;
    nvn_vk_staging_free(&big);
    nvn_vk_staging_free(&out);
    nvn_unlock();
    return rc;
}

/**
 * @brief A batch the GPU cannot finish until the host sets its event (hb.ev), so a check knows it is unfinished
 * however loaded the machine is. A timer thread sets the event at hb.deadline: 30 s after the submit (so a wait for
 by held_release_in.
 */
static struct {
    VkEvent ev;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool released;
    struct timespec deadline;
} hb = { NULL, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, false, { 0, 0 } };

/** @brief The held batch and its timer thread. */
typedef struct held_run {
    pthread_t timer;
    bool timing;
} held_run;

/** @brief Sets the held batch's event, once. */
static void held_release(void)
{
    pthread_mutex_lock(&hb.mu);
    if (!hb.released) {
        hb.released = true;
        VK(vkSetEvent)(g.dev, hb.ev);
    }
    pthread_cond_broadcast(&hb.cv);
    pthread_mutex_unlock(&hb.mu);
}

/** @brief Whether the held batch's event is set yet. */
static bool held_out(void)
{
    pthread_mutex_lock(&hb.mu);
    bool out = hb.released;
    pthread_mutex_unlock(&hb.mu);
    return out;
}

static void deadline_in(struct timespec *t, int64_t ms)
{
    clock_gettime(CLOCK_REALTIME, t);
    t->tv_sec += (time_t)(ms / 1000);
    t->tv_nsec += (long)(ms % 1000) * 1000000l;
    t->tv_sec += t->tv_nsec / 1000000000l;
    t->tv_nsec %= 1000000000l;
}

/** @brief The timer: sets the event at hb.deadline, which held_release_in may move. */
static void *held_timer(void *arg)
{
    rl_thread_name("relift-timer");
    (void)arg;
    pthread_mutex_lock(&hb.mu);
    while (!hb.released) {
        struct timespec now, dl = hb.deadline;
        clock_gettime(CLOCK_REALTIME, &now);
        if (now.tv_sec > dl.tv_sec || (now.tv_sec == dl.tv_sec && now.tv_nsec >= dl.tv_nsec))
            break;
        pthread_cond_timedwait(&hb.cv, &hb.mu, &dl);
    }
    pthread_mutex_unlock(&hb.mu);
    held_release();
    return NULL;
}

/**
 * @brief Has the timer set the held batch's event ms from now: for a step that must wait for the batch, which then
 * returns only once the event is set (held_out), never by a timing margin.
 */
static void held_release_in(int64_t ms)
{
    pthread_mutex_lock(&hb.mu);
    deadline_in(&hb.deadline, ms);
    pthread_cond_broadcast(&hb.cv);
    pthread_mutex_unlock(&hb.mu);
}

/**
 * @brief Starts recording a held batch: the batch waits on a host-set event first. The caller records what runs after
 * the wait and ends with held_submit.
 */
static bool held_begin(replay *r, held_run *h)
{
    h->timing = false;
    VkEventCreateInfo eci = { .sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO };
    hb.released = false;
    deadline_in(&hb.deadline, CHECK_GUARD_MS);
    if (VK(vkCreateEvent)(g.dev, &eci, NULL, &hb.ev) != VK_SUCCESS) {
        hb.ev = NULL;
        return false;
    }
    nvn_vk_begin(r);
    nvn_vk_command_note(); /* No recorder thunk for this test-only command. */
    VK(vkCmdWaitEvents)(g.cb, 1, &hb.ev, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, NULL, 0,
                        NULL, 0, NULL);
    return true;
}

/** @brief Submits the batch held_begin started (marked as long_batch's writer says); its fence, or NULL. */
static VkFence held_submit(replay *r, int writer, held_run *h)
{
    if (writer == 1)
        nvn_vk_mark_write();
    else if (writer == 2)
        nvn_vk_mark_write_range(0x10000000ull, 0x2000);
    else if (writer == 3)
        for (uint64_t i = 0; i < 4 * WRITE_RANGES; i++)
            nvn_vk_mark_write_range(0x20000000ull + i * 0x2000, 0x1000);
    VkFence f = g.fence;
    h->timing = pthread_create(&h->timer, NULL, held_timer, NULL) == 0;
    if (!h->timing)
        held_release();
    return nvn_vk_submit(r) && h->timing ? f : NULL;
}

/**
 * @brief Records and submits a held batch (marked as long_batch's writer says); its fence, or NULL. Only one is held
 * at a time; held_end lets it go.
 */
static VkFence held_batch(replay *r, int writer, held_run *h)
{
    return held_begin(r, h) ? held_submit(r, writer, h) : NULL;
}

/** @brief Lets the held batch go and waits for its timer; the caller settles before the event is destroyed. */
static void held_end(held_run *h)
{
    held_release();
    if (h->timing)
        pthread_join(h->timer, NULL);
    h->timing = false;
}

/** @brief Destroys the held batch's event once no batch waits on it (after a settle). */
static void held_free(void)
{
    if (hb.ev)
        VK(vkDestroyEvent)(g.dev, hb.ev, NULL);
    hb.ev = NULL;
}

int nvn_vk_async_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return -1;
    nvn_lock();
    staging out;
    int rc = 0;
    if (!nvn_vk_readback_new(&out, 4096)) {
        nvn_unlock();
        return 1;
    }
    memset(out.map, 0, 4096);
    replay r = { 0 };
    held_run h;
    uint64_t before = nvn_vk_finished();
    /* The batch is held on the GPU until the check lets it go, so the device is unfinished when the submit returns
     * however slowly the host runs. */
    VkFence f = NULL;
    if (!held_begin(&r, &h)) {
        rc = 2;
    } else {
        VK(vkCmdFillBuffer)(g.cb, out.buf, 0, 4096, 0x5a5a5a5au);
        nvn_vk_barrier(g.cb);
        f = held_submit(&r, 0, &h);
        if (!f)
            rc = 2;
        else if (held_out() || VK(vkGetFenceStatus)(g.dev, f) != VK_NOT_READY || nvn_vk_finished() != before)
            rc = 3;
    }
    if (f)
        held_end(&h);
    if (!rc && (!nvn_vk_settle() || nvn_vk_finished() != nvn_vk_submitted()))
        rc = 4;
    else if (!rc && ((uint32_t *)out.map)[1023] != 0x5a5a5a5au)
        rc = 5;
    held_free();
    nvn_vk_staging_free(&out);
    nvn_unlock();
    return rc;
}

/** @brief The guest timeline's value now. */
static uint64_t tl_value(void)
{
    uint64_t v = 0;
    VK(vkGetSemaphoreCounterValue)(g.dev, g.timeline, &v);
    return v;
}

int nvn_vk_timeline_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok || !g.timeline_ok)
        return -1;
    for (int64_t t0 = now_ns(); __atomic_load_n(&tl.found, __ATOMIC_ACQUIRE) == TL_UNKNOWN;)
        if (now_ns() - t0 > CHECK_GUARD_NS)
            return 1;
    int found = __atomic_load_n(&tl.found, __ATOMIC_ACQUIRE);
    printf("  timeline probe: %s, the second signal returned in %.3f ms\n", found == TL_GPU ? "GPU signals" : "host signals",
           (double)tl.probe_ns / 1e6);
    if (found != TL_GPU && tl_driver_mode() != TL_HOST && !getenv("RELIFT_NVN_TIMELINE_SIGNAL"))
        return 2; /* this PC's device signals timelines without waiting for the GPU */
    nvn_lock();
    nvn_vk_settle();
    int saved_mode = tl.mode, saved_found = tl.found;
    __atomic_store_n(&tl.found, TL_HOST, __ATOMIC_RELEASE);
    __atomic_store_n(&tl.mode, TL_HOST, __ATOMIC_RELEASE);
    staging big;
    bool made = nvn_vk_staging_new(&big, 64ull << 20);
    int rc = made ? 0 : 3;
    replay r = { 0 };
    VkFence a = rc ? NULL : long_batch(&r, &big, 64, 0);
    uint64_t va = g.timeline_value;
    if (!rc && (!a || !g.timeline_host))
        rc = 4;
    /* A short batch behind it: its submit returns while a runs. */
    if (!rc) {
        nvn_vk_begin(&r);
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, 4096, 7);
        if (!nvn_vk_submit(&r))
            rc = 5;
    }
    uint64_t vb = g.timeline_value;
    bool seen_running = false;
    /* Until a's fence signals, the timeline stays below a's value (the fence is read first). */
    for (int64_t t0 = now_ns(); !rc && VK(vkGetFenceStatus)(g.dev, a) == VK_NOT_READY;) {
        uint64_t now = tl_value();
        if (VK(vkGetFenceStatus)(g.dev, a) == VK_NOT_READY && now >= va)
            rc = 6;
        seen_running = true;
        if (now_ns() - t0 > CHECK_GUARD_NS)
            rc = 7;
    }
    if (!rc && !seen_running)
        printf("  timeline: the long batch finished before the first poll\n");
    /* Then the host reaches both values. */
    VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                               .pSemaphores = &g.timeline, .pValues = &vb };
    if (!rc && rl_vkdev_result(VK(vkWaitSemaphores)(g.dev, &wi, CHECK_GUARD_NS)) != VK_SUCCESS)
        rc = 8;
    /* The move to GPU signals: not while a host signal is still to come, then in order. */
    if (!rc) {
        VkFence c = long_batch(&r, &big, 16, 0);
        uint64_t vc = g.timeline_value;
        __atomic_store_n(&tl.found, TL_GPU, __ATOMIC_RELEASE);
        bool moved = tl_gpu();
        if (!c || (moved && tl_value() < vc))
            rc = 9;
    }
    if (!rc && !nvn_vk_settle())
        rc = 10;
    if (!rc && (!tl_gpu() || tl.mode != TL_GPU))
        rc = 11;
    uint64_t before = rc ? 0 : g.timeline_value;
    if (!rc) {
        nvn_vk_begin(&r);
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, 4096, 8);
        if (!nvn_vk_submit(&r) || g.timeline_host || g.timeline_value != before + 1)
            rc = 12;
    }
    if (!nvn_vk_settle() && !rc)
        rc = 13;
    /* The batch's fence and its GPU timeline signal are two signal operations of one submit: a fence wait that
     * returned does not make the counter's new value visible to the host at that instant (lavapipe under load showed
     * the counter one behind in 35 of 200 runs). Wait for the value, bounded; then it must be exactly the last signal, never past it. */
    if (!rc) {
        uint64_t want = g.timeline_value;
        VkSemaphoreWaitInfo last = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                                     .pSemaphores = &g.timeline, .pValues = &want };
        uint64_t got = rl_vkdev_result(VK(vkWaitSemaphores)(g.dev, &last, CHECK_GUARD_NS)) == VK_SUCCESS ? tl_value() : 0;
        if (got != want) {
            printf("  timeline: %llu after the last signal, which was %llu\n", (unsigned long long)got,
                   (unsigned long long)want);
            rc = 14;
        }
    }
    if (made)
        nvn_vk_staging_free(&big);
    __atomic_store_n(&tl.found, saved_found, __ATOMIC_RELEASE);
    __atomic_store_n(&tl.mode, saved_mode, __ATOMIC_RELEASE);
    nvn_unlock();
    return rc;
}

int nvn_vk_grow_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return -1;
    nvn_lock();
    nvn_vk_settle();
    staging big;
    if (!nvn_vk_staging_new(&big, 1ull << 20)) {
        nvn_unlock();
        return 1;
    }
    replay r = { 0 };
    uint32_t before = g.slots_made;
    held_run h;
    /* The first batch is held on the GPU until the host lets it go, so it is unfinished through every submit. */
    VkFence a = held_batch(&r, 0, &h);
    int rc = a ? 0 : 2;
    for (uint32_t i = 0; !rc && i < 5; i++) {
        nvn_vk_begin(&r);
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, 4096, i);
        nvn_vk_barrier(g.cb);
        if (!nvn_vk_submit(&r))
            rc = 3;
    }
    if (!rc && (held_out() || VK(vkGetFenceStatus)(g.dev, a) != VK_NOT_READY))
        rc = 4; /* a submit waited for the held batch (only the 30 s timer lets it go before this) */
    if (!rc && g.slots_made < 6 && g.slots_made <= before)
        rc = 5; /* no slot was made for the batches behind it */
    held_end(&h);
    if (!nvn_vk_settle() && !rc)
        rc = 6;
    held_free();
    nvn_vk_staging_free(&big);
    nvn_unlock();
    return rc;
}

static bool nvn_pending_check(uint64_t at) { return nvn_vk_pending_write(at, 0x20); }

/** @brief For nvn_vk_ring_check: the write set keeps ranges sorted and merged where they touch, in any order of noting. */
static int write_set_check(void)
{
    write_set saved = g_writes;
    g_writes = (write_set){ 0 };
    int rc = 0;
    /* Out of order, then one that bridges two, one that touches the end of another and one inside another. */
    nvn_vk_mark_write_range(0x5000, 0x100);
    nvn_vk_mark_write_range(0x1000, 0x100);
    nvn_vk_mark_write_range(0x3000, 0x100);
    if (g_writes.n != 3 || g_writes.lo[0] != 0x1000 || g_writes.lo[1] != 0x3000 || g_writes.lo[2] != 0x5000)
        rc = 1;
    nvn_vk_mark_write_range(0x1100, 0x80);
    nvn_vk_mark_write_range(0x3040, 0x10);
    if (!rc && (g_writes.n != 3 || g_writes.hi[0] != 0x1180 || g_writes.hi[1] != 0x3100))
        rc = 2;
    nvn_vk_mark_write_range(0x3100, 0x1f00);
    if (!rc && (g_writes.n != 2 || g_writes.lo[1] != 0x3000 || g_writes.hi[1] != 0x5100))
        rc = 3;
    /* Reads: inside, in a gap, just before the first, ending where one starts, starting where one ends, past the last. */
    if (!rc && (!writes_into(&g_writes, 0x1050, 0x1060) || writes_into(&g_writes, 0x2000, 0x2fff) ||
                writes_into(&g_writes, 0x800, 0x1000) || writes_into(&g_writes, 0x1180, 0x3000) ||
                !writes_into(&g_writes, 0x1000, 0x1001) || !writes_into(&g_writes, 0x1fff, 0x3001) ||
                !writes_into(&g_writes, 0x50ff, 0x6000) || writes_into(&g_writes, 0x5100, 0x6000)))
        rc = 4;
    /* A program's store ranges at a c[0] base plus a c[1] word are all the batch writes: a read beside them does not wait. */
    nvn_iface_rec recs[2] = { { NVN_IFACE_GLOBAL_STORE, 0, NVN_UNMARKED_ADDRESS, 1 },
                              { NVN_IFACE_STORE_RANGE, 0x90u | 1u << 16, 8, (uint16_t)-0xf | 0x47u << 16 } };
    nvn_module m = { .global_store = true, .store_ranged = true, .recs = recs, .nrecs = 2 };
    uint8_t c0[0x100] = { 0 }, c1[0x10] = { 0 };
    uint64_t base = 0x70000, add = 0x200, lo, hi;
    memcpy(c0 + 0x90, &base, 8);
    memcpy(c1 + 8, &add, 8);
    free(g_writes.lo);
    free(g_writes.hi);
    g_writes = (write_set){ 0 };
    if (!rc && nvn_store_ranges(&m, c0, sizeof c0, c1, sizeof c1, NULL, &lo, &hi, 1) != 1)
        rc = 5;
    if (!rc)
        nvn_vk_mark_write_range(lo, hi - lo);
    if (!rc && (g_writes.all || g_writes.n != 1 || g_writes.lo[0] != 0x701f4 || g_writes.hi[0] != 0x70248 ||
                !writes_into(&g_writes, 0x70200, 0x70204) || writes_into(&g_writes, 0x70248, 0x70300) ||
                writes_into(&g_writes, 0x70000, 0x701f4)))
        rc = 6;
    /* Ranges from c[1] words a batch in flight may write: the set writes only them once no other batch may write the
     * words and they hold the bytes read; while one may, or once the words differ, it writes anywhere. */
    free(g_writes.lo);
    free(g_writes.hi);
    g_writes = (write_set){ 0 };
    static uint8_t words[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    test_words = words;
    verify_mem = test_word_bytes;
    __typeof__(pending) psaved;
    memcpy(psaved, pending, sizeof pending);
    for (uint32_t s = 0; s < NVN_SLOTS; s++)
        pending[s].on = false;
    uint64_t vlo = 0x80000, vhi = 0x80040;
    if (!rc && !nvn_vk_mark_write_verified(&vlo, &vhi, 1, 0x9000, 8, words, 0))
        rc = 7;
    if (!rc && (writes_into(&g_writes, 0x70000, 0x70004) || !writes_into(&g_writes, 0x80010, 0x80014)))
        rc = 8;
    pending[0].on = true;
    pending[0].seq = 41;
    pending[0].w = (write_set){ .all = true };
    if (!rc && (!writes_into(&g_writes, 0x70000, 0x70004) || ws_holder(&g_writes) != 41))
        rc = 9;
    pending[0].on = false;
    words[3] ^= 0xff;
    if (!rc && !writes_into(&g_writes, 0x70000, 0x70004))
        rc = 10;
    words[3] ^= 0xff;
    if (!rc && (nvn_vk_mark_write_verified(&vlo, &vhi, 1, 0x80020, 8, words, 0) ||
                writes_into(&g_writes, 0x70000, 0x70004)))
        rc = 11;
    /* A chain: a second dispatch's words outside the first's ranges, in the same batch; then the first batch in
     * flight, its words verified, holding the words of the next batch's dispatch only through its ranges. */
    uint64_t v2lo = 0xa0000, v2hi = 0xa0010;
    if (!rc && (!nvn_vk_mark_write_verified(&v2lo, &v2hi, 1, 0x9004, 4, words + 4, 0) ||
                writes_into(&g_writes, 0x70000, 0x70004) || !writes_into(&g_writes, 0xa0000, 0xa0004)))
        rc = 12;
    pending[1].on = true;
    pending[1].seq = 42;
    pending[1].w = g_writes;
    g_writes = (write_set){ 0 };
    uint64_t v3lo = 0xb0000, v3hi = 0xb0010;
    if (!rc && (!nvn_vk_mark_write_verified(&v3lo, &v3hi, 1, 0x9000, 4, words, 0) ||
                writes_into(&g_writes, 0x70000, 0x70004) || ws_holder(&g_writes) != 0))
        rc = 13;
    free(pending[1].w.lo);
    free(pending[1].w.hi);
    pending[1].w = (write_set){ 0 };
    memcpy(pending, psaved, sizeof pending);
    verify_mem = verify_bytes;
    free(g_writes.lo);
    free(g_writes.hi);
    g_writes = saved;
    return rc ? 30 + rc : 0;
}

int nvn_vk_ring_check(void)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok)
        return -1;
    nvn_lock();
    staging big, out;
    int rc = write_set_check();
    if (rc) {
        nvn_unlock();
        return rc;
    }
    if (!nvn_vk_staging_new(&big, 64ull << 20) || !nvn_vk_readback_new(&out, 4096)) {
        nvn_unlock();
        return 1;
    }
    memset(out.map, 0, 4096);
    replay r = { 0 };
    held_run h;
    /* Each long batch is held on the GPU by a host-set event: unfinished until the check lets it go (held_end), or
     * until a step that must wait for it has it let go during that wait (held_release_in), so no step needs a timing
     * margin. A step that wrongly waits for a held batch fails when the 30 s timer lets it go. */
    VkFence a = held_batch(&r, 0, &h), b = NULL;
    if (!a)
        rc = 2;
    /* The batches after a go into the other slots; none waits for a while a slot is free. The last one fills the
     * ring, so the next recording needs a's slot: a is let go during that wait. */
    for (uint32_t i = 1; !rc && i < NVN_SLOTS; i++) {
        if (i == NVN_SLOTS - 1) {
            if (held_out() || VK(vkGetFenceStatus)(g.dev, a) != VK_NOT_READY)
                rc = 3;
            held_release_in(20);
        }
        nvn_vk_begin(&r);
        VK(vkCmdFillBuffer)(g.cb, out.buf, 0, 4096, 0x11111111u);
        nvn_vk_barrier(g.cb);
        b = g.fence;
        if (!rc && !nvn_vk_submit(&r))
            rc = 4;
    }
    held_end(&h);
    if (!rc && (!nvn_vk_settle() || VK(vkGetFenceStatus)(g.dev, b) != VK_SUCCESS || ((uint32_t *)out.map)[1023] != 0x11111111u))
        rc = 6;
    held_free();
    /* A batch that writes no guest memory: a wait on writers does not wait for it. */
    VkFence c = rc ? NULL : held_batch(&r, 0, &h);
    if (!rc && (!c || !nvn_vk_settle_writers() || held_out() || VK(vkGetFenceStatus)(g.dev, c) != VK_NOT_READY))
        rc = 7;
    if (c)
        held_end(&h);
    if (!rc && !nvn_vk_settle())
        rc = 8;
    held_free();
    /* One that may write anywhere: the wait on writers waits for it, so it returns only after its event is set. */
    VkFence w = rc ? NULL : held_batch(&r, 1, &h);
    if (w)
        held_release_in(20);
    if (!rc && (!w || !nvn_vk_settle_writers() || !held_out() || VK(vkGetFenceStatus)(g.dev, w) != VK_SUCCESS))
        rc = 9;
    if (w)
        held_end(&h);
    nvn_vk_settle();
    held_free();
    /* One that writes a known range: not waited for by the wait on writers nor by a read beside the range; waited
     * for by a read that overlaps it. */
    VkFence q = rc ? NULL : held_batch(&r, 2, &h);
    if (!rc && (!q || !nvn_vk_settle_writers() || held_out() || VK(vkGetFenceStatus)(g.dev, q) != VK_NOT_READY))
        rc = 10;
    if (!rc && (!nvn_vk_reading_guest(0x10002000ull, 0x1000) || held_out() || VK(vkGetFenceStatus)(g.dev, q) != VK_NOT_READY))
        rc = 11;
    if (!rc)
        held_release_in(20);
    if (!rc && (!nvn_pending_check(0x10001ff0ull) || !nvn_vk_reading_guest(0x10001ff0ull, 0x20) || !held_out() ||
                VK(vkGetFenceStatus)(g.dev, q) != VK_SUCCESS))
        rc = 12;
    if (q)
        held_end(&h);
    nvn_vk_settle();
    held_free();
    /* RELIFT_NVN_BOUND: a read that overlaps the pending writer's range does not wait for it, and counts as skipped. */
    {
        int was = bound_flag;
        bound_flag = 1;
        uint64_t skipped = nvn_vk_bound_skipped();
        VkFence bq = rc ? NULL : held_batch(&r, 2, &h);
        if (!rc && (!bq || !nvn_pending_check(0x10001ff0ull) || !nvn_vk_reading_guest(0x10001ff0ull, 0x20) ||
                    held_out() || VK(vkGetFenceStatus)(g.dev, bq) != VK_NOT_READY ||
                    nvn_vk_bound_skipped() != skipped + 1))
            rc = 21;
        bound_flag = was;
        if (bq)
            held_end(&h);
        nvn_vk_settle();
        held_free();
    }
    /* One that writes more ranges than the first arrays hold: still known by its ranges, so neither the wait on
     * writers nor a read between two of them waits for it, and a read of the last one does. */
    VkFence m = rc ? NULL : held_batch(&r, 3, &h);
    uint64_t last = 0x20000000ull + (4 * WRITE_RANGES - 1) * 0x2000;
    if (!rc && (!m || !nvn_vk_settle_writers() || !nvn_vk_reading_guest(last - 0x1000, 0x1000) || held_out() ||
                VK(vkGetFenceStatus)(g.dev, m) != VK_NOT_READY))
        rc = 17;
    if (!rc)
        held_release_in(20);
    if (!rc && (!nvn_pending_check(last) || !nvn_vk_reading_guest(last, 0x10) || !held_out() ||
                VK(vkGetFenceStatus)(g.dev, m) != VK_SUCCESS))
        rc = 18;
    if (m)
        held_end(&h);
    nvn_vk_settle();
    held_free();
    /* A writer of a range, then a later batch held on the GPU that writes nothing: a read of the range waits through
     * the writer only, so it returns while the later batch is still held (unless RELIFT_NVN_WAIT_ALL=1). */
    if (!rc) {
        nvn_vk_begin(&r);
        VK(vkCmdFillBuffer)(g.cb, out.buf, 0, 4096, 0x22222222u);
        nvn_vk_barrier(g.cb);
        nvn_vk_mark_write_range(0x30000000ull, 0x1000);
        if (!nvn_vk_submit(&r))
            rc = 19;
    }
    VkFence k = rc ? NULL : held_batch(&r, 0, &h);
    if (!rc && wait_all_on())
        held_release_in(20);
    if (!rc && (!k || !nvn_vk_reading_guest(0x30000800ull, 0x10) || held_out() != wait_all_on() ||
                (VK(vkGetFenceStatus)(g.dev, k) == VK_NOT_READY) == wait_all_on() || ((uint32_t *)out.map)[0] != 0x22222222u))
        rc = 20;
    if (k)
        held_end(&h);
    nvn_vk_settle();
    held_free();
    if (!rc && !nvn_vk_settle())
        rc = 13;
    if (!rc) {
        staging x, y;
        if (!nvn_vk_staging_new(&x, 4096) || !nvn_vk_readback_new(&y, 4096)) {
            rc = 14;
        } else {
            memset(y.map, 0, 4096);
            nvn_gfx gst;
            memset(&gst, 0, sizeof gst);
            replay q2 = { .mem = r.mem, .st = &gst };
            long_batch(&q2, &big, 16, 0);
            nvn_vk_begin(&q2);
            VK(vkCmdFillBuffer)(g.cb, x.buf, 0, 4096, 0x7e7e7e7eu);
            if (nvn_counters_stamp_check(&q2) != RL_OK || !nvn_vk_submit(&q2))
                rc = 15;
            nvn_vk_begin(&q2);
            VkBufferCopy bc = { 0, 0, 4096 };
            VK(vkCmdCopyBuffer)(g.cb, x.buf, y.buf, 1, &bc);
            nvn_vk_barrier(g.cb);
            if (!rc && (!nvn_vk_flush(&q2) || ((uint32_t *)y.map)[1023] != 0x7e7e7e7eu))
                rc = 16;
            nvn_vk_staging_free(&x);
            nvn_vk_staging_free(&y);
        }
    }
    nvn_vk_settle();
    nvn_vk_staging_free(&big);
    nvn_vk_staging_free(&out);
    nvn_unlock();
    return rc;
}

int nvn_vk_stage(replay *r, int (*stage)(replay *r, void *arg), void *arg, const char *what)
{
    if (rc_cur) {
        /* a thread preparing a range stages into its own upload window when the mirrors' sync would do nothing (the
         * replay thread's last sync is current); a stage that needs a flush fails the range there (nvn_vk_flush) */
        if (!nvn_mirror_sync_idle())
            return nvn_vk_range_fail("a staged transfer with a mirror sync to make");
        return stage(r, arg);
    }
    if (nvn_mirror_any())
        nvn_vk_range_hazard(NVN_HZ_MIRROR);
    if (!nvn_mirror_sync(r, true))
        return nvn_vk_stop(r, "the host device failed to bring a memory pool up to date for %s: %s", what,
                           nvn_mirror_failure());
    for (int pass = 0; pass < 2; pass++) {
        uint64_t before = g.flushes;
        int rc = stage(r, arg);
        if (rc != RL_OK || g.flushes == before)
            return rc;
    }
    return nvn_vk_stop(r, "the data of %s does not fit one batch of the upload arena and descriptor pool", what);
}

/** @brief The listed images the GPU has written (vimg.written_at), which nvn_vk_unsaved_over searches. */
static struct {
    vimg **v;
    /** @brief Each listed image's storage range, in step with v: the search reads these, not the images, so a scan over
     * thousands of listed images stays in the cache. */
    struct {
        uint64_t lo, hi;
    } *range;
    uint32_t n, cap;
    /** @brief Counts changes to the list, and RELIFT_NVN_WRITTEN_INDEX's list positions sorted by range start for
     * the count it was made at (one more than gen), with the longest range. */
    uint64_t gen, by_lo_gen, longest;
    uint32_t *by_lo, by_lo_cap;
} gpu_written;

/**
 * @brief The 2 MiB regions any image the GPU wrote has covered since the start, one bit each (the address space folded
 * onto the bitmap; set under nvn_lock, never cleared, read without it): a range none of whose regions is set holds no
 * such image, so nvn_vk_arm_aliases has nothing to arm there.
 */
#define WRITTEN_REGION_SHIFT 21u
#define WRITTEN_REGION_WORDS 4096u
static uint64_t written_regions[WRITTEN_REGION_WORDS];

static void unlist_written(vimg *v);

bool nvn_vk_rate_convert(uint64_t gpu, uint32_t bytes, const uint8_t lut[16])
{
    static VkPipeline pipe;
    static VkPipelineLayout layout;
    uint32_t pc[7] = { (uint32_t)gpu, (uint32_t)(gpu >> 32), (bytes + 3) / 4 };
    memcpy(pc + 3, lut, 16);
    if (!pipe) {
        VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc };
        VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                          .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
        if (!layout && VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &layout) != VK_SUCCESS)
            return false;
        VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                        .codeSize = sizeof nvn_rate_spv, .pCode = nvn_rate_spv };
        VkShaderModule mod;
        if (VK(vkCreateShaderModule)(g.dev, &mi, NULL, &mod) != VK_SUCCESS)
            return false;
        VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                           .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                      .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main" },
                                           .layout = layout };
        VkResult rc = VK(vkCreateComputePipelines)(g.dev, NULL, 1, &ci, NULL, &pipe);
        VK(vkDestroyShaderModule)(g.dev, mod, NULL);
        if (rc != VK_SUCCESS)
            return false;
    }
    nvn_vk_barrier(g.cb);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    nvn_cmd_push(layout, VK_SHADER_STAGE_COMPUTE_BIT, sizeof pc, pc);
    VK(vkCmdDispatch)(g.cb, (pc[2] + 63) / 64, 1, 1);
    nvn_vk_barrier(g.cb);
    return true;
}

/** @brief A separate attachment: the source remains readable by guest programs as palette indices. */
struct rate_copy {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    staging words;
    uint64_t gpu, written, hash;
    uint8_t lut[16];
    bool valid;
};

static void rate_free(struct rate_copy *c)
{
    if (!c)
        return;
    nvn_vk_staging_free(&c->words);
    if (c->view)
        VK(vkDestroyImageView)(g.dev, c->view, NULL);
    if (c->image)
        VK(vkDestroyImage)(g.dev, c->image, NULL);
    if (c->memory)
        VK(vkFreeMemory)(g.dev, c->memory, NULL);
    free(c);
}

static struct rate_copy *rate_new(uint32_t w, uint32_t h)
{
    struct rate_copy *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8_UINT,
                             .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = SHADING_RATE_USAGE | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    if (VK(vkCreateImage)(g.dev, &ci, NULL, &c->image) != VK_SUCCESS)
        goto fail;
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, c->image, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = req.size, .memoryTypeIndex = (uint32_t)t };
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = c->image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8_UINT,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &ai, NULL, &c->memory) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, c->image, c->memory, 0) != VK_SUCCESS ||
        VK(vkCreateImageView)(g.dev, &vi, NULL, &c->view) != VK_SUCCESS)
        goto fail;
    staging words;
    if (!nvn_vk_xfb_scratch_new(&words, (w * h + 3u) & ~3u, &c->gpu))
        goto fail;
    c->words = words;
    return c;
fail:
    rate_free(c);
    return NULL;
}

VkImageView nvn_vk_rate_attachment(replay *r, vimg *v, const uint8_t lut[16])
{
    uint32_t w = v->d.width, h = v->d.height;
    if (v->format != VK_FORMAT_R8_UINT || v->d.target != 1 || nvn_vk_sample_bits(&v->d) != VK_SAMPLE_COUNT_1_BIT ||
        !w || !h || (uint64_t)w * h > 65535u * 256u)
        return NULL;
    if (!v->rate_copy && !(v->rate_copy = rate_new(w, h)))
        return NULL;
    struct rate_copy *c = v->rate_copy;
    if (c->valid && !v->hash_unknown && c->written == v->written && c->hash == v->hash && !memcmp(lut, c->lut, 16))
        return c->view;
    if (!nvn_vk_begin(r))
        return NULL;
    c->valid = false;
    nvn_vk_barrier(g.cb);
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .image = c->image,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, NULL, 0, NULL, 1, &ib);
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, c->words.buf, 1, &region);
    if (!nvn_vk_rate_convert(c->gpu, w * h, lut))
        return NULL;
    VK(vkCmdCopyBufferToImage)(g.cb, c->words.buf, c->image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    nvn_vk_barrier(g.cb);
    memcpy(c->lut, lut, 16);
    c->written = v->written;
    c->hash = v->hash;
    c->valid = !v->hash_unknown;
    return c->view;
}

VkImageView nvn_vk_rate_view(vimg *v)
{
    if (v->rate_view || v->format != VK_FORMAT_R8_UINT || !(v->usage & SHADING_RATE_USAGE))
        return v->rate_view;
    VkImageViewCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = v->image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R8_UINT,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (VK(vkCreateImageView)(g.dev, &ci, NULL, &v->rate_view) != VK_SUCCESS)
        v->rate_view = NULL;
    return v->rate_view;
}

/** @brief The device memory bound to the host images that exist, in bytes (images_report). */
static uint64_t image_bytes_live;
/** @brief Of image_bytes_live, the bytes in system memory (vimg.sysmem). */
static uint64_t image_bytes_sysmem;
/** @brief Host images retired because a newer image took over their storage (nvn_vk_retire_superseded), and their memory. */
static uint64_t superseded_images, superseded_bytes;

#define REUSE_IMAGES 32u
#define REUSE_BYTES (64ull << 20)
#define REUSE_PRESENTS 8u

static struct reusable_image {
    VkImageCreateInfo ci;
    VkImage image;
    VkDeviceMemory memory;
    VkDeviceSize size;
    uint64_t present;
    uint32_t type;
} reusable[REUSE_IMAGES];
static uint32_t nreusable;
static VkDeviceSize reusable_bytes;

static struct reusable_image reuse_remove(uint32_t i)
{
    struct reusable_image entry = reusable[i];
    --nreusable;
    memmove(reusable + i, reusable + i + 1, (nreusable - i) * sizeof *reusable);
    reusable_bytes -= entry.size;
    return entry;
}

static void reuse_release_oldest(void)
{
    struct reusable_image entry = reuse_remove(0);
    VK(vkDestroyImage)(g.dev, entry.image, NULL);
    VK(vkFreeMemory)(g.dev, entry.memory, NULL);
}

static bool reuse_matches(const VkImageCreateInfo *a, const VkImageCreateInfo *b)
{
    return a->flags == b->flags && a->imageType == b->imageType && a->format == b->format &&
           a->extent.width == b->extent.width && a->extent.height == b->extent.height &&
           a->extent.depth == b->extent.depth && a->mipLevels == b->mipLevels && a->arrayLayers == b->arrayLayers &&
           a->samples == b->samples && a->tiling == b->tiling && a->usage == b->usage &&
           a->sharingMode == b->sharingMode && a->initialLayout == b->initialLayout;
}

static bool reuse_eligible(const VkImageCreateInfo *ci)
{
    return !ci->pNext && ci->samples == VK_SAMPLE_COUNT_1_BIT && ci->sharingMode == VK_SHARING_MODE_EXCLUSIVE &&
           !ci->queueFamilyIndexCount && ci->initialLayout == VK_IMAGE_LAYOUT_UNDEFINED;
}

static bool reuse_take(vimg *v, const VkImageCreateInfo *ci)
{
    if (!nreusable || !reuse_eligible(ci) || !g.fns.f[VKG_vkGetDeviceImageMemoryRequirements])
        return false;
    for (uint32_t i = nreusable; i-- > 0;) {
        if (!reuse_matches(ci, &reusable[i].ci))
            continue;
        VkDeviceImageMemoryRequirements query = { .sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS,
                                                   .pCreateInfo = ci };
        VkMemoryRequirements2 req = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
        VK(vkGetDeviceImageMemoryRequirements)(g.dev, &query, &req);
        int32_t type = nvn_vk_mem_type(req.memoryRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type < 0 || (uint32_t)type != reusable[i].type || req.memoryRequirements.size != reusable[i].size)
            continue;
        struct reusable_image entry = reuse_remove(i);
        v->image = entry.image;
        v->memory = entry.memory;
        v->memory_size = entry.size;
        v->reuse_type = v->memory_type = type;
        return true;
    }
    return false;
}

static bool reuse_put(const vimg *v)
{
    if (!g.fns.f[VKG_vkGetDeviceImageMemoryRequirements] || !v->image || !v->memory || !v->memory_size ||
        v->memory_size > REUSE_BYTES || v->sysmem || v->reuse_type < 0 || v->decoded ||
        v->aspect != VK_IMAGE_ASPECT_COLOR_BIT || !reuse_eligible(&v->ci))
        return false;
    while (nreusable == REUSE_IMAGES || reusable_bytes > REUSE_BYTES - v->memory_size)
        reuse_release_oldest();
    reusable[nreusable++] = (struct reusable_image){ v->ci, v->image, v->memory, v->memory_size, g.presents,
                                                      (uint32_t)v->reuse_type };
    reusable_bytes += v->memory_size;
    return true;
}

static void image_free(vimg *v, bool retired)
{
    unlist_written(v);
    rate_free(v->rate_copy);
    if (v->rate_view)
        VK(vkDestroyImageView)(g.dev, v->rate_view, NULL);
    for (uint32_t i = 0; i < 7; i++)
        if (v->views[i])
            VK(vkDestroyImageView)(g.dev, v->views[i], NULL);
    for (uint32_t i = 0; i < v->nsub; i++)
        VK(vkDestroyImageView)(g.dev, v->sub[i].view, NULL);
    for (uint32_t i = 0; i < v->nkept; i++)
        VK(vkDestroyImageView)(g.dev, v->kept[i].view, NULL);
    free(v->kept);
    nvn_msaa_free(v);
    nvn_untile_depth_free(v);
    free(v->sub);
    free(v->aliases);
    if (v->view)
        VK(vkDestroyImageView)(g.dev, v->view, NULL);
    if (!retired || !reuse_put(v)) {
        if (v->image)
            VK(vkDestroyImage)(g.dev, v->image, NULL);
        if (v->memory)
            VK(vkFreeMemory)(g.dev, v->memory, NULL);
    }
    image_bytes_live -= v->memory_size;
    if (v->sysmem)
        image_bytes_sysmem -= v->memory_size;
    nvn_valid_touch_by(4);
    free(v);
}

static VkImageSubresourceRange range_of(const vimg *v)
{
    bool one = v->d.target == 2 || v->d.target == NVN_TARGET_BUFFER;
    uint32_t layers = one ? 1 : v->d.depth ? v->d.depth : 1;
    if (v->d.target == NVN_TARGET_CUBEMAP)
        layers = 6;
    return (VkImageSubresourceRange){ .aspectMask = v->aspect,
                                      .levelCount = v->d.levels && v->d.target != NVN_TARGET_BUFFER ? v->d.levels : 1,
                                      .layerCount = layers };
}

VkImageSubresourceRange nvn_vk_image_range(const vimg *v) { return range_of(v); }

VkImageAspectFlags nvn_vk_guest_aspect(const vimg *v)
{
    if (v->d.format == 0x31)
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (v->d.format == 0x33)
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    return v->aspect;
}

VkImageSubresourceRange nvn_vk_barrier_range(const vimg *v)
{
    VkImageSubresourceRange rr = range_of(v);
    rr.levelCount = VK_REMAINING_MIP_LEVELS;
    rr.layerCount = VK_REMAINING_ARRAY_LAYERS;
    return rr;
}

/** @brief A fast hash of n bytes (whole 8-byte words, then the tail). */
/** @brief Bytes hashed: by edge_hash, by nvn_vk_bytes_changed, by bank uploads; refreshes with no watch. */
static uint64_t hash_stat[6];
/**
 * @brief Texture refreshes that read guest bytes a batch in flight may write (the CPU waits for it), and their bytes,
 * by why the bytes were not taken on the device after that batch: a buffer texture, mirrored storage, no watch, the
 * CPU wrote since the watch, texels that cannot move on the device, other.
 */
static uint64_t refresh_wait[6], refresh_wait_bytes[6];

/** @brief The bank kind of the next upload: c0, c1, bank 2, user bank, push bank, other. */
_Thread_local uint32_t nvn_bank_kind = 5;
static uint64_t bank_hash[6];

static uint64_t bytes_hash(const uint8_t *p, uint64_t n)
{
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n, w;
    uint64_t i = 0;
    for (; i + 8 <= n; i += 8) {
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/**
 * @brief A hash of the bytes of v's storage that its write watch does not cover (the partial pages at either end);
 * the whole storage's hash when v is not watched.
 */
static uint64_t edge_hash(replay *r, const vimg *v)
{
    const uint8_t *p = nvn_rd("texture edge hash", r->mem, v->storage, v->d.size);
    if (!p)
        return 0;
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096, end = v->storage + v->d.size;
    uint64_t lo = (v->storage + hp - 1) / hp * hp, hi = end / hp * hp;
    if (!v->watch.on || hi <= lo) {
        hash_stat[0] += v->d.size;
        hash_stat[4]++;
        return bytes_hash(p, v->d.size);
    }
    hash_stat[0] += (lo - v->storage) + (end - hi);
    return bytes_hash(p, lo - v->storage) * 31 + bytes_hash(p + (hi - v->storage), end - hi);
}

/**
 * @brief Starts the write watch of v's storage over every host page the storage touches, so the bytes it shares a page
 * with another range are watched too and need no hash each frame; where those outer pages cannot be watched (outside
 * the guest map, or not writable), over the whole pages inside the storage only.
 */
static void watch_storage(vimg *v)
{
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    uint64_t lo = v->storage / hp * hp, hi = (v->storage + v->d.size + hp - 1) / hp * hp;
    if (!nvn_watch_start(&v->watch, lo, hi - lo))
        nvn_watch_start(&v->watch, v->storage, v->d.size);
    nvn_texset_image_event(v);
}

/** @brief watch_storage with every page watched exactly (nvn_watch_start_exact), for an image the GPU writes. */
/** @brief Protection calls the CPU-supersede rule asked for: exact watches started and its own releases. */
static uint64_t supersede_prot;
/** @brief Write-backs of armed images that copied on the CPU (wb_open), each opening and re-arming the image. */
static uint64_t supersede_cpu_wbs;

uint64_t nvn_vk_supersede_prot(void) { return supersede_prot; }

bool nvn_vk_device_on_cpu(void) { return g.device_on_cpu; }

uint64_t nvn_vk_supersede_cpu_wbs(void) { return supersede_cpu_wbs; }

static void watch_storage_exact(vimg *v)
{
    supersede_prot++;
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096;
    uint64_t lo = v->storage / hp * hp, hi = (v->storage + v->d.size + hp - 1) / hp * hp;
    if (!nvn_watch_start_exact(&v->watch, lo, hi - lo))
        nvn_watch_start_exact(&v->watch, v->storage, v->d.size);
    nvn_texset_image_event(v);
}

/** @brief The depth of level l of a 3D texture, 1 for other targets. */
static uint32_t depth_of(const nvn_tex_desc *d, uint32_t l)
{
    if (d->target != NVN_TARGET_3D)
        return 1;
    return d->depth >> l ? d->depth >> l : 1;
}

/** @brief The texture fill counts since the start (nvn_vk_tx_counts), added to atomically. */
static nvn_vk_tx tx_total;

/** @brief Why upload fills an image (nvn_vk_tx): the field it counts in, and the cause its trace note names. */
typedef enum tx_cause { TX_FIRST, TX_GENERATION, TX_CONTENT, TX_ALIAS, TX_BUFFER } tx_cause;

static const char *const tx_cause_name[] = { "first use", "generation", "content", "alias", "buffer" };

static void tx_count(tx_cause cause)
{
    uint64_t *f = cause == TX_FIRST        ? &tx_total.first
                  : cause == TX_GENERATION ? &tx_total.generation
                  : cause == TX_CONTENT    ? &tx_total.content
                  : cause == TX_ALIAS      ? &tx_total.alias
                                           : &tx_total.buffer;
    __atomic_fetch_add(f, 1, __ATOMIC_RELAXED);
}

void nvn_vk_tx_counts(nvn_vk_tx *out)
{
    out->watch = __atomic_load_n(&tx_total.watch, __ATOMIC_RELAXED);
    out->generation = __atomic_load_n(&tx_total.generation, __ATOMIC_RELAXED);
    out->content = __atomic_load_n(&tx_total.content, __ATOMIC_RELAXED);
    out->alias = __atomic_load_n(&tx_total.alias, __ATOMIC_RELAXED);
    out->first = __atomic_load_n(&tx_total.first, __ATOMIC_RELAXED);
    out->buffer = __atomic_load_n(&tx_total.buffer, __ATOMIC_RELAXED);
    out->astc = __atomic_load_n(&tx_total.astc, __ATOMIC_RELAXED);
    out->astc_bytes = __atomic_load_n(&tx_total.astc_bytes, __ATOMIC_RELAXED);
}

/** @brief Logs the per-present texture fill line by cause, over the counts since the last call. */
static void tx_report(double frames)
{
    static nvn_vk_tx last;
    nvn_vk_tx now;
    nvn_vk_tx_counts(&now);
    if (frames > 0)
        rl_log(RL_LOG_INFO, "nvn",
               "texture refreshes per present by cause: watch %.1f, generation %.1f, content %.1f, alias %.1f, first use "
               "%.1f, buffer %.1f; ASTC decodes %.1f (%.0f KiB)",
               (double)(now.watch - last.watch) / frames, (double)(now.generation - last.generation) / frames,
               (double)(now.content - last.content) / frames, (double)(now.alias - last.alias) / frames,
               (double)(now.first - last.first) / frames, (double)(now.buffer - last.buffer) / frames,
               (double)(now.astc - last.astc) / frames, (double)(now.astc_bytes - last.astc_bytes) / 1024 / frames);
    last = now;
}

/**
 * @brief The storages and layouts host images were made over (a key of each, open addressing, 0 empty): an image made
 * over one again counts as generation, not first use. Under the NVN lock, as image making is.
 */
static struct {
    uint64_t *keys;
    uint64_t cap, n;
} tx_seen;

/** @brief Whether an image over d's layout at storage was made before; notes it as made. */
static bool tx_seen_before(uint64_t storage, const nvn_tex_desc *d)
{
    uint64_t k = storage * 0x9E3779B97F4A7C15ull;
    k ^= ((uint64_t)d->format << 48 | (uint64_t)d->target << 40 | (uint64_t)d->levels << 32 | d->width) * 0xC2B2AE3D27D4EB4Full;
    k ^= ((uint64_t)d->height << 32 | (uint64_t)d->depth << 16 | (uint64_t)d->samples << 8 | (d->flags & 0xff)) *
         0x165667B19E3779F9ull;
    k = k ? k : 1;
    if (2 * (tx_seen.n + 1) > tx_seen.cap) {
        uint64_t cap = tx_seen.cap ? 2 * tx_seen.cap : 4096;
        uint64_t *keys = calloc(cap, sizeof *keys);
        if (!keys)
            return false;
        for (uint64_t i = 0; i < tx_seen.cap; i++)
            if (tx_seen.keys[i]) {
                uint64_t j = (tx_seen.keys[i] >> 17) & (cap - 1);
                while (keys[j])
                    j = (j + 1) & (cap - 1);
                keys[j] = tx_seen.keys[i];
            }
        free(tx_seen.keys);
        tx_seen.keys = keys;
        tx_seen.cap = cap;
    }
    uint64_t j = (k >> 17) & (tx_seen.cap - 1);
    while (tx_seen.keys[j]) {
        if (tx_seen.keys[j] == k)
            return true;
        j = (j + 1) & (tx_seen.cap - 1);
    }
    tx_seen.keys[j] = k;
    tx_seen.n++;
    return false;
}

/** @brief Fills v from the guest bytes of its storage, every level of every layer. */
/** @brief For an ASTC format: 1 when it is the sRGB variant, 0 when UNORM; -1 for any other format. */
static int astc_srgb(uint32_t format)
{
    if (format < 121 || format >= 149)
        return -1;
    return format >= 135;
}

/**
 * @brief Fills out with the RGBA8 texels of layer layer, level level of the ASTC texture v (w x h x depth of rg
 * texels): the blocks come out of the guest's storage and nvn_astc_image decodes them. This is the one place a
 * different way of serving ASTC (a decode on the GPU, a transcode to a block format) would replace.
 */
static bool upload_decoded(replay *r, const vimg *v, uint32_t level, uint32_t layer, const nvn_region *rg, uint8_t *out)
{
    const nvn_tex_desc *d = &v->d;
    uint32_t bpb, bw, bh;
    if (!nvn_tex_format(d->format, &bpb, &bw, &bh))
        return false;
    uint32_t w = (uint32_t)rg->width, h = (uint32_t)rg->height, depth = (uint32_t)rg->depth;
    uint64_t block_bytes = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bpb * depth;
    uint8_t *blocks = malloc(block_bytes ? block_bytes : 1);
    if (!blocks)
        return false;
    bool ok = nvn_tex_read(d, nvn_rd("texture upload to decode", r->mem, v->storage, d->size), level, layer, rg, blocks);
    for (uint32_t z = 0; ok && z < depth; z++)
        nvn_astc_image(bw, bh, astc_srgb(d->format) == 1, w, h, blocks + z * (block_bytes / depth), out + (uint64_t)z * w * h * 4);
    if (ok) {
        __atomic_fetch_add(&tx_total.astc, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&tx_total.astc_bytes, (uint64_t)w * h * 4 * depth, __ATOMIC_RELAXED);
    }
    free(blocks);
    return ok;
}

static bool upload_body(replay *r, vimg *v);

/** @brief RELIFT_NVN_ASTC_CPU=1: ASTC is decoded on the CPU as before (a debugging aid for comparing the two). */
static bool astc_gpu_wanted(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_ASTC_CPU");
        on = !(e && *e && strcmp(e, "0"));
    }
    return on > 0;
}

/**
 * @brief Uploads the ASTC image v by the GPU decoder: every level's blocks of every layer, as nvn_tex_read lays them out,
 * go into one staging buffer, and a dispatch per level decodes them into the image. False when the bytes cannot be
 * read or staged, or a dispatch cannot be recorded (the caller's batch then has nothing of it).
 */
static bool upload_astc_gpu(replay *r, vimg *v, VkImageSubresourceRange rr, uint32_t bpb, uint32_t bw, uint32_t bh)
{
    const nvn_tex_desc *d = &v->d;
    uint64_t total = 0, at[NVN_TEX_MAX_LEVELS];
    for (uint32_t l = 0; l < rr.levelCount && l < NVN_TEX_MAX_LEVELS; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        at[l] = total;
        total += (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bpb * rr.layerCount;
    }
    staging s;
    if (!nvn_vk_staging_new(&s, total))
        return false;
    const uint8_t *src = nvn_rd("texture upload to decode on the GPU", r->mem, v->storage, d->size);
    for (uint32_t l = 0; l < rr.levelCount && l < NVN_TEX_MAX_LEVELS; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        uint64_t layer_bytes = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bpb;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, 1 };
        for (uint32_t k = 0; k < rr.layerCount; k++)
            if (!nvn_tex_read(d, src, l, k, &rg, s.map + at[l] + layer_bytes * k)) {
                nvn_vk_staging_free(&s);
                return false;
            }
    }
    if (!nvn_vk_begin_report(r, NULL)) {
        nvn_vk_staging_free(&s);
        return false;
    }
    nvn_vk_barrier(g.cb);
    bool srgb = astc_srgb(d->format) == 1;
    for (uint32_t l = 0; l < rr.levelCount && l < NVN_TEX_MAX_LEVELS; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        if (!nvn_astc_gpu_decode(g.cb, s.buf, at[l], v->image, l, rr.layerCount, bw, bh, srgb, w, h)) {
            nvn_vk_staging_free(&s);
            return false;
        }
    }
    nvn_vk_barrier(g.cb);
    uint64_t blocks = total / 16;
    __atomic_fetch_add(&tx_total.astc, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&tx_total.astc_bytes, blocks * bw * bh * 4, __ATOMIC_RELAXED);
    /* The dispatches read the staging buffer when the batch runs: it is kept until then, or the batch is waited for. */
    if (nvn_untile_keep_buffer(s.buf, s.memory))
        return true;
    bool ok = nvn_vk_flush(r);
    nvn_vk_staging_free(&s);
    return ok;
}

/** @brief ASTC images made by copying an identical decoded one (nvn_vk_astc_reused), and the memory bytes of those copied. */
static uint64_t astc_reused_images, astc_reused_bytes;
/** @brief The image image_of_desc is making: the one upload_body may fill by a copy of an identical decoded image. */
static const vimg *astc_reuse_for;

void nvn_vk_astc_reused(uint64_t *images, uint64_t *bytes)
{
    *images = astc_reused_images;
    *bytes = astc_reused_bytes;
}

/**
 * @brief Fills the new decoded ASTC image v by a GPU copy of one made earlier from the same blocks (same hash of the
 * guest bytes, format, size, levels, layers and target, never written by the GPU): the texels are the ones a decode
 * would give. False when there is none, and nothing was recorded.
 */
static bool astc_reuse_copy(replay *r, vimg *v)
{
    const nvn_tex_desc *d = &v->d;
    if (v->hash_unknown)
        return false;
    for (uint32_t i = 0; i < g.nimages; i++) {
        const vimg *u = g.images[i];
        if (u == v || !u->decoded || u->written || u->hash_unknown || u->hash != v->hash || u->d.size != d->size ||
            u->d.format != d->format || u->d.width != d->width || u->d.height != d->height || u->d.depth != d->depth ||
            u->d.levels != d->levels || u->d.target != d->target || u->d.samples != d->samples ||
            u->format != v->format || u->bc3 != v->bc3 || u->ci.arrayLayers != v->ci.arrayLayers || u->ci.mipLevels != v->ci.mipLevels)
            continue;
        if (!nvn_vk_begin(r))
            return false;
        nvn_vk_barrier(g.cb);
        VkImageCopy rg[NVN_TEX_MAX_LEVELS];
        uint32_t n = v->ci.mipLevels < NVN_TEX_MAX_LEVELS ? v->ci.mipLevels : NVN_TEX_MAX_LEVELS;
        for (uint32_t l = 0; l < n; l++) {
            uint32_t w = v->ci.extent.width >> l, h = v->ci.extent.height >> l, z = v->ci.extent.depth >> l;
            rg[l] = (VkImageCopy){ .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, v->ci.arrayLayers },
                                   .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, v->ci.arrayLayers },
                                   .extent = { w ? w : 1, h ? h : 1, z ? z : 1 } };
        }
        VK(vkCmdCopyImage)(g.cb, u->image, VK_IMAGE_LAYOUT_GENERAL, v->image, VK_IMAGE_LAYOUT_GENERAL, n, rg);
        nvn_vk_barrier(g.cb);
        astc_reused_images++;
        astc_reused_bytes += u->memory_size;
        return true;
    }
    return false;
}

/**
 * @brief Whether the guest ASTC texture d, which the host cannot sample, is held as BC3 (gpu.compress_textures on and
 * the encoder up): a 2D texture of at most 2048 x 2048 whose RGBA8 level 0 takes at least 1 MiB (blocks of 6x6 texels
 * and up) or 16 MiB (finer blocks: UI and characters), with at most 64 level-layers.
 */
static bool astc_bc_wanted(const nvn_tex_desc *d)
{
    uint32_t bpb, bw, bh;
    if (!rl_setting_bool("gpu.compress_textures") || d->target != 1 || d->samples > 1 || d->width > 2048 ||
        d->height > 2048 || (d->depth > 1 && d->target != 1) || !nvn_tex_format(d->format, &bpb, &bw, &bh))
        return false;
    uint64_t rgba = (uint64_t)d->width * d->height * 4;
    if (rgba < (bw * bh >= 36 ? 1ull << 20 : 16ull << 20) || (uint64_t)d->levels > 64)
        return false;
    return nvn_astc_bc_on();
}

/**
 * @brief Uploads the BC3 image v: each level-layer's blocks go to a staging buffer as nvn_tex_read lays them out, and
 * nvn_astc_bc_level decodes, encodes and copies it into the image.
 */
static bool upload_astc_bc(replay *r, vimg *v, VkImageSubresourceRange rr, uint32_t bpb, uint32_t bw, uint32_t bh)
{
    const nvn_tex_desc *d = &v->d;
    uint64_t total = 0, at[NVN_TEX_MAX_LEVELS];
    for (uint32_t l = 0; l < rr.levelCount && l < NVN_TEX_MAX_LEVELS; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        at[l] = total;
        total += (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bpb * rr.layerCount;
    }
    if (!nvn_astc_gpu_room(rr.levelCount * rr.layerCount) && !nvn_vk_flush(r))
        return false;
    staging s;
    if (!nvn_vk_staging_new(&s, total))
        return false;
    const uint8_t *src = nvn_rd("texture upload to encode as BC3", r->mem, v->storage, d->size);
    for (uint32_t l = 0; l < rr.levelCount && l < NVN_TEX_MAX_LEVELS; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        uint64_t layer_bytes = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bpb;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, 1 };
        for (uint32_t k = 0; k < rr.layerCount; k++)
            if (!nvn_tex_read(d, src, l, k, &rg, s.map + at[l] + layer_bytes * k)) {
                nvn_vk_staging_free(&s);
                return false;
            }
    }
    if (!nvn_vk_begin_report(r, NULL)) {
        nvn_vk_staging_free(&s);
        return false;
    }
    bool srgb = astc_srgb(d->format) == 1;
    for (uint32_t l = 0; l < rr.levelCount && l < NVN_TEX_MAX_LEVELS; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        uint64_t layer_bytes = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bpb;
        for (uint32_t k = 0; k < rr.layerCount; k++)
            if (!nvn_astc_bc_level(g.cb, s.buf, at[l] + layer_bytes * k, v->image, l, k, bw, bh, srgb, w, h)) {
                nvn_vk_staging_free(&s);
                return false;
            }
    }
    __atomic_fetch_add(&tx_total.astc, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&tx_total.astc_bytes, total / 16 * bw * bh, __ATOMIC_RELAXED);
    if (nvn_untile_keep_buffer(s.buf, s.memory))
        return true;
    bool ok = nvn_vk_flush(r);
    nvn_vk_staging_free(&s);
    return ok;
}

/** @brief Why the last multisample upload failed, for the message of the image it stops. */
static const char *ms_why = "";

/**
 * @brief Fills multisample image v from its guest storage. Storage of all zero bytes (a target the game has not drawn
 * into, in a pool it cleared) is every sample zero: the image is cleared to zero, for depth formats too. Other bytes
 * move sample by sample (nvn_msaa_upload).
 */
static bool upload_multisample(replay *r, vimg *v)
{
    const uint8_t *p = nvn_rd("multisample texture zero check", r->mem, v->storage, v->d.size);
    for (uint64_t i = 0; i < v->d.size; i++)
        if (p[i])
            return nvn_msaa_upload(r, v, &ms_why);
    VkImageSubresourceRange rr = range_of(v);
    if (!nvn_vk_begin_report(r, NULL))
        return false;
    nvn_vk_barrier(g.cb);
    if (v->aspect == VK_IMAGE_ASPECT_COLOR_BIT)
        VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &(VkClearColorValue){ 0 }, 1, &rr);
    else
        VK(vkCmdClearDepthStencilImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &(VkClearDepthStencilValue){ 0 }, 1,
                                        &rr);
    nvn_vk_barrier(g.cb);
    return true;
}

/**
 * @brief Whether texture bytes move between guest storage and host images on the GPU where they can
 * (nvn_untile.c); RELIFT_NVN_CPU_MOVES=1, a measuring and checking aid, keeps them on the CPU.
 */
static int gpu_moves_on = -1;

void nvn_vk_gpu_moves_force(int on) { gpu_moves_on = on; }

static bool gpu_moves(void)
{
    if (gpu_moves_on < 0) {
        const char *e = getenv("RELIFT_NVN_CPU_MOVES");
        gpu_moves_on = !(e && *e == '1');
    }
    return gpu_moves_on;
}

/** @brief Image uploads from guest bytes since the start (nvn_vk_uploads). */
static uint64_t uploads_total;

/** @brief The path the last write-back or upload took (gpu, cpu or other), for the RELIFT_NVN_FLASH trace. */
static const char *move_path = "other";
/** @brief Whether the write-back or upload being made is for an alias sync (sync_from), for the CPU move table. */
static bool moving_for_alias;
/** @brief Alias syncs that skipped a dead source (target_dead), since the last report. */
static uint64_t dead_skips;

uint64_t nvn_vk_uploads(void) { return __atomic_load_n(&uploads_total, __ATOMIC_RELAXED); }

static void image_watch(const vimg *v, const char *how, const vimg *from);
static void cpu_move_count(const vimg *v, bool wb, bool waited);

static bool kind_on(void);

/** @brief Image uploads by target, format and size (RELIFT_NVN_KIND_STATS). */
static struct {
    uint32_t target, format, w, h;
    uint64_t n, bytes;
    void *at;
} upimg[64];

static void upimg_note(const vimg *v, void *at)
{
    if (!kind_on())
        return;
    for (uint32_t i = 0; i < 64; i++)
        if (!upimg[i].n || (upimg[i].target == v->d.target && upimg[i].format == v->d.format &&
                            upimg[i].w == v->d.width && upimg[i].h == v->d.height && upimg[i].at == at)) {
            upimg[i].target = v->d.target;
            upimg[i].format = v->d.format;
            upimg[i].w = v->d.width;
            upimg[i].h = v->d.height;
            upimg[i].at = at;
            upimg[i].n++;
            upimg[i].bytes += v->d.size;
            return;
        }
}

static void nvn_vk_upimg_report(double frames)
{
    for (int k = 0; k < 10; k++) {
        int b = -1;
        for (int i = 0; i < 64; i++)
            if (upimg[i].n && (b < 0 || upimg[i].bytes > upimg[b].bytes))
                b = i;
        if (b < 0)
            break;
        rl_log(RL_LOG_INFO, "nvn",
               "%.1f uploads per present, %.0f KiB: target %u format %u %ux%u, from nvn_vk_barrier%+lld",
               (double)upimg[b].n / frames, (double)upimg[b].bytes / 1024 / frames, upimg[b].target, upimg[b].format,
               upimg[b].w, upimg[b].h, (long long)((const char *)upimg[b].at - (const char *)(uintptr_t)nvn_vk_barrier));
        upimg[b].n = 0;
    }
    memset(upimg, 0, sizeof upimg);
}

/** @brief Fills v from its guest bytes for cause (counted by it, named in the upload trace note). */
static bool upload_from(replay *r, vimg *v, tx_cause cause, vimg *fresh, uint64_t mirror_address)
{
    if (rc_cur)
        return rctx_fail("an image upload");
    v->black_border = false;
    upimg_note(v, __builtin_return_address(0));
    image_watch(v, "upload from guest bytes", NULL);
    __atomic_fetch_add(&uploads_total, 1, __ATOMIC_RELAXED);
    tx_count(cause);
    int64_t t0 = now_ns();
    if (g_recording && !RC()->open_pass.open)
        nvn_gpuprof_mark_kinds();
    move_path = "other";
    bool ok = fresh && nvn_untile_refill(r, fresh, v);
    if (ok) {
        move_path = "device";
        nvn_ab_ctr[7]++;
        alias_device_bytes += v->d.size;
        nvn_stat_add(&nvn_ab_engaged, 1);
    } else if (!r->begin_failed && mirror_address && nvn_untile_from_mirror(r, v, mirror_address)) {
        move_path = "gpu mirror";
        ok = true;
    } else {
        ok = !r->begin_failed && (!mirror_address || nvn_vk_flush(r)) && upload_body(r, v);
    }
    if (ok && cause == TX_ALIAS) {
        alias_uploads++;
        alias_bytes += v->d.size;
    }
    if (ok && g_recording && !RC()->open_pass.open)
        nvn_gpuprof_mark("upload");
    ppc.upload_ns += (uint64_t)(now_ns() - t0);
    ppc.uploads++;
    ppc.upload_bytes += v->d.size;
    nvn_ab_ctr[4] += (uint64_t)(now_ns() - t0);
    nvn_ab_ctr[5]++;
    nvn_vk_image_upload_bytes += v->d.size;
    rl_gpumem_count(RL_GPUMEM_UPLOAD_BYTES, v->d.size);
    if (ok && nvn_flash_on()) {
        nvn_trace_note("upload", "\"storage\":\"0x%llx\",\"format\":%u,\"width\":%u,\"height\":%u,\"size\":%llu,\"hash\":\"%016llx\",\"path\":\"%s\",\"alias\":%d,\"written\":%llu,\"cause\":\"%s\"",
                       (unsigned long long)v->storage, v->d.format, v->d.width, v->d.height,
                       (unsigned long long)v->d.size, (unsigned long long)bytes_hash(nvn_rd("texture upload trace hash", r->mem, v->storage, v->d.size), v->d.size),
                       move_path, (int)moving_for_alias, (unsigned long long)v->written, tx_cause_name[cause]);
        nvn_flash_wrote(v, 0, 0);
        nvn_flash_thumbs(r, "upload");
    }
    return ok;
}

static bool upload(replay *r, vimg *v, tx_cause cause) { return upload_from(r, v, cause, NULL, 0); }

/**
 * @brief RELIFT_NVN_DUMP_UPLOAD=format:width:height:path writes the guest bytes of the first image of that format and size
 * that is uploaded to path (raw), with its layout in path.txt, so the layout can be checked offline.
 */
static void dump_upload(replay *r, const vimg *v)
{
    static int on = -1;
    static uint32_t fmt, w, h;
    static char path[480];
    static bool done;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_DUMP_UPLOAD");
        on = e && sscanf(e, "%u:%u:%u:%479s", &fmt, &w, &h, path) == 4;
    }
    if (!on || done || v->d.format != fmt || v->d.width != w || v->d.height != h || v->d.target == NVN_TARGET_BUFFER)
        return;
    done = true;
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    /* the host kernel may read guest memory here (a large fwrite): pending GPU bytes land first */
    nvn_mirror_resolve(v->storage, v->d.size);
    fwrite(nvn_rd("texture upload dump", r->mem, v->storage, v->d.size), 1, v->d.size, f);
    fclose(f);
    char meta[500 + 16];
    snprintf(meta, sizeof meta, "%s.txt", path);
    f = fopen(meta, "w");
    if (f) {
        fprintf(f, "storage 0x%llx size %llu format %u %ux%ux%u target %u levels %u block_h %u block_d %u layer_stride %llu level0 %llu stride %u generation %u\n",
                (unsigned long long)v->storage, (unsigned long long)v->d.size, v->d.format, v->d.width, v->d.height, v->d.depth,
                v->d.target, v->d.levels, v->d.block_h, v->d.block_d, (unsigned long long)v->d.layer_stride,
                (unsigned long long)v->d.level_offset[0], (unsigned)v->d.stride, nvn_generation());
        fclose(f);
    }
    rl_log(RL_LOG_INFO, "imgwatch", "dumped the %llu guest bytes of image 0x%llx to %s", (unsigned long long)v->d.size,
           (unsigned long long)v->storage, path);
}

/**
 * @brief The batch in flight a buffer texture's upload reads past without waiting (RELIFT_NVN_SPEC_KEY, set by
 * nvn_vk_refresh around the upload); 0 for an upload that waits as before.
 */
static _Thread_local uint64_t spec_upload_seq;

/* Byte width of the fourth component needed by an RGB-format host image (zero for other formats). */
static uint32_t rgb_component_bytes(uint32_t format)
{
    return format < 0x19 || format > 0x24 ? 0 : format <= 0x1c ? 1 : format <= 0x21 ? 2 : 4;
}

static uint32_t rgb_alpha_one(uint32_t format)
{
    switch (format) {
    case 0x19: return 0xff;
    case 0x1a: return 0x7f;
    case 0x1d: return 0x3c00;
    case 0x1e: return 0xffff;
    case 0x1f: return 0x7fff;
    case 0x22: return 0x3f800000;
    default: return 1;
    }
}

/* The staging buffer has room for the expanded texels. Work backwards so unread RGB bytes remain untouched. */
static void rgb_expand(uint8_t *data, uint64_t count, uint32_t component, uint32_t alpha)
{
    while (count) {
        uint64_t i = --count;
        uint8_t *dst = data + i * 4 * component;
        memmove(dst, data + i * 3 * component, 3 * component);
        memcpy(dst + 3 * component, &alpha, component);
    }
}

/* The reverse move works forwards; bytes after each packed RGB texel belong to the next guest texel. */
static void rgb_contract(uint8_t *data, uint64_t count, uint32_t component)
{
    for (uint64_t i = 0; i < count; i++)
        memmove(data + i * 3 * component, data + i * 4 * component, 3 * component);
}

/**
 * @brief Moves every level and layer of a DEPTH24_STENCIL8 image between its guest storage and the host image on the
 * CPU (write_back: into the storage). A Vulkan buffer copy names one aspect, so each level is a copy of the depth
 * words and one of the stencil bytes, which nvn_z24s8_join and nvn_z24s8_split turn into and from the guest's texels.
 */
static bool ds_move(replay *r, vimg *v, bool write_back)
{
    const nvn_tex_desc *d = &v->d;
    bool float_depth = v->format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkImageSubresourceRange rr = range_of(v);
    uint32_t n = rr.levelCount < NVN_TEX_MAX_LEVELS ? rr.levelCount : NVN_TEX_MAX_LEVELS;
    VkBufferImageCopy bic[2 * NVN_TEX_MAX_LEVELS];
    uint64_t total = 0, most = 0;
    for (uint32_t l = 0; l < n; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1, dl = depth_of(d, l);
        uint64_t count = (uint64_t)w * h * dl * rr.layerCount;
        bic[2 * l] = (VkBufferImageCopy){ .bufferOffset = total,
                                          .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                                                .mipLevel = l,
                                                                .layerCount = rr.layerCount },
                                          .imageExtent = { w, h, dl } };
        bic[2 * l + 1] = bic[2 * l];
        bic[2 * l + 1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        bic[2 * l + 1].bufferOffset = total + 4 * count;
        total += 4 * count + (count + 3) / 4 * 4;
        most = count > most ? count : most;
    }
    uint8_t *words = malloc(most * 4);
    staging s;
    if (!words || !(write_back ? nvn_vk_readback_new(&s, total) : nvn_vk_staging_new(&s, total))) {
        free(words);
        return false;
    }
    bool ok = true;
    if (write_back) {
        ok = nvn_vk_begin_report(r, NULL);
        if (ok) {
            nvn_vk_barrier(g.cb);
            VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 2 * n, bic);
            nvn_vk_barrier(g.cb);
        }
        uint8_t *copy = ok && nvn_vk_flush(r) ? nvn_vk_snapshot(s.map, total) : NULL;
        ok = copy != NULL;
        for (uint32_t l = 0; ok && l < n; l++) {
            uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1, dl = depth_of(d, l);
            uint64_t layer = (uint64_t)w * h * dl;
            nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
            nvn_z24s8_join(copy + bic[2 * l].bufferOffset, copy + bic[2 * l + 1].bufferOffset, layer * rr.layerCount,
                           float_depth, words);
            for (uint32_t k = 0; ok && k < rr.layerCount; k++)
                ok = nvn_tex_guest_copy(d, r->mem, v->storage, l, k, &rg, words + 4 * layer * k, true);
        }
        free(copy);
        free(words);
        if (ok)
            nvn_mark_dirty(nvn_guest(r->mem), v->storage, d->size);
        nvn_vk_staging_free(&s);
        return ok;
    }
    const uint8_t *from = nvn_rd("texture upload", r->mem, v->storage, d->size);
    for (uint32_t l = 0; ok && l < n; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1, dl = depth_of(d, l);
        uint64_t layer = (uint64_t)w * h * dl;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
        for (uint32_t k = 0; ok && k < rr.layerCount; k++)
            ok = nvn_tex_read(d, from, l, k, &rg, words + 4 * layer * k);
        if (ok)
            nvn_z24s8_split(words, layer * rr.layerCount, float_depth, s.map + bic[2 * l].bufferOffset,
                            s.map + bic[2 * l + 1].bufferOffset);
    }
    free(words);
    if (!ok || !nvn_vk_begin_report(r, NULL)) {
        nvn_vk_staging_free(&s);
        return false;
    }
    VK(vkCmdCopyBufferToImage)(g.cb, s.buf, v->image, VK_IMAGE_LAYOUT_GENERAL, 2 * n, bic);
    nvn_vk_barrier(g.cb);
    if (nvn_untile_keep_buffer(s.buf, s.memory))
        return true;
    ok = nvn_vk_flush(r);
    nvn_vk_staging_free(&s);
    return ok;
}

static bool upload_body(replay *r, vimg *v)
{
    /* The combined fallback has two Vulkan planes, not the guest's single raw depth/stencil plane. */
    if (v->aspect != nvn_vk_guest_aspect(v))
        return false;
    nvn_vk_range_hazard(NVN_HZ_IMAGE);
    if (rc_cur)
        return rctx_fail("an image upload");
    v->black_border = false;
    dump_upload(r, v);
    const nvn_tex_desc *d = &v->d;
    /* A move on the GPU reads the pool after what the device wrote there (the batches run in order, with a barrier
     * before the move). Settle mirror writers before either synchronizing an upload or reading CPU bytes. */
    bool mirrored = nvn_mirror_guest(v->storage, d->size);
    if (mirrored && !nvn_vk_reading_guest(v->storage, d->size))
        return false;
    if (nvn_vk_sample_bits(d) != VK_SAMPLE_COUNT_1_BIT)
        return upload_multisample(r, v);
    uint32_t bpb, bw, bh;
    if (!nvn_tex_format(d->format, &bpb, &bw, &bh))
        return false;
    uint32_t component = rgb_component_bytes(d->format), host_bpb = bpb + component;
    move_path = "gpu";
    if (!component && gpu_moves()) {
        if (nvn_untile_move(r, v, false) || (!r->begin_failed && nvn_untile_upload_packed(r, v)))
            return true;
        if (r->begin_failed)
            return false;
    }
    move_path = "cpu";
    cpu_move_count(v, false, !mirrored && nvn_vk_unsettled(v->storage, d->size));
    uint64_t spec_seq = d->target == NVN_TARGET_BUFFER && !mirrored ? spec_upload_seq : 0;
    if (!mirrored && !spec_seq && !nvn_vk_reading_guest(v->storage, d->size))
        return false;
    if (d->target == NVN_TARGET_BUFFER) {
        uint64_t off, bytes = (uint64_t)d->width * bpb;
        void *pool;
        VkBuffer src = nvn_vk_arena_buf();
        bool in_pool = nvn_guest_buffer(v->storage, bytes, &pool, &off) && off % bpb == 0;
        /* A copy from an imported pool reads the bytes on the device, after the batches before it: no CPU read. */
        if (in_pool && nvn_mirror_buffer(pool) && ((spec_seq && !nvn_vk_reading_guest(v->storage, d->size)) ||
                                                   !nvn_mirror_sync(r, false)))
            return false;
        uint64_t plo = 0, phi = 0, since = 0;
        if (!in_pool && spec_seq && !spec_arm(v->storage, bytes, &plo, &phi, &since)) {
            /* pages that cannot be watched: the read waits, as without RELIFT_NVN_SPEC_KEY */
            spec.unwatched++;
            spec.all_unwatched++;
            if (!nvn_vk_reading_guest(v->storage, d->size))
                return false;
            spec_seq = 0;
        }
        if (in_pool)
            src = pool;
        else if (!nvn_vk_upload_bytes(r, nvn_rd("buffer texture upload", r->mem, v->storage, bytes), bytes, 0, 16, &off))
            return false;
        else if (spec_seq)
            spec_bytes(spec_seq, r->mem + v->storage, v->storage, bytes, off, plo, phi, since);
        if (!nvn_vk_begin_report(r, NULL))
            return false;
        nvn_vk_barrier(g.cb);
        VkBufferImageCopy bic = { .bufferOffset = off,
                                  .imageSubresource = { .aspectMask = v->aspect, .layerCount = 1 },
                                  .imageExtent = { d->width, 1, 1 } };
        if (in_pool && v->written != v->flushed) {
            VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, src, 1, &bic);
            nvn_notify_write(v->storage, bytes, NVN_WRITE_DEVICE, NULL);
            nvn_mirror_written_guest(v->storage, bytes);
        }
        else
            VK(vkCmdCopyBufferToImage)(g.cb, src, v->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
        v->flushed = v->written;
        nvn_vk_barrier(g.cb);
        return true;
    }
    if (d->format == 53 && v->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
        return ds_move(r, v, false);
    VkImageSubresourceRange rr = range_of(v);
    /* ASTC on a host without it: the GPU decodes the blocks into the image (nvn_astc_gpu.c), bit for bit the CPU
     * decoder's, unless the image has depth slices, the decoder is not up or the batch has no room for more
     * decodes. */
    if (v->decoded && astc_reuse_for == v && astc_reuse_copy(r, v))
        return true;
    if (v->bc3)
        return upload_astc_bc(r, v, rr, bpb, bw, bh);
    bool gpu_astc = v->decoded && v->astc_store && depth_of(d, 0) == 1 && astc_gpu_wanted() &&
                    nvn_astc_gpu_room(rr.levelCount);
    if (gpu_astc)
        return upload_astc_gpu(r, v, rr, bpb, bw, bh);
    uint64_t total = 0;
    for (uint32_t l = 0; l < rr.levelCount; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        total += v->decoded ? (uint64_t)w * h * 4 * rr.layerCount * depth_of(d, l)
                            : (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * host_bpb * rr.layerCount * depth_of(d, l);
    }
    staging s;
    if (!nvn_vk_staging_new(&s, total))
        return false;
    VkBufferImageCopy bic[NVN_TEX_MAX_LEVELS];
    uint64_t at = 0;
    for (uint32_t l = 0; l < rr.levelCount && l < NVN_TEX_MAX_LEVELS; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        uint32_t dl = depth_of(d, l);
        uint64_t layer_bytes = v->decoded ? (uint64_t)w * h * 4 * dl
                                          : (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * host_bpb * dl;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
        for (uint32_t k = 0; k < rr.layerCount; k++) {
            if (v->decoded) {
                if (!upload_decoded(r, v, l, k, &rg, s.map + at + layer_bytes * k)) {
                    nvn_vk_staging_free(&s);
                    return false;
                }
            } else if (!nvn_tex_read(d, nvn_rd("texture upload", r->mem, v->storage, d->size), l, k, &rg,
                                     s.map + at + layer_bytes * k)) {
                nvn_vk_staging_free(&s);
                return false;
            }
            if (component)
                rgb_expand(s.map + at + layer_bytes * k, (uint64_t)w * h * dl, component, rgb_alpha_one(d->format));
        }
        bic[l] = (VkBufferImageCopy){ .bufferOffset = at,
                                      .imageSubresource = { .aspectMask = v->aspect,
                                                            .mipLevel = l,
                                                            .layerCount = rr.layerCount },
                                      .imageExtent = { w, h, dl } };
        at += layer_bytes * rr.layerCount;
    }
    if (!nvn_vk_begin_report(r, NULL)) {
        nvn_vk_staging_free(&s);
        return false;
    }
    VK(vkCmdCopyBufferToImage)(g.cb, s.buf, v->image, VK_IMAGE_LAYOUT_GENERAL, rr.levelCount, bic);
    nvn_vk_barrier(g.cb);
    /* The copy reads the staging buffer when the batch runs: it is kept until then instead of waited for. */
    if (nvn_untile_keep_buffer(s.buf, s.memory))
        return true;
    bool ok = nvn_vk_flush(r);
    nvn_vk_staging_free(&s);
    return ok;
}

/** @brief For views other than storage views: the image's usage without storage (its format may not allow storage). */
static const void *plain_usage(const vimg *v, VkImageViewUsageCreateInfo *u)
{
    *u = (VkImageViewUsageCreateInfo){ .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
                                       .usage = v->usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT };
    return v->storage_ok ? u : NULL;
}

/**
 * @brief Whether textures a and b on the same storage lay their common rows
 * out alike: single-level 2D textures of one width, row pitch, block height
 * and sample count, with one texel size and no blocks, differing only in
 * height and format (a render target and a smaller texture over its first
 * rows, as a shadow atlas and one of its pages, or a target read through a
 * format of the same texel size). An image copy of the common rows then
 * moves every byte where the guest's layout has it (sync_alias).
 */
static bool same_rows(const nvn_tex_desc *a, const nvn_tex_desc *b)
{
    uint32_t abpb, abw, abh, bbpb, bbw, bbh;
    if (a->format != b->format &&
        (!nvn_tex_format(a->format, &abpb, &abw, &abh) || !nvn_tex_format(b->format, &bbpb, &bbw, &bbh) ||
         abpb != bbpb || abw != 1 || abh != 1 || bbw != 1 || bbh != 1))
        return false;
    return a->width == b->width && a->target == 1 && b->target == 1 &&
           (a->levels ? a->levels : 1) == 1 && (b->levels ? b->levels : 1) == 1 && a->samples == b->samples &&
           a->block_h == b->block_h && a->stride == b->stride;
}

/** @brief Whether u and v keep any byte of their storage in common. */
static bool overlaps(const vimg *u, const vimg *v)
{
    return u->storage < v->storage + v->d.size && v->storage < u->storage + u->d.size;
}

/**
 * @brief Writes every level and layer of u back to its guest storage, in
 * the guest's layout, so a texture of another layout over the same bytes
 * reads what the GPU last wrote. Color images, depth images of one
 * aspect (whose host texels are the guest's bytes) and DEPTH24_STENCIL8
 * images (ds_move) only.
 */
static bool write_back_body(replay *r, vimg *u, bool defer_mirror);

/** @brief Every image written back to guest bytes by who asked: an alias sync, or another caller (a multisample twin, a buffer read). */
static uint64_t wb_by_alias, wb_total, wb_msaa, wb_buffer;
/** @brief The last write-backs, for nvn_vk_wb_current: number n at n % WB_LOG, with the range and stamp it wrote. */
#define WB_LOG 256u
static struct {
    uint64_t lo, hi, stamp;
} wb_log[WB_LOG];
static uint64_t wb_count;

bool nvn_vk_wb_current(const vimg *u)
{
    if (!u->wb_written || u->wb_written != u->drawn || wb_count - u->wb_seq >= WB_LOG)
        return false;
    for (uint64_t n = u->wb_seq + 1; n <= wb_count; n++) {
        uint32_t i = (uint32_t)(n % WB_LOG);
        if (wb_log[i].lo < u->storage + u->d.size && u->storage < wb_log[i].hi && wb_log[i].stamp < u->drawn)
            return false;
    }
    return true;
}

void nvn_vk_wb_note(vimg *u)
{
    u->wb_seq = ++wb_count;
    u->wb_written = u->drawn;
    uint32_t i = (uint32_t)(wb_count % WB_LOG);
    wb_log[i].lo = u->storage;
    wb_log[i].hi = u->storage + u->d.size;
    wb_log[i].stamp = u->drawn;
}

/** @brief The op of the command being replayed, for the RELIFT_NVN_IMAGE_WATCH lines. */
static uint32_t watch_op;

/**
 * @brief RELIFT_NVN_IMAGE_WATCH=format:width:height logs each write to a host image of that format and size (or whose size
 * is that block grid, a quarter of each side), with the replayed op and, for a sync from an alias, the source's format and size.
 */
static void image_watch(const vimg *v, const char *how, const vimg *from)
{
    static int on = -1;
    static uint32_t fmt, w, h;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_IMAGE_WATCH");
        on = e && sscanf(e, "%u:%u:%u", &fmt, &w, &h) == 3;
    }
    bool full = v->d.width == w && v->d.height == h, blocks = v->d.width == w / 4 && v->d.height == h / 4;
    if (!on || !(full || blocks) || (full && v->d.format != fmt && !(from && from->d.format == fmt)))
        return;
    static uint32_t n;
    if (n++ > 2000)
        return;
    rl_log(RL_LOG_INFO, "imgwatch", "present %llu op %s %s: image storage 0x%llx fmt %u %ux%ux%u target %u block_h %u%s fmt %u %ux%u",
           (unsigned long long)g.presents, watch_op ? nvn_cmd_name(watch_op) : "-", how, (unsigned long long)v->storage, v->d.format,
           v->d.width, v->d.height, v->d.depth, v->d.target, v->d.block_h, from ? " from" : "", from ? from->d.format : 0,
           from ? from->d.width : 0, from ? from->d.height : 0);
}

/**
 * @brief Presents without a draw after which a target counts as idle (nvn_vk_arm_idle). One present armed and
 * disarmed the targets a game draws every other frame or every few frames (history and shadow buffers): 12.8 arms and
 * 90 protection calls a present on a Switch 2 title. A game reuses a target's memory long after its last draw (the
 * glyph cache: about 170 presents).
 */
#define IDLE_PRESENTS 8u

/** @brief Syncs through the idle rule's gap since the last alias report (sync_from). */
static uint64_t gap_syncs;

static vimg *sync_alias(replay *r, vimg *v);
static bool cpu_superseded(vimg *u);

/**
 * @brief The moves of texels between guest bytes and host images made on the CPU, by direction, asker, the reason the
 * GPU move refused, format and size; waited: the CPU waited for the device first. Reported with the alias pairs.
 */
#define CPU_MOVES 32u
static struct cpu_move {
    const char *why;
    bool wb, alias;
    uint32_t fmt, w, h;
    uint64_t n, waited;
} cpu_moves[CPU_MOVES];

static void cpu_move_count(const vimg *v, bool wb, bool waited)
{
    const char *why = gpu_moves() ? nvn_untile_refusal(v) : "RELIFT_NVN_CPU_MOVES";
    if (!why)
        why = "the GPU move failed";
    struct cpu_move *p = NULL, *free_slot = NULL;
    for (uint32_t i = 0; i < CPU_MOVES && !p; i++) {
        struct cpu_move *m = &cpu_moves[i];
        if (m->n && m->why == why && m->wb == wb && m->alias == moving_for_alias && m->fmt == v->d.format &&
            m->w == v->d.width && m->h == v->d.height)
            p = m;
        else if (!m->n && !free_slot)
            free_slot = m;
    }
    if (!p && free_slot)
        *(p = free_slot) = (struct cpu_move){ why, wb, moving_for_alias, v->d.format, v->d.width, v->d.height, 0, 0 };
    if (p) {
        p->n++;
        p->waited += waited;
    }
}

static bool write_back_impl(replay *r, vimg *u, bool defer_mirror)
{
    if (nvn_vk_wb_current(u) || cpu_superseded(u))
        return true;
    int64_t t0 = now_ns();
    wb_total++;
    if (nvn_vk_sample_bits(&u->d) != VK_SAMPLE_COUNT_1_BIT)
        wb_msaa++;
    if (g_recording && !RC()->open_pass.open)
        nvn_gpuprof_mark_kinds();
    move_path = "other";
    bool ok = write_back_body(r, u, defer_mirror);
    /* a CPU copy opened an armed image's pages (wb_open): armed again, so a later CPU write is seen */
    if (u->wb_opened) {
        u->wb_opened = false;
        watch_storage_exact(u);
    }
    if (ok && g_recording && !RC()->open_pass.open)
        nvn_gpuprof_mark("write-back");
    if (ok)
        nvn_vk_wb_note(u);
    if (nvn_flash_on())
        nvn_trace_note("write_back", "\"storage\":\"0x%llx\",\"format\":%u,\"width\":%u,\"height\":%u,\"ok\":%d,\"path\":\"%s\",\"alias\":%d,\"written\":%llu,\"size\":%llu",
                       (unsigned long long)u->storage, u->d.format, u->d.width, u->d.height, (int)ok, move_path,
                       (int)moving_for_alias, (unsigned long long)u->written, (unsigned long long)u->d.size);
    ppc.wb_ns += (uint64_t)(now_ns() - t0);
    ppc.wbs++;
    return ok;
}

/**
 * @brief Before a write-back copies an armed image's bytes in with the CPU: its pages are opened in one call as the
 * layer's own write (no fault per page of the exact watch, and not a CPU write); write_back arms them again. A move
 * on the GPU writes guest memory without a fault and needs neither call. An idle armed image is never written back
 * (its bytes are current), so the two calls are paid only by an armed image the GPU draws again and that cannot
 * move on the GPU (a device without guest buffer addresses, a format the move cannot take). Open item: a copy into
 * read-only pages without opening them would make this path free too.
 */
static void wb_open(vimg *u)
{
    if (u->alias_armed && !u->wb_opened) {
        supersede_prot++;
        supersede_cpu_wbs++;
        nvn_watch_release(u->storage, u->d.size);
        u->wb_opened = true;
    }
}

static bool write_back_body(replay *r, vimg *u, bool defer_mirror)
{
    const nvn_tex_desc *d = &u->d;
    if (nvn_vk_sample_bits(d) != VK_SAMPLE_COUNT_1_BIT) {
        wb_open(u);
        return nvn_msaa_write_back(r, u);
    }
    uint32_t component = rgb_component_bytes(d->format);
    if (!component && gpu_moves() && nvn_untile_move(r, u, true)) {
        move_path = "gpu";
        /* The move's write range is noted (nvn_untile_move), so a CPU read of the bytes waits for it
         * (nvn_vk_reading_guest) and GPU work recorded later runs after it; only a mirrored pool, whose bytes reach
         * guest memory by a readback at the wait, is waited for now. */
        bool ok = !nvn_mirror_guest(u->storage, d->size) || nvn_vk_flush(r);
        nvn_watch_touch(u->storage, d->size);
        return ok;
    }
    if (r->begin_failed)
        return false;
    /* Storage in a mirror: the texels move into the mirror on the GPU and reach guest memory by its readback, so the
     * mirror is not sent the same bytes back as a CPU write. */
    if (!component && gpu_moves() && nvn_mirror_guest(u->storage, d->size) && nvn_untile_write_back(r, u)) {
        move_path = defer_mirror ? "gpu mirror" : "gpu";
        bool ok = defer_mirror || nvn_vk_flush(r);
        nvn_watch_touch(u->storage, d->size);
        return ok;
    }
    if (r->begin_failed)
        return false;
    wb_open(u);
    if (d->format == 53 && u->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) &&
        d->target != NVN_TARGET_BUFFER) {
        cpu_move_count(u, true, true);
        move_path = "cpu";
        return ds_move(r, u, true);
    }
    uint32_t bpb, bw, bh;
    if (!nvn_tex_format(d->format, &bpb, &bw, &bh) || d->target == NVN_TARGET_BUFFER ||
        (u->aspect != VK_IMAGE_ASPECT_COLOR_BIT && u->aspect != VK_IMAGE_ASPECT_DEPTH_BIT) ||
        u->format == VK_FORMAT_D32_SFLOAT_S8_UINT || u->format == VK_FORMAT_D24_UNORM_S8_UINT ||
        u->format == VK_FORMAT_X8_D24_UNORM_PACK32)
        return false;
    uint32_t host_bpb = bpb + component;
    VkImageSubresourceRange rr = range_of(u);
    uint64_t total = 0;
    for (uint32_t l = 0; l < rr.levelCount; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1;
        total += (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * host_bpb * rr.layerCount * depth_of(d, l);
    }
    cpu_move_count(u, true, true);
    move_path = "cpu";
    staging s;
    if (!nvn_vk_readback_new(&s, total))
        return false;
    VkBufferImageCopy bic[NVN_TEX_MAX_LEVELS];
    uint64_t at = 0;
    uint32_t n = rr.levelCount < NVN_TEX_MAX_LEVELS ? rr.levelCount : NVN_TEX_MAX_LEVELS;
    for (uint32_t l = 0; l < n; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1, dl = depth_of(d, l);
        bic[l] = (VkBufferImageCopy){ .bufferOffset = at,
                                      .imageSubresource = { .aspectMask = u->aspect,
                                                            .mipLevel = l,
                                                            .layerCount = rr.layerCount },
                                      .imageExtent = { w, h, dl } };
        at += (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * host_bpb * dl * rr.layerCount;
    }
    if (!nvn_vk_begin_report(r, NULL)) {
        nvn_vk_staging_free(&s);
        return false;
    }
    nvn_vk_barrier(g.cb);
    VK(vkCmdCopyImageToBuffer)(g.cb, u->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, n, bic);
    nvn_vk_barrier(g.cb);
    uint8_t *copy = nvn_vk_flush(r) ? nvn_vk_snapshot(s.map, total) : NULL;
    bool ok = copy != NULL;
    at = 0;
    for (uint32_t l = 0; ok && l < n; l++) {
        uint32_t w = d->width >> l ? d->width >> l : 1, h = d->height >> l ? d->height >> l : 1, dl = depth_of(d, l);
        uint64_t layer_bytes = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * host_bpb * dl;
        nvn_region rg = { 0, 0, 0, (int32_t)w, (int32_t)h, (int32_t)dl };
        for (uint32_t k = 0; ok && k < rr.layerCount; k++) {
            uint8_t *layer_data = copy + at + layer_bytes * k;
            if (component)
                rgb_contract(layer_data, (uint64_t)w * h * dl, component);
            ok = nvn_tex_guest_copy(d, r->mem, u->storage, l, k, &rg, layer_data, true);
        }
        at += layer_bytes * rr.layerCount;
    }
    free(copy);
    if (ok)
        nvn_mark_dirty(nvn_guest(r->mem), u->storage, d->size);
    nvn_vk_staging_free(&s);
    return ok;
}

static int written_lo_cmp(const void *a, const void *b)
{
    uint64_t x = gpu_written.range[*(const uint32_t *)a].lo, y = gpu_written.range[*(const uint32_t *)b].lo;
    return x < y ? -1 : x > y;
}

/** @brief nvn_vk_unsaved_over finds the images over a range by binary search unless RELIFT_NVN_WRITTEN_INDEX=0. */
static bool written_index_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_WRITTEN_INDEX", &on, &is_ab);
}

/** @brief Makes gpu_written.by_lo for the list as it is; false when memory runs out. */
static bool written_index(void)
{
    if (gpu_written.by_lo_gen == gpu_written.gen + 1)
        return true;
    if (gpu_written.by_lo_cap < gpu_written.n) {
        uint32_t *p = realloc(gpu_written.by_lo, gpu_written.cap * sizeof *p);
        if (!p)
            return false;
        gpu_written.by_lo = p;
        gpu_written.by_lo_cap = gpu_written.cap;
    }
    gpu_written.longest = 0;
    for (uint32_t i = 0; i < gpu_written.n; i++) {
        gpu_written.by_lo[i] = i;
        if (gpu_written.range[i].hi - gpu_written.range[i].lo > gpu_written.longest)
            gpu_written.longest = gpu_written.range[i].hi - gpu_written.range[i].lo;
    }
    qsort(gpu_written.by_lo, gpu_written.n, sizeof *gpu_written.by_lo, written_lo_cmp);
    gpu_written.by_lo_gen = gpu_written.gen + 1;
    return true;
}

static uint32_t writers_over(uint64_t guest, uint64_t size, vimg **out, uint32_t max, bool unsaved)
{
    uint32_t n = 0;
    const uint64_t end = guest + size;
    bool indexed = written_index_on() && written_index();
    uint32_t at = gpu_written.n;
    if (indexed) {
        uint32_t a = 0, b = gpu_written.n;
        while (a < b) {
            uint32_t m = a + (b - a) / 2;
            if (gpu_written.range[gpu_written.by_lo[m]].lo < end)
                a = m + 1;
            else
                b = m;
        }
        at = a;
    }
    for (uint32_t step = 0; indexed ? at-- > 0 : step < gpu_written.n; step++) {
        uint32_t i = indexed ? gpu_written.by_lo[at] : step;
        if (indexed && gpu_written.range[i].lo + gpu_written.longest <= guest)
            break;
        if (gpu_written.range[i].lo >= end || guest >= gpu_written.range[i].hi)
            continue;
        vimg *u = gpu_written.v[i];
        if (!u->drawn || (unsaved && nvn_vk_wb_current(u)) || cpu_superseded(u))
            continue;
        if (n < max) {
            uint32_t k = n;
            for (; k > 0 && out[k - 1]->drawn > u->drawn; k--)
                out[k] = out[k - 1];
            out[k] = u;
        } else if (max && out[max - 1]->drawn > u->drawn) {
            uint32_t k = max - 1;
            for (; k > 0 && out[k - 1]->drawn > u->drawn; k--)
                out[k] = out[k - 1];
            out[k] = u;
        }
        n++;
    }
    return n;
}

uint32_t nvn_vk_unsaved_over(uint64_t guest, uint64_t size, vimg **out, uint32_t max)
{
    return writers_over(guest, size, out, max, true);
}

int nvn_vk_reading_buffer(replay *r, uint64_t guest, uint64_t size)
{
    vimg *local[32], **v = local;
    uint32_t n = writers_over(guest, size, v, 32, false);
    if (n > 32) {
        v = malloc((size_t)n * sizeof *v);
        if (!v)
            return nvn_vk_stop(r, "out of memory listing images over a buffer read");
        n = writers_over(guest, size, v, n, false);
    }
    int64_t t0 = now_ns();
    bool prof = nvn_gpuprof_on() && g_recording && !RC()->open_pass.open;
    if (prof) nvn_gpuprof_mark_kinds();
    int rc = RL_OK;
    for (uint32_t i = 0; i < n; i++) {
        vimg *u = v[i];

        if (nvn_vk_wb_current(u))
            continue;
        if (nvn_untile_write_back(r, u)) {
            nvn_watch_touch(u->storage, u->d.size);
            nvn_vk_wb_note(u);
            ppc.wbs++;
        } else if (!write_back_impl(r, u, false)) {
            rc = nvn_vk_stop(r, "cannot write back image over buffer at 0x%llx", (unsigned long long)u->storage);
            break;
        }
        wb_buffer++;
    }
    if (prof && g_recording && !RC()->open_pass.open) nvn_gpuprof_mark("write-back (buffer read)");
    ppc.wb_ns += (uint64_t)(now_ns() - t0);
    if (v != local)
        free(v);
    return rc;
}

/**
 * @brief Whether an image copy between u and v moves their bytes unchanged: one guest format, or color images both
 * kept in the host format that has their guest texels' bytes (not a substitute), whose sizes then agree.
 */
static bool copy_keeps_bytes(const vimg *u, const vimg *v)
{
    if (u->d.format == v->d.format)
        return true;
    VkImageAspectFlags a;
    return u->aspect == VK_IMAGE_ASPECT_COLOR_BIT && v->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           u->format == nvn_vk_format(u->d.format, &a) && v->format == nvn_vk_format(v->d.format, &a);
}

/** @brief Lists the other images over any byte of v's storage (vimg.aliases); false with the game stopped. */
/** @brief Counters of the alias machinery since the last report (nvn_vk_alias_dbg_report). */
static struct {
    uint64_t lists, list_walked, list_found, lists_new, lists_epoch;
    uint64_t bump_retire, bump_super, img_retire, img_super, new_added;
    uint64_t syncs, syncs_deferred, sync_aliases_sum, sync_found, steps, copies, guest_moves, skip_fmt, skip_dead,
        written_newer;
    uint64_t sa_calls, sa_listed;
} adbg;

/** @brief Alias lists made (list_aliases) and sync steps taken (a source found) since boot, for tests. */
static uint64_t alias_lists_made, alias_sync_steps;

static bool list_aliases(replay *r, vimg *v)
{
    alias_lists_made++;
    adbg.lists++;
    adbg.list_walked += g.nimages;
    if (v->alias_epoch)
        adbg.lists_epoch++;
    else
        adbg.lists_new++;
    {
        uint32_t n = 0;
        for (uint32_t i = 0; i < g.nimages; i++)
            n += g.images[i] != v && overlaps(g.images[i], v);
        vimg **a = n ? realloc(v->aliases, n * sizeof *a) : NULL;
        if (n && !a) {
            nvn_vk_stop(r, "out of memory listing the images over texture storage 0x%llx", (unsigned long long)v->storage);
            return false;
        }
        if (!n)
            free(v->aliases);
        v->aliases = a;
        v->naliases = 0;
        for (uint32_t i = 0; i < g.nimages; i++)
            if (g.images[i] != v && overlaps(g.images[i], v))
                v->aliases[v->naliases++] = g.images[i];
        v->alias_epoch = g.alias_epoch + 1;
        adbg.list_found += v->naliases;
    }
    return true;
}

static vimg *sync_from(replay *r, vimg *v);

static vimg *sync_alias(replay *r, vimg *v)
{
    /* Even a sync with no copy publishes stamps and can rebuild an alias list. Texture-set hits
     * defer this call to join; a pending attachment must fall back to serial replay. */
    if (NVN_OWNER("an image alias to sync"))
        return NULL;
    v->used_present = g.presents;
    if (!nvn_texset_syncing())
        v->hot_present = g.presents;
    if (v->sync_pending)
        adbg.syncs_deferred++;
    v->sync_pending = false;
    return sync_from(r, v);
}

static vimg *defer_sync(vimg *v)
{
    if (NVN_OWNER("defer image sync"))
        return NULL;
    v->used_present = v->hot_present = g.presents;
    if (!v->sync_pending) {
        v->sync_pending = true;
        nvn_texset_image_event(v);
    }
    return v;
}

/** @brief The image pairs whose bytes went through the guest (a write-back and an upload) rather than a GPU copy, counted for the GPU profile. */
static struct alias_pair {
    uint32_t sfmt, sw, sh, vfmt, vw, vh;
    uint64_t n, bytes;
} alias_pairs[24];
static uint32_t n_alias_pairs;

static void alias_pair_count(const vimg *src, const vimg *v)
{
    wb_by_alias++;
    struct alias_pair *p = NULL;
    /* A pair left with no count by the last report gives its place to a new one, so the table keeps up. */
    for (uint32_t i = 0; n_alias_pairs == 24 && i < n_alias_pairs; i++)
        if (!alias_pairs[i].n)
            alias_pairs[i] = alias_pairs[--n_alias_pairs];
    for (uint32_t i = 0; i < n_alias_pairs && !p; i++)
        if (alias_pairs[i].sfmt == src->d.format && alias_pairs[i].sw == src->d.width && alias_pairs[i].sh == src->d.height &&
            alias_pairs[i].vfmt == v->d.format && alias_pairs[i].vw == v->d.width && alias_pairs[i].vh == v->d.height)
            p = &alias_pairs[i];
    if (!p && n_alias_pairs < 24)
        *(p = &alias_pairs[n_alias_pairs++]) = (struct alias_pair){ src->d.format, src->d.width, src->d.height,
                                                                   v->d.format, v->d.width, v->d.height, 0, 0 };
    if (p) {
        p->n++;
        p->bytes += src->d.size;
    }
}

/** @brief Images nvn_vk_arm_aliases armed since the last alias report. */
static uint64_t armed_count;

/** @brief Images cpu_superseded found: [0] the CPU wrote every page, [1] only some (alias report). */
static struct {
    uint64_t n[2];
} superseded;

void nvn_vk_alias_report(double frames)
{
    nvn_vk_op_times_report(frames);
    nvn_vk_pass_report(frames);
    nvn_draw_cond_report(frames);
    nvn_draw_mesh_ind_report(frames);
    nvn_draw_store_report(frames);
    nvn_draw_reach_report(frames);
    nvn_vk_spec_report(frames);
    nvn_vk_mark_sites_report(frames);
    nvn_sync_wait_report(frames);
    uint64_t why[3];
    nvn_watch_why(why);
    rl_log(RL_LOG_INFO, "nvn", "texture watches answered changed per present: %.1f not on, %.1f mappings changed, %.1f a page written",
           (double)why[0] / frames, (double)why[1] / frames, (double)why[2] / frames);
    {
        /* The guest map changes since the last report, from the vm's changes ring (the newest 4 named). */
        static uint64_t gen_was;
        uint64_t now = __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE);
        if (gen_was && now != gen_was) {
            char buf[400];
            int w = 0;
            for (uint64_t gn = now; gn > gen_was && gn + 4 > now && w < (int)sizeof buf - 60; gn--) {
                const rl_vm_change *ch = &NVN_VM_CHANGES[gn % RL_VM_CHANGES];
                if (ch->gen == gn)
                    w += snprintf(buf + w, sizeof buf - (size_t)w, " 0x%llx+0x%llx", (unsigned long long)ch->addr,
                                  (unsigned long long)ch->size);
            }
            buf[w] = 0;
            rl_log(RL_LOG_INFO, "nvn", "guest map changes per present: %.1f; newest:%s", (double)(now - gen_was) / frames,
                   w ? buf : " (not in the ring)");
        }
        gen_was = now;
    }
    static uint64_t c1d_was, c1c_was;
    uint64_t c1d, c1c;
    nvn_draw_c1_counts(&c1d, &c1c);
    rl_log(RL_LOG_INFO, "nvn", "driver bank c[1] per present: %.1f bound from the pool, %.1f copied", (double)(c1d - c1d_was) / frames,
           (double)(c1c - c1c_was) / frames);
    c1d_was = c1d;
    c1c_was = c1c;
    static uint64_t sm_was, sw_was;
    uint64_t sm, sw;
    nvn_draw_set_counts(&sm, &sw);
    rl_log(RL_LOG_INFO, "nvn", "descriptor sets per present: %.1f allocated, %.1f descriptor writes", (double)(sm - sm_was) / frames,
           (double)(sw - sw_was) / frames);
    sm_was = sm;
    sw_was = sw;
    {
        static uint64_t si0[6];
        rl_log(RL_LOG_INFO, "nvn",
               "submits with nothing recorded per present: %.1f deferred readback, %.1f staging in use, %.1f landing, "
               "%.1f readback pending, %.1f copying mirrors back, %.1f returned at once",
               (double)(submit_idle_why[0] - si0[0]) / frames, (double)(submit_idle_why[1] - si0[1]) / frames,
               (double)(submit_idle_why[2] - si0[2]) / frames, (double)(submit_idle_why[3] - si0[3]) / frames,
               (double)(submit_idle_why[4] - si0[4]) / frames, (double)(submit_idle_why[5] - si0[5]) / frames);
        memcpy(si0, submit_idle_why, sizeof si0);
        static uint64_t ub0[4];
        if (ub_stat[0] + ub_stat[2] + ub_stat[3] != ub0[0] + ub0[2] + ub0[3])
            rl_log(RL_LOG_INFO, "nvn",
                   "uniform reads per present while the batch held uniform updates: %.1f laid over guest memory (%.1f "
                   "differed from the device's), %.1f submitted the batch, %.1f found it submitted by their wait",
                   (double)(ub_stat[0] - ub0[0]) / frames, (double)(ub_stat[1] - ub0[1]) / frames,
                   (double)(ub_stat[2] - ub0[2]) / frames, (double)(ub_stat[3] - ub0[3]) / frames);
        memcpy(ub0, ub_stat, sizeof ub0);
    }
    rl_log(RL_LOG_INFO, "nvn", "write-backs per present: %.1f through write_back (%.1f asked by an alias sync, %.1f multisample), %.1f for a buffer read; %.1f dead alias sources skipped",
           (double)wb_total / frames, (double)wb_by_alias / frames, (double)wb_msaa / frames, (double)wb_buffer / frames,
           (double)dead_skips / frames);
    dead_skips = 0;
    wb_total = wb_by_alias = wb_msaa = wb_buffer = 0;
    for (uint32_t k = 0; k < 6; k++) {
        uint32_t b = 24;
        for (uint32_t i = 0; i < n_alias_pairs; i++)
            if (alias_pairs[i].n && (b == 24 || alias_pairs[i].n > alias_pairs[b].n))
                b = i;
        if (b == 24)
            break;
        struct alias_pair *p = &alias_pairs[b];
        rl_log(RL_LOG_INFO, "nvn", "alias through guest bytes %6.1f per present, %7.2f MiB per present: format %u %ux%u written, read as format %u %ux%u",
               (double)p->n / frames, (double)p->bytes / frames / 1048576.0, p->sfmt, p->sw, p->sh, p->vfmt, p->vw, p->vh);
        p->n = 0;
        p->bytes = 0;
    }
    if (superseded.n[0] || superseded.n[1] || armed_count)
        rl_log(RL_LOG_INFO, "nvn",
               "images the GPU drew with a texture made over them since the last line: %llu armed; of the armed, the CPU "
               "then wrote (never written back) %llu wholly, %llu in part",
               (unsigned long long)armed_count, (unsigned long long)superseded.n[0],
               (unsigned long long)superseded.n[1]);
    superseded.n[0] = superseded.n[1] = 0;
    armed_count = 0;
    if (gap_syncs)
        rl_log(RL_LOG_INFO, "nvn",
               "%.2f syncs per present from an unwatched target drawn under %u presents ago into a texture the GPU never "
               "wrote (a CPU write there since the draw would be lost)",
               (double)gap_syncs / frames, IDLE_PRESENTS);
    gap_syncs = 0;
    for (uint32_t k = 0; k < 8; k++) {
        struct cpu_move *b = NULL;
        for (uint32_t i = 0; i < CPU_MOVES; i++)
            if (cpu_moves[i].n && (!b || cpu_moves[i].n > b->n))
                b = &cpu_moves[i];
        if (!b)
            break;
        rl_log(RL_LOG_INFO, "nvn", "texels moved on the CPU %6.1f per present (%.1f waited for the device): %s for %s, format %u %ux%u, the GPU move refused: %s",
               (double)b->n / frames, (double)b->waited / frames, b->wb ? "write-back" : "upload",
               b->alias ? "an alias sync" : "another reader", b->fmt, b->w, b->h, b->why);
        b->n = 0;
        b->waited = 0;
    }
    for (uint32_t i = 0; i < CPU_MOVES; i++)
        cpu_moves[i].n = cpu_moves[i].waited = 0;
}

static uint64_t arm_generation;
#define ARM_MEMO_SIZE 16u
static _Thread_local struct {
    uint64_t lo, size, generation, mapping;
} arm_memo[ARM_MEMO_SIZE];

static void arm_invalidate(void) { __atomic_add_fetch(&arm_generation, 1, __ATOMIC_RELEASE); }

/**
 * @brief Whether the guest CPU wrote a whole page of u's storage after the GPU last wrote u: the guest reused the
 * memory (a glyph cache filled over a render target it is done with), so none of u's bytes may be written back, for
 * any reader: a write-back moves all of them, over the CPU's too. Needs the exact write watch nvn_vk_arm_aliases
 * starts on u's storage when a texture is made over it; remembered until the GPU writes u again (vimg.cpu_newer). Eden's texture cache follows the same rule:
 * a CPU write into an image's memory marks it CPU-modified, and a CPU-modified overlap is never a copy source when
 * images over the same memory are joined (texture_cache.h WriteMemory and the join's overlap copies; design only).
 */
void nvn_vk_arm_aliases(uint64_t lo, uint64_t size)
{
    if (!size || !__atomic_load_n(&g.ok, __ATOMIC_ACQUIRE) || !__atomic_load_n(&gpu_written.n, __ATOMIC_ACQUIRE))
        return;
    /* most buffers the game makes lie where no image the GPU wrote ever was: no lock taken for them */
    bool near = false;
    for (uint64_t g2 = lo >> WRITTEN_REGION_SHIFT; !near && g2 <= (lo + size - 1) >> WRITTEN_REGION_SHIFT; g2++)
        near = __atomic_load_n(&written_regions[(g2 / 64) % WRITTEN_REGION_WORDS], __ATOMIC_ACQUIRE) >> (g2 % 64) & 1;
    if (!near)
        return;
    uint32_t memo = (uint32_t)((lo >> 12) ^ (lo >> 24) ^ (size >> 6)) & (ARM_MEMO_SIZE - 1);
    if (arm_memo[memo].lo == lo && arm_memo[memo].size == size &&
        arm_memo[memo].generation == __atomic_load_n(&arm_generation, __ATOMIC_ACQUIRE) &&
        arm_memo[memo].mapping == __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE))
        return;
    /* Taken as a present takes it: a replay in progress parks at its next command boundary, where the list and the
     * images' watches are as between two commands, instead of the game thread waiting for the whole replay. */
    static int yield_on = -1;
    static int8_t yield_ab = -1;
    bool yield = nvn_flag_on("RELIFT_NVN_ARM_YIELD", &yield_on, &yield_ab);
    if (yield)
        nvn_present_lock();
    else
        nvn_lock();
    uint64_t hi = lo + size;
    uint64_t mapping = __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < gpu_written.n; i++) {
        vimg *u = gpu_written.v[i];
        if (gpu_written.range[i].lo >= hi || lo >= gpu_written.range[i].hi || !u->written)
            continue;
        if (u->alias_armed) {
            u->armed_idle = false;
            continue;
        }
        watch_storage_exact(u);
        u->gpu_wstamp = nvn_watch_now();
        u->cpu_newer = false;
        u->alias_armed = true;
        armed_count++;
    }
    arm_memo[memo].lo = lo;
    arm_memo[memo].size = size;
    arm_memo[memo].mapping = mapping;
    arm_memo[memo].generation = __atomic_load_n(&arm_generation, __ATOMIC_ACQUIRE);
    if (yield)
        nvn_present_unlock();
    else
        nvn_unlock();
}


void nvn_vk_arm_idle(void)
{
    for (uint32_t i = 0; i < gpu_written.n; i++) {
        vimg *u = gpu_written.v[i];
        if (u->alias_armed || !u->written || u->drawn_present + IDLE_PRESENTS >= g.presents)
            continue;
        watch_storage_exact(u);
        u->gpu_wstamp = nvn_watch_now();
        u->cpu_newer = false;
        arm_invalidate();
        u->alias_armed = true;
        u->armed_idle = true;
        armed_count++;
    }
}

static bool cpu_superseded(vimg *u)
{
    if (u->cpu_newer)
        return true;
    if (!u->alias_armed || !u->watch.on || !u->written || !nvn_watch_cpu_after(u->storage, u->d.size, u->gpu_wstamp))
        return false;
    u->cpu_newer = true;
    uint64_t pages, cpu;
    nvn_watch_cpu_pages(u->storage, u->d.size, u->gpu_wstamp, &pages, &cpu);
    bool part = cpu < pages;
    superseded.n[part]++;
    static uint32_t told[2];
    if (told[part] < 16) {
        told[part]++;
        rl_log(RL_LOG_INFO, "nvn",
               "texture storage 0x%llx (format %u, %ux%u): the CPU wrote %llu of its %llu pages after the GPU last "
               "drew it; the GPU's older bytes are not written back over the CPU's%s",
               (unsigned long long)u->storage, u->d.format, u->d.width, u->d.height, (unsigned long long)cpu,
               (unsigned long long)pages, part ? " (a read takes the guest's bytes for the rest too)" : "");
    }
    return true;
}

/** @brief Whether a sync skips dead targets (target_dead); -1 until read. */
static int dead_on = 1;

void nvn_vk_dead_targets_force(int on) { dead_on = on; }

static bool overwrites(const vimg *w, const vimg *u)
{
    const nvn_tex_desc *a = &w->d, *b = &u->d;
    VkRect2D rect = w->overwrite.rect;
    uint32_t l = w->overwrite.level;
    if (w->drawn <= u->drawn || !w->overwrite.layers || rect.offset.x || rect.offset.y ||
        rect.extent.height < b->height || b->target != 1 || b->levels > 1 || b->samples > 1 ||
        (a->target != 1 && a->target != 4) || a->samples > 1 || l >= NVN_TEX_MAX_LEVELS)
        return false;
    uint64_t first = w->storage + a->level_offset[l] + w->overwrite.layer * a->layer_stride;
    if (u->storage < first || (u->storage != first &&
        (!a->layer_stride || (u->storage - first) % a->layer_stride ||
         (u->storage - first) / a->layer_stride >= w->overwrite.layers)))
        return false;
    uint32_t abpb, aw, ah, bbpb, bw, bh;
    if (!nvn_tex_format(a->format, &abpb, &aw, &ah) || !nvn_tex_format(b->format, &bbpb, &bw, &bh) ||
        aw != 1 || ah != 1 || bw != 1 || bh != 1 || (uint64_t)rect.extent.width * abpb < (uint64_t)b->width * bbpb)
        return false;
    uint64_t arow = (uint64_t)(a->width >> l ? a->width >> l : 1) * abpb, brow = (uint64_t)b->width * bbpb;
    if (!a->block_h || !b->block_h)
        return !a->block_h && !b->block_h && (a->stride ? a->stride : arow) == (b->stride ? b->stride : brow);
    uint32_t ag, bg, depth;
    nvn_tex_level_blocks(a, l, &ag, &depth);
    nvn_tex_level_blocks(b, 0, &bg, &depth);
    return ag == bg && (arow + 63) / 64 == (brow + 63) / 64;
}

static bool target_dead(replay *r, vimg *u)
{
    if (!dead_on || (u->alias_epoch != g.alias_epoch + 1 && !list_aliases(r, u)))
        return false;
    for (uint32_t i = 0; i < u->naliases; i++)
        if (overwrites(u->aliases[i], u) && !cpu_superseded(u->aliases[i]))
            return true;
    return false;
}
static int one_upload_on = -1;
static int8_t one_upload_ab = -1;

static int refill_on = -1;
void nvn_vk_alias_refill_force(int on) { refill_on = on; }

/** @brief Only the GPU write just recorded proves the source still owns every byte of the covered range. */
static bool alias_move(replay *r, vimg *v, vimg *src, bool once)
{
    static int8_t ab_refill = -1;
    uint64_t address = 0;
    if (!once && !src->sync_pending && src->storage == v->storage && src->d.size == v->d.size &&
        gpu_moves() && !nvn_flash_on() && !getenv("RELIFT_NVN_DUMP_UPLOAD")) {
        address = nvn_untile_mirror_address(v);
        if (address && address != nvn_untile_mirror_address(src))
            address = 0;
    }
    uint64_t before = wb_count;
    if (!write_back_impl(r, src, address != 0))
        return false;
    if (src->wb_seq > before)
        nvn_ab_ctr[6]++;
    if (once)
        return true;
    if (src->wb_seq > before && !strcmp(move_path, "gpu mirror"))
        return upload_from(r, v, TX_ALIAS, NULL, address);
    bool fresh = src->wb_seq > before && !strcmp(move_path, "gpu") &&
                 nvn_flag("RELIFT_NVN_ALIAS_REFILL", &refill_on, &ab_refill);
    return upload_from(r, v, TX_ALIAS, fresh ? src : NULL, 0);
}

void nvn_vk_alias_one_upload_force(int on) { one_upload_on = on; }

/**
 * @brief RELIFT_NVN_ALIAS_ONE_UPLOAD=1: a sync that takes several images through the guest bytes writes each back
 * in turn and fills v from the bytes once, after the last (or before an image copy step), instead of after each:
 * every fill takes v's whole storage, so only the last one's texels were kept anyway.
 */
static bool one_upload(void) { return nvn_flag("RELIFT_NVN_ALIAS_ONE_UPLOAD", &one_upload_on, &one_upload_ab); }

/** @brief Fills v from its guest bytes for an alias sync whose fill was put off; false with the game stopped. */
static bool alias_fill(replay *r, vimg *v, const vimg *src)
{
    moving_for_alias = true;
    bool ok = upload(r, v, TX_ALIAS);
    moving_for_alias = false;
    if (!ok)
        nvn_vk_stop(r,
                    "texture storage 0x%llx (format %u, %ux%u) was written as format %u, %ux%u, which cannot "
                    "be read back into the guest's layout",
                    (unsigned long long)v->storage, v->d.format, v->d.width, v->d.height, src->d.format,
                    src->d.width, src->d.height);
    return ok;
}

static vimg *sync_from(replay *r, vimg *v)
{
    adbg.syncs++;
    if (v->alias_epoch != g.alias_epoch + 1 && !list_aliases(r, v))
        return NULL;
    if (v->written == g.write_stamp)
        return v;
    adbg.sync_aliases_sum += v->naliases;
    uint64_t newest = v->written, direct = v->written, indirect = 0;
    for (uint32_t i = 0; i < v->naliases; i++) {
        vimg *u = v->aliases[i];
        if (u->drawn <= v->written || cpu_superseded(u))
            continue;
        adbg.written_newer++;
        if (u->drawn > newest)
            newest = u->drawn;
        if (u->storage != v->storage || !same_rows(&u->d, &v->d) || !copy_keeps_bytes(u, v)) {
            if (u->drawn > indirect)
                indirect = u->drawn;
        } else if (dead_on && u->d.height >= v->d.height && u->drawn > direct) {
            direct = u->drawn;
        }
    }
    if (newest == v->written)
        return v;
    v->black_border = false;
    adbg.sync_found++;
    bool guest = indirect > direct;
    bool once = one_upload();
    uint64_t since = guest ? 0 : direct > v->written ? direct - 1 : v->written;
    const vimg *unfilled = NULL;
    while (since < newest) {
        vimg *src = NULL;
        for (uint32_t i = 0; i < v->naliases + (unsigned)guest; i++) {
            vimg *u = i == v->naliases ? v : v->aliases[i];
            if (u->drawn > since && (!src || u->drawn < src->drawn) && !cpu_superseded(u))
                src = u;
        }
        if (!src)
            break;
        since = src->drawn;
        if (target_dead(r, src)) {
            adbg.skip_dead++;
            dead_skips++;
            continue;
        }
        if (!guest) {
            uint32_t rows = src->d.height < v->d.height ? src->d.height : v->d.height;
            bool replaced = false;
            for (uint32_t i = 0; i < v->naliases; i++) {
                vimg *u = v->aliases[i];
                if (u->drawn > since && u->d.height >= rows && !cpu_superseded(u)) {
                    replaced = true;
                    break;
                }
            }
            if (replaced)
                continue;
        }
        adbg.steps++;
        alias_sync_steps++;
        if (!src->alias_armed && !v->written && src->drawn_present + IDLE_PRESENTS >= g.presents)
            gap_syncs++;
        image_watch(v, guest ? "alias via guest bytes" : "alias copy", src);
        if (!guest) {
            uint32_t h = src->d.height < v->d.height ? src->d.height : v->d.height;
            if (!nvn_vk_begin_report(r, NULL))
                return NULL;
            nvn_vk_barrier(g.cb);
            VkImageCopy ic = { { src->aspect, 0, 0, 1 }, { 0, 0, 0 }, { v->aspect, 0, 0, 1 }, { 0, 0, 0 },
                               { v->d.width, h, 1 } };
            VK(vkCmdCopyImage)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, v->image, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
            nvn_vk_barrier(g.cb);
            ppc.gpu_alias++;
            adbg.copies++;
            if (NVN_ATTR_ON())
                nvn_attr_mark("sync_from: copy+barriers");
            if (nvn_flash_on()) {
                nvn_trace_note("alias", "\"storage\":\"0x%llx\",\"from_format\":%u,\"to_format\":%u,\"rows\":%u",
                               (unsigned long long)v->storage, src->d.format, v->d.format, h);
                nvn_flash_wrote(v, 0, 0);
                nvn_flash_thumbs(r, "alias");
            }
        } else {
            alias_pair_count(src, v);
            moving_for_alias = true;
            bool delay = once || since <= v->drawn;
            bool moved = alias_move(r, v, src, delay);
            moving_for_alias = false;
            unfilled = delay ? src : NULL;
            adbg.guest_moves++;
            if (NVN_ATTR_ON())
                nvn_attr_mark("sync_from: guest move");
            if (!moved) {
                nvn_vk_stop(r,
                            "texture storage 0x%llx (format %u, %ux%u) was written as format %u, %ux%u, which cannot "
                            "be read back into the guest's layout",
                            (unsigned long long)v->storage, v->d.format, v->d.width, v->d.height, src->d.format,
                            src->d.width, src->d.height);
                return NULL;
            }
        }
    }
    if (unfilled && !alias_fill(r, v, unfilled))
        return NULL;
    if (!v->written && newest && (!v->alias_armed || v->armed_idle))
        arm_invalidate();
    v->written = newest;
    return v;
}

/** @brief RELIFT_NVN_ALIAS_KEEP (dev builds; always on in player packages): see alias_keep_retired. -1 until read. */
static int alias_keep_forced = -1;

void nvn_vk_alias_keep_force(int on)
{
    alias_keep_forced = on;
#if defined(RL_NO_DEBUG_STUB)
    (void)alias_keep_forced;
#endif
}

static bool alias_keep_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    if (alias_keep_forced >= 0)
        return alias_keep_forced;
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_ALIAS_KEEP", &on, &is_ab) != 0;
#endif
}

/** @brief Takes v out of every current alias list that holds it, keeping each list's order. */
static void alias_unlist(vimg *v)
{
    uint64_t cur = g.alias_epoch + 1;
    bool mine = v->alias_epoch == cur;
    uint32_t n = mine ? v->naliases : g.nimages;
    for (uint32_t k = 0; k < n; k++) {
        vimg *u = mine ? v->aliases[k] : g.images[k];
        if (u == v || u->alias_epoch != cur || !overlaps(u, v))
            continue;
        uint32_t w = 0;
        for (uint32_t i = 0; i < u->naliases; i++)
            if (u->aliases[i] != v)
                u->aliases[w++] = u->aliases[i];
        u->naliases = w;
    }
    v->alias_epoch = 0;
}

/**
 * @brief After images left g.images (the last `count` of g.retired): with RELIFT_NVN_ALIAS_KEEP each current alias
 * list drops them and stays current, which is exactly what listing it again over g.images would give (the overlap
 * relation of the images left is unchanged, and the order of g.images is kept); without it every list is made again
 * when next read (alias_epoch moves). A retired image's own list is made again if it is ever read. Measured
 * (oot-alias2 d1, 3090): one supersede every ~30 presents made ~21 lists a present again at ~36 us each, 0.77 ms.
 */
static void alias_keep_retired(uint32_t count)
{
    if (!alias_keep_on()) {
        g.alias_epoch++;
        return;
    }
    for (uint32_t i = g.nretired - count; i < g.nretired; i++)
        alias_unlist(g.retired[i]);
}

uint32_t nvn_vk_alias_lists_check(void)
{
    uint32_t bad = 0;
    for (uint32_t k = 0; k < g.nimages; k++) {
        vimg *v = g.images[k];
        if (v->alias_epoch != g.alias_epoch + 1)
            continue;
        uint32_t n = 0;
        bool ok = true;
        for (uint32_t i = 0; i < g.nimages && ok; i++) {
            vimg *u = g.images[i];
            if (u == v || !overlaps(u, v))
                continue;
            ok = n < v->naliases && v->aliases[n] == u;
            n++;
        }
        bad += !ok || n != v->naliases;
    }
    return bad;
}

void nvn_vk_alias_counts(uint64_t *lists, uint64_t *steps)
{
    *lists = alias_lists_made;
    *steps = alias_sync_steps;
}

void nvn_vk_alias_transfers(uint64_t *copies, uint64_t *dead)
{
    *copies = adbg.copies;
    *dead = adbg.skip_dead;
}

/** @brief Takes v out of the images the GPU has written (it is retired or freed). */
static void unlist_written(vimg *v)
{
    uint32_t i = v->written_at;
    if (!i)
        return;
    vimg *last = gpu_written.v[--gpu_written.n];
    gpu_written.v[i - 1] = last;
    gpu_written.range[i - 1] = gpu_written.range[gpu_written.n];
    last->written_at = i;
    v->written_at = 0;
    gpu_written.gen++;
}

bool nvn_vk_unmap_images(rl_ctx *c, const uint8_t *mem, uint64_t guest, uint64_t size)
{
    if (!size || guest > UINT64_MAX - size)
        return true;
    bool found = false;
    for (uint32_t i = 0; i < g.nimages; i++) {
        vimg *v = g.images[i];
        if (v->storage < guest + size && guest < v->storage + v->d.size) {
            found = true;
            break;
        }
    }
    if (!found)
        return true;
    nvn_gfx st = {0};
    replay r = { .c = c, .mem = mem, .st = &st };
    if (nvn_vk_reading_buffer(&r, guest, size) != RL_OK || !nvn_vk_flush(&r) ||
        !nvn_vk_reading_guest(guest, size))
        return false;
    for (uint32_t i = 0; i < g.nimages; i++) {
        vimg *v = g.images[i];
        if (v->storage >= guest + size || guest >= v->storage + v->d.size)
            continue;
        unlist_written(v);
        v->written = v->drawn = 0;
        v->sync_pending = false;
        v->hash_frame = 0;
        v->hash_unknown = true;
        v->cpu_newer = false;
    }
    nvn_texset_touch();
    nvn_texset_touch_rare();
    return true;
}

void nvn_vk_written(vimg *v)
{
    if (nvn_spec_guard((nvn_effect){ .kind = NVN_IMAGE_WRITE, .image_write.image = v }))
        return;
    if (v->armed_idle || (!v->alias_armed && !(v->written && v->written_at)))
        arm_invalidate();
    v->sync_pending = false;
    v->black_border = false;
    v->written = v->drawn = ++g.write_stamp;
    memset(&v->overwrite, 0, sizeof v->overwrite);
    v->drawn_present = g.presents;
    if (!v->d.size)
        return;
    /* a target armed while idle (nvn_vk_arm_idle) is live again: its watch goes until it is idle once more, so a
     * target drawn every frame makes no protection calls */
    if (v->armed_idle) {
        v->armed_idle = false;
        v->alias_armed = false;
        supersede_prot++;
        nvn_watch_release(v->storage, v->d.size);
        v->watch.on = false;
        nvn_texset_image_event(v);
    }
    /* The other order of the alias: at its first GPU write, an image over a texture the CPU fills (one the GPU never
     * wrote, made before it) is armed too, once, as nvn_vk_arm_aliases arms it for a texture made after it. A texture
     * of its size at its start is a view of it (another format to sample it through), not one the CPU fills. */
    if (!v->alias_checked) {
        v->alias_checked = true;
        for (uint32_t i = 0; i < g.nimages && !v->alias_armed; i++) {
            vimg *a = g.images[i];
            if (a != v && !a->written && overlaps(a, v) && !(a->storage == v->storage && a->d.width == v->d.width && a->d.height == v->d.height)) {
                watch_storage_exact(v);
                v->alias_armed = true;
                armed_count++;
            }
        }
    }
    /* The bytes the GPU made are newer than the guest's again; an armed image keeps its exact watch for the CPU's
     * next write (cpu_superseded), an image nothing was made over has none and costs nothing here. */
    if (v->alias_armed) {
        /* pages a CPU write opened since the last draw are armed again, or the next CPU write to them goes unseen */
        if (!v->watch.on || !v->watch.exact || nvn_watch_cpu_opened_after(v->storage, v->d.size, v->gpu_wstamp))
            watch_storage_exact(v);
        v->gpu_wstamp = nvn_watch_now();
    }
    v->cpu_newer = false;
    image_watch(v, "written", NULL);
    if (v->written_at)
        return;
    if (gpu_written.n == gpu_written.cap) {
        uint32_t cap = gpu_written.cap ? 2 * gpu_written.cap : 256;
        vimg **p = realloc(gpu_written.v, cap * sizeof *p);
        void *rg = p ? realloc(gpu_written.range, cap * sizeof *gpu_written.range) : NULL;
        if (p)
            gpu_written.v = p;
        if (!p || !rg) {
            (void)rl_report_unknown(0x4e564e5752495454ull, "nvn",
                                    "out of memory listing the images the GPU wrote: a buffer read over one sees older bytes");
            return;
        }
        gpu_written.range = rg;
        gpu_written.cap = cap;
    }
    gpu_written.range[gpu_written.n].lo = v->storage;
    gpu_written.range[gpu_written.n].hi = v->storage + v->d.size;
    for (uint64_t g2 = v->storage >> WRITTEN_REGION_SHIFT; g2 <= (v->storage + v->d.size - 1) >> WRITTEN_REGION_SHIFT; g2++)
        __atomic_fetch_or(&written_regions[(g2 / 64) % WRITTEN_REGION_WORDS], 1ull << (g2 % 64), __ATOMIC_RELEASE);
    gpu_written.v[gpu_written.n++] = v;
    v->written_at = gpu_written.n;
    gpu_written.gen++;
}

static void written_rect(vimg *v, uint32_t level, uint32_t layer, uint32_t layers, VkRect2D rect)
{
    if (nvn_spec_guard((nvn_effect){ .kind = NVN_IMAGE_RECT,
        .image_write = { v, level, layer, layers, rect.offset.x, rect.offset.y, rect.extent.width, rect.extent.height } }))
        return;
    nvn_vk_written(v);
    v->overwrite.level = level;
    v->overwrite.layer = layer;
    v->overwrite.layers = layers;
    v->overwrite.rect = rect;
}

static vimg *image_of_desc(replay *r, const nvn_tex_desc *d, uint64_t tex, bool target);

#define MAX_QUEUES 16u

typedef struct serial_queue_state {
    uint64_t queue;
    nvn_gfx *st;
    uint8_t *zcull;
    size_t zcull_size;
} serial_queue_state;

static serial_queue_state queues[MAX_QUEUES];

static serial_queue_state *serial_queue(uint64_t queue)
{
    for (uint32_t i = 0; i < MAX_QUEUES && queues[i].st; i++)
        if (queues[i].queue == queue)
            return &queues[i];
    return NULL;
}

void nvn_vk_zcull_queue_reset(uint64_t queue)
{
    nvn_lock();
    serial_queue_state *owner = serial_queue(queue);
    if (owner) {
        free(owner->zcull);
        owner->zcull = NULL;
        owner->zcull_size = 0;
    }
    nvn_unlock();
}

/** @brief Whether draw state or the open render pass still names image v. */
static bool image_named(const vimg *v)
{
    for (uint32_t i = 0; i <= MAX_RT; i++)
        if (RC()->open_pass.open && RC()->open_pass.images[i] == v)
            return true;
    for (uint32_t q = 0; q < MAX_QUEUES && queues[q].st; q++) {
        const nvn_gfx *st = queues[q].st;
        if (st->depth.v == v)
            return true;
        for (uint32_t i = 0; i < MAX_RT; i++)
            if (st->color[i].v == v)
                return true;
    }
    return false;
}

/**
 * @brief Frees the retired images whose last batch has finished and that no state names; an image state still names
 * waits for the batch after the one being recorded, since a draw may use it again.
 */
static void reap_retired(void)
{
    if (!g.nretired)
        return;
    uint64_t finished = nvn_vk_finished(), next = nvn_vk_submitted() + 1;
    uint32_t n = 0;
    for (uint32_t i = 0; i < g.nretired; i++) {
        vimg *v = g.retired[i];
        if (finished < v->retire_after) {
            g.retired[n++] = v;
        } else if (image_named(v)) {
            v->retire_after = next;
            g.retired[n++] = v;
        } else {
            nvn_texset_image_gone(v);
            nvn_trace_image_gone(v);
            nvn_flash_image_gone(v);
            if (nvn_flash_on())
                nvn_trace_note("image_free", "\"storage\":\"0x%llx\",\"format\":%u", (unsigned long long)v->storage,
                               v->d.format);
            image_free(v, true);
        }
    }
    g.nretired = n;
}

static bool retire_images(replay *r)
{
    if (NVN_OWNER("retire images"))
        return false;
    reap_retired();
    while (nreusable && g.presents - reusable[0].present > REUSE_PRESENTS)
        reuse_release_oldest();
    uint64_t removed = nvn_obj_pools_removed();
    if (removed == g.pools_seen)
        return true;
    for (uint32_t i = 0; i < g.nimages; i++) {
        vimg *v = g.images[i];
        if (!v->pool_serial || nvn_obj_serial(v->d.pool, NVN_POOL) == v->pool_serial ||
            !v->drawn || cpu_superseded(v))
            continue;
        for (uint32_t j = 0; j < g.nimages; j++) {
            vimg *u = g.images[j];
            if (u != v && u->image && u->written < v->drawn && overlaps(u, v) && (!r || !sync_from(r, u)))
                return false;
        }
    }
    g.pools_seen = removed;
    uint32_t n = 0, listed = g.nretired;
    uint64_t next = nvn_vk_submitted() + 1;
    for (uint32_t i = 0; i < g.nimages; i++) {
        vimg *v = g.images[i];
        if (!v->pool_serial || nvn_obj_serial(v->d.pool, NVN_POOL) == v->pool_serial) {
            g.images[n++] = v;
            continue;
        }
        if (g.nretired == g.capretired) {
            uint32_t cap = g.capretired ? 2 * g.capretired : 64;
            vimg **grown = realloc(g.retired, cap * sizeof *grown);
            if (!grown)
                continue;
            g.retired = grown;
            g.capretired = cap;
        }
        v->retire_after = next;
        unlist_written(v);
        g.retired[g.nretired++] = v;
    }
    uint32_t went = g.nimages - n;
    g.nimages = n;
    if (went) {
        g.image_epoch++;
        /* an image left out of g.retired (out of memory) is in no list of its own: every list is made again */
        if (g.nretired - listed == went)
            alias_keep_retired(went);
        else
            g.alias_epoch++;
        adbg.bump_retire++;
        adbg.img_retire += went;
    }
    return true;
}

void nvn_vk_retire_images(void) { (void)retire_images(NULL); }

uint32_t nvn_vk_retired_count(void) { return g.nretired; }

/** @brief Presents between sweeps for superseded host images, and the presents one must have gone unused. */
#define SUPERSEDE_EVERY 30u
#define SUPERSEDE_IDLE 120u
/** @brief Presents between demotions of idle decoded ASTC images, the presents one must have gone unused, and the most bytes one demotion moves. */
#define DEMOTE_EVERY 30u
#define DEMOTE_IDLE 300u
#define DEMOTE_BYTES (256ull << 20)

/** @brief One host image in a superseded sweep: its pool, the guest range it covers, when it was made, its index. */
typedef struct span_row {
    uint64_t pool, lo, hi, made;
    uint32_t i;
} span_row;

static int span_order(const void *a, const void *b)
{
    const span_row *x = a, *y = b;
    if (x->pool != y->pool)
        return x->pool < y->pool ? -1 : 1;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : 0;
}

/** @brief Whether v holds no bytes its guest storage lacks: the GPU never wrote it, or its last write went back. */
static bool image_bytes_in_guest(const vimg *v) { return !v->drawn || nvn_vk_wb_current(v); }

/** @brief nvn_vk_supersede_keep_set's bytes, UINT64_MAX when unset (the device's own budget). */
static uint64_t supersede_keep_forced = UINT64_MAX;

void nvn_vk_supersede_keep_set(uint64_t bytes) { supersede_keep_forced = bytes; }

/**
 * @brief The bytes of superseded host images kept for reuse: an eighth of the device's largest device-local heap, 0
 * (every superseded image goes once idle) before the device is up. A game cycles render targets of a few layouts over
 * one storage (Ocarina's Hyrule Field keeps about 700 MiB of them idle at a time, a fixed set); retiring them makes
 * the game's next use of each layout make, hash and upload it again.
 */
static uint64_t supersede_budget(void)
{
    if (supersede_keep_forced != UINT64_MAX)
        return supersede_keep_forced;
    uint64_t largest = 0;
    for (uint32_t h = 0; h < g.memprops.memoryHeapCount; h++)
        if (g.memprops.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT && g.memprops.memoryHeaps[h].size > largest)
            largest = g.memprops.memoryHeaps[h].size;
    return largest / 8;
}

/** @brief A retirable image in the budget pass: when it was last used, and its index in g.images. */
typedef struct idle_row {
    uint64_t used;
    uint32_t i;
} idle_row;

/** @brief qsort order of idle rows: the longest unused first. */
static int idle_order(const void *a, const void *b)
{
    const idle_row *x = a, *y = b;
    return x->used < y->used ? -1 : x->used > y->used;
}

uint32_t nvn_vk_retire_superseded(replay *r, uint64_t idle)
{
    uint32_t n = g.nimages;
    if (!n)
        return 0;
    span_row *rows = malloc((size_t)n * sizeof *rows);
    bool *gone = calloc(n, sizeof *gone);
    if (!rows || !gone) {
        free(rows);
        free(gone);
        return 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        const vimg *v = g.images[i];
        rows[i] = (span_row){ v->d.pool, v->storage, v->storage + (v->d.size ? v->d.size : 1), v->made_present, i };
    }
    qsort(rows, n, sizeof *rows, span_order);
    /* Each pair of images of one pool whose storage overlaps: the one made first is superseded by the other. An image the
     * GPU wrote is superseded only when a single image of the pool written after it covers all its storage: the alias
     * syncs (sync_from) take the newer image's bytes over every one of the older's, so nothing reads them again. */
    bool *covered = calloc(n, sizeof *covered);
    if (!covered) {
        free(rows);
        free(gone);
        return 0;
    }
    for (uint32_t a = 0; a < n; a++)
        for (uint32_t b = a + 1; b < n && rows[b].pool == rows[a].pool && rows[b].lo < rows[a].hi; b++) {
            if (rows[b].made > rows[a].made)
                gone[rows[a].i] = true;
            else if (rows[a].made > rows[b].made)
                gone[rows[b].i] = true;
            uint32_t x = rows[a].i, y = rows[b].i;
            if (g.images[x]->drawn && overwrites(g.images[y], g.images[x]))
                covered[x] = true;
            if (g.images[y]->drawn && overwrites(g.images[x], g.images[y]))
                covered[y] = true;
        }
    free(rows);
    /* Superseded images a game draws again (render targets of a few layouts the game cycles over one storage) are kept
     * while the bytes of all retirable ones stay within supersede_budget(): the longest idle go first, so a layout that
     * comes back is not made, hashed and uploaded again, and the memory they hold stays bounded. */
    uint64_t keep_bytes = 0, budget = supersede_budget();
    idle_row *cand = budget ? malloc((size_t)n * sizeof *cand) : NULL;
    bool *pick = cand ? calloc(n, sizeof *pick) : NULL;
    uint32_t ncand = 0;
    for (uint32_t i = 0; i < n; i++) {
        vimg *v = g.images[i];
        gone[i] = gone[i] && g.presents - v->used_present >= idle && (image_bytes_in_guest(v) || covered[i]) &&
                  !image_named(v);
        if (pick && gone[i]) {
            cand[ncand++] = (idle_row){ v->used_present, i };
            keep_bytes += v->memory_size;
        }
    }
    if (pick && keep_bytes > budget) {
        qsort(cand, ncand, sizeof *cand, idle_order);
        for (uint32_t c = 0; c < ncand && keep_bytes > budget; c++) {
            keep_bytes -= g.images[cand[c].i]->memory_size;
            pick[cand[c].i] = true;
        }
    }
    free(cand);
    for (uint32_t i = 0; i < n; i++) {
        vimg *v = g.images[i];
        if (pick)
            gone[i] = pick[i];
        if (!gone[i] || covered[i] || !v->drawn || cpu_superseded(v))
            continue;
        for (uint32_t j = 0; j < n; j++) {
            vimg *u = g.images[j];
            if (u->image && u->written < v->drawn && overlaps(u, v) && (!r || !sync_from(r, u))) {
                free(gone);
                free(covered);
                free(pick);
                return 0;
            }
        }
    }
    uint64_t next = nvn_vk_submitted() + 1;
    uint32_t kept = 0, retired = 0;
    for (uint32_t i = 0; i < n; i++) {
        vimg *v = g.images[i];
        bool go = gone[i] && (covered[i] || image_bytes_in_guest(v));
        if (go && g.nretired == g.capretired) {
            uint32_t cap = g.capretired ? 2 * g.capretired : 64;
            vimg **grown = realloc(g.retired, cap * sizeof *grown);
            if (grown) {
                g.retired = grown;
                g.capretired = cap;
            } else {
                go = false;
            }
        }
        if (!go) {
            g.images[kept++] = v;
            continue;
        }
        v->retire_after = next;
        unlist_written(v);
        g.retired[g.nretired++] = v;
        superseded_bytes += v->memory_size;
        retired++;
    }
    free(gone);
    free(covered);
    free(pick);
    if (retired) {
        g.nimages = kept;
        g.image_epoch++;
        alias_keep_retired(retired);
        adbg.bump_super++;
        adbg.img_super += retired;
        superseded_images += retired;
        /* Slots and memoized handle sets naming a retired image look their textures up again before the next draw. */
        nvn_texset_touch();
        nvn_texset_touch_rare();
    }
    return retired;
}

bool nvn_vk_can_image(const nvn_tex_desc *d)
{
    VkImageAspectFlags aspect;
    if (nvn_vk_format(d->format, &aspect) == VK_FORMAT_UNDEFINED ||
        (d->target == NVN_TARGET_BUFFER && rgb_component_bytes(d->format)))
        return false;
    if (d->target == NVN_TARGET_2D_MULTISAMPLE || d->target == NVN_TARGET_2D_MULTISAMPLE_ARRAY)
        return (d->samples == 2 || d->samples == 4 || d->samples == 8 || d->samples == 16) &&
               (d->levels ? d->levels : 1) == 1;
    return d->samples <= 1 &&
           (d->target == 0 || d->target == 1 || d->target == 3 || d->target == 4 || d->target == 7 ||
            d->target == NVN_TARGET_3D || d->target == NVN_TARGET_CUBEMAP || d->target == NVN_TARGET_CUBEMAP_ARRAY ||
            d->target == NVN_TARGET_BUFFER);
}

bool nvn_vk_target_samples(const nvn_gfx *st, uint32_t *samples)
{
    *samples = 0;
    for (uint32_t i = 0; i <= st->ncolor; i++) {
        const vimg *v = i < st->ncolor ? st->color[i].v : st->depth.v;
        if (!v)
            continue;
        uint32_t n = (uint32_t)nvn_vk_sample_bits(&v->d);
        if (*samples && *samples != n)
            return false;
        *samples = n;
    }
    return true;
}

bool nvn_vk_sync_aliases(replay *r, uint64_t since)
{
    if (NVN_OWNER("image aliases to sync"))
        return false;
    adbg.sa_calls++;
    if (g.write_stamp == since)
        return true;
    adbg.sa_listed++;
    for (uint32_t k = 0; k < g.nimages; k++) {
        vimg *u = g.images[k];
        if (u->drawn <= since)
            continue;
        if (u->alias_epoch != g.alias_epoch + 1 && !list_aliases(r, u))
            return false;
        for (uint32_t i = 0; i < u->naliases; i++) {
            vimg *v = u->aliases[i];
            if (!v->synced || v->written >= u->drawn)
                continue;
            if (!sync_alias(r, v))
                return false;
        }
    }
    return true;
}

/**
 * @brief The host image of the texture at guest address tex, made and filled from its storage the first time; target:
 * for a render target, whose sync with the newer images over its storage waits for a read (defer_sync).
 */
static vimg *image_of_use(replay *r, uint64_t tex, bool target)
{
    nvn_tex_desc dd;
    const nvn_tex_desc *d = nvn_texture_desc(tex, &dd) ? &dd : NULL;
    if (!d) {
        char gone[160] = "no removal remembered";
        nvn_obj_gone(tex, gone, sizeof gone);
        nvn_vk_fatal(r->c, "0x%llx is not a texture (%s)", (unsigned long long)tex, gone);
        return NULL;
    }
    return image_of_desc(r, d, tex, target);
}

static vimg *image_of(replay *r, uint64_t tex) { return image_of_use(r, tex, false); }

#define IMAGE_BUCKETS 8192u

/** @brief The host images by storage address: heads and links of index chains in g.images order, as of epoch. */
static struct {
    uint32_t head[IMAGE_BUCKETS], *next, capnext;
    uint64_t epoch;
} by_storage;

static uint32_t storage_bucket(uint64_t storage) { return (uint32_t)((storage >> 8) * 0x9E3779B97F4A7C15ull >> 51); }

/** @brief The first host image (in g.images order) over storage, linked to the next by by_storage.next; index+1, 0 for none. */
static uint32_t first_at(uint64_t storage)
{
    if (by_storage.epoch != g.image_epoch) {
        if (by_storage.capnext < g.nimages) {
            uint32_t *p = realloc(by_storage.next, (size_t)g.capimages * sizeof *p);
            if (!p)
                return 0;
            by_storage.next = p;
            by_storage.capnext = g.capimages;
        }
        memset(by_storage.head, 0, sizeof by_storage.head);
        for (uint32_t i = g.nimages; i-- > 0;) {
            uint32_t b = storage_bucket(g.images[i]->storage);
            by_storage.next[i] = by_storage.head[b];
            by_storage.head[b] = i + 1;
        }
        by_storage.epoch = g.image_epoch;
    }
    return by_storage.head[storage_bucket(storage)];
}

/** @brief Makes v->view, the view of all of v in its own format that render targets and copies use. */
static VkResult main_view(vimg *v)
{
    VkImageSubresourceRange rr = range_of(v);
    bool buffer = v->d.target == NVN_TARGET_BUFFER;
    VkImageViewUsageCreateInfo vu;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                  .pNext = plain_usage(v, &vu),
                                  .image = v->image,
                                  .viewType = buffer || v->d.target == 0       ? VK_IMAGE_VIEW_TYPE_1D
                                              : v->d.target == 3             ? VK_IMAGE_VIEW_TYPE_1D_ARRAY
                                              : v->d.target == NVN_TARGET_3D ? VK_IMAGE_VIEW_TYPE_3D
                                              : rr.layerCount > 1            ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                                             : VK_IMAGE_VIEW_TYPE_2D,
                                  .format = v->format,
                                  .subresourceRange = rr };
    return VK(vkCreateImageView)(g.dev, &vci, NULL, &v->view);
}

/** @brief Allocates image memory, reporting its actual placement rather than the requested preference. */
static VkResult image_alloc(const VkMemoryRequirements *req, bool prefer_sysmem, bool dedicated, vimg *v)
{
    int32_t local = nvn_vk_mem_type(req->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    int32_t host = nvn_vk_mem_type_outside(req->memoryTypeBits);
    int32_t first = (prefer_sysmem || local < 0) && host >= 0 ? host : local;
    if (first < 0)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryDedicatedAllocateInfo di = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = v->image };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = dedicated ? &di : NULL,
                                .allocationSize = req->size, .memoryTypeIndex = (uint32_t)first };
    VkResult result = nvn_memsites_allocate(v->memory_purpose, &ai, &v->memory);
    if (memory_exhausted(result)) {
        /* Do not wait for or release in-flight staging while recording a draw. */
        reap_retired();
        while (nreusable)
            reuse_release_oldest();
        while (pool_release_to(NULL, 0)) {
        }
        result = nvn_memsites_allocate(v->memory_purpose, &ai, &v->memory);
        int32_t other = first == host ? local : host;
        if (other >= 0 && other != first && memory_exhausted(result)) {
            ai.memoryTypeIndex = (uint32_t)other;
            result = nvn_memsites_allocate(v->memory_purpose, &ai, &v->memory);
        }
    }
    if (result == VK_SUCCESS) {
        v->sysmem = ai.memoryTypeIndex == (uint32_t)host;
        v->reuse_type = v->sysmem ? -1 : (int32_t)ai.memoryTypeIndex;
        v->memory_type = (int32_t)ai.memoryTypeIndex;
    }
    return result;
}

/* Attachment views cannot swap the channels to match the guest. */
static bool nvn_vk_format_renders_as_guest(uint32_t format)
{
    if (format == 57)
        return g.a4b4g4r4_exact;
    if (format == 58 || format == 59)
        return g.a1b5g5r5_exact;
    return !rgb_component_bytes(format);
}

/**
 * @brief The host image of the texture d describes over its storage, made and filled from the storage the first
 * time; tex names the texture it came from in reports; target as for image_of_use.
 */
static vimg *image_of_desc(replay *r, const nvn_tex_desc *d, uint64_t tex, bool target)
{
    /* finding an image retires, syncs, moves or makes images: the replay thread's (a range's textures come from its
     * texture log, which takes images already found) */
    if (NVN_OWNER("an image to find or make"))
        return NULL;
    if (!retire_images(r))
        return NULL;
    uint64_t storage = nvn_tex_storage(d);
    nvn_span_touch(storage, d->size);
    if (!storage) {
        rl_guest_fatal(r->c, "nvn",
                       "texture 0x%llx lies in memory pool 0x%llx, which no longer exists, and no pool covers its "
                       "storage at 0x%llx",
                       (unsigned long long)tex, (unsigned long long)d->pool, (unsigned long long)d->storage);
        return NULL;
    }
    for (uint32_t k = first_at(storage); k; k = by_storage.next[k - 1]) {
        vimg *v = g.images[k - 1];
        if (v->storage != storage)
            continue;
        if (v->d.format == d->format && v->d.width == d->width && v->d.height == d->height &&
            v->d.depth == d->depth && v->d.levels == d->levels && v->d.target == d->target &&
            v->d.samples == d->samples && v->d.flags == d->flags && v->d.stride == d->stride &&
            v->d.block_h == d->block_h && v->d.block_d == d->block_d && v->d.layer_stride == d->layer_stride) {
            if (v->sysmem && !nvn_texset_syncing() && !nvn_vk_to_device(r, v))
                return NULL;
            return target ? defer_sync(v) : sync_alias(r, v);
        }
    }
    VkImageAspectFlags aspect;
    VkFormat f = nvn_vk_format(d->format, &aspect);
    bool buffer = d->target == NVN_TARGET_BUFFER, line = d->target == 0 || d->target == 3;
    if (!nvn_vk_can_image(d)) {
        /* Default zero is single-sample; distinguish a missing mapping from incompatible image parameters. */
        const char *why = f == VK_FORMAT_UNDEFINED ? "the format has no host format"
                          : buffer && rgb_component_bytes(d->format) ? "this RGB format has no host buffer texture"
                                                                     : "the target or sample count has no host image";
        nvn_vk_fatal(r->c, "texture 0x%llx: %s (format %u, target %u, %u samples, %u levels)",
                     (unsigned long long)tex, why, d->format, d->target, d->samples, d->levels);
        return NULL;
    }
    vimg *v = calloc(1, sizeof *v);
    if (!v)
        return NULL;
    v->storage = storage;
    v->d = *d;
    v->made_present = v->used_present = g.presents;
    v->hot_present = nvn_texset_syncing() ? 0 : g.presents;
    v->pool_serial = nvn_obj_serial(d->pool, NVN_POOL);
    v->format = f;
    v->aspect = aspect;
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, f, &fp);
    if (astc_srgb(d->format) >= 0 && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        v->decoded = true;
        v->format = f = astc_srgb(d->format) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        if (!target && astc_bc_wanted(d)) {
            v->bc3 = true;
            v->format = f = astc_srgb(d->format) ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
        }
        VK(vkGetPhysicalDeviceFormatProperties)(g.phys, f, &fp);
    }
    VkImageSubresourceRange rr = range_of(v);
    bool depth = aspect != VK_IMAGE_ASPECT_COLOR_BIT;
    VkFormatFeatureFlags ff = fp.optimalTilingFeatures;
    if (!(ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        nvn_valid_touch_by(4);
        free(v);
        nvn_vk_fatal(r->c, "texture 0x%llx: the host device cannot sample format %u (Vulkan %d)",
                       (unsigned long long)tex, d->format, (int)f);
        return NULL;
    }
    VkImageUsageFlags attach = depth ? (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
                                            ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                            : 0)
                                     : (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT && nvn_vk_format_renders_as_guest(d->format)
                                            ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                            : 0);
    uint32_t sbpb, sbw, sbh;
    VkSampleCountFlagBits samples = nvn_vk_sample_bits(d);
    bool can_store = !depth && !buffer && samples == VK_SAMPLE_COUNT_1_BIT && !rgb_component_bytes(d->format) &&
                     nvn_tex_format(d->format, &sbpb, &sbw, &sbh) && sbw == 1 && sbh == 1;
    v->storage_ok = can_store;
    /* An ASTC image decoded on the GPU is written by the decoder's compute pass through a 32-bit unsigned view (storage
     * on R32_UINT is required of every device; extended usage covers an sRGB format without it). */
    bool astc_store = v->decoded && !v->bc3 && nvn_astc_gpu_on();
    v->astc_store = astc_store;
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = (depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) |
                 (can_store || astc_store ? VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : 0) |
                 (d->target == NVN_TARGET_CUBEMAP || d->target == NVN_TARGET_CUBEMAP_ARRAY ||
                          (d->target == 4 && d->width == d->height && rr.layerCount >= 6)
                      ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT
                      : 0) |
                 (d->target == NVN_TARGET_3D && !buffer ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : 0),
        .imageType = buffer || line ? VK_IMAGE_TYPE_1D : d->target == NVN_TARGET_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = f,
        .extent = { d->width, buffer || line ? 1 : d->height, depth_of(d, 0) },
        .mipLevels = rr.levelCount,
        .arrayLayers = rr.layerCount,
        .samples = samples,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | attach |
                 (can_store || astc_store ? VK_IMAGE_USAGE_STORAGE_BIT : 0) |
                 (g.shading_rate_image && f == VK_FORMAT_R8_UINT && d->target == 1 ? SHADING_RATE_USAGE : 0),
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    const char *why = "the host device has no images of this format and sample count";
    VkResult vr = VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkImageFormatProperties ifp;
    if (samples != VK_SAMPLE_COUNT_1_BIT &&
        (VK(vkGetPhysicalDeviceImageFormatProperties)(g.phys, f, ci.imageType, ci.tiling, ci.usage, ci.flags, &ifp) !=
             VK_SUCCESS ||
         !(ifp.sampleCounts & samples) || !attach))
        goto fail;
    bool prefer_sysmem = !target && !depth && !buffer && samples == VK_SAMPLE_COUNT_1_BIT && nvn_texset_syncing() &&
                         (v->decoded || nvn_vk_sync_sysmem_on());
    v->memory_purpose = v->decoded ? (v->bc3 ? NVN_MEM_BC3 : NVN_MEM_ASTC) :
                        target || depth ? NVN_MEM_TARGET : NVN_MEM_TEXTURE;
    if (prefer_sysmem || depth || v->decoded || !reuse_take(v, &ci)) {
        why = "vkCreateImage failed";
        if ((vr = VK(vkCreateImage)(g.dev, &ci, NULL, &v->image)) != VK_SUCCESS)
            goto fail;
        VkMemoryDedicatedRequirements dr = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
        VkMemoryRequirements2 req = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &dr };
        if (g.fns.f[VKG_vkGetImageMemoryRequirements2]) {
            VkImageMemoryRequirementsInfo2 ri = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
                                                   .image = v->image };
            VK(vkGetImageMemoryRequirements2)(g.dev, &ri, &req);
        } else {
            VK(vkGetImageMemoryRequirements)(g.dev, v->image, &req.memoryRequirements);
        }
        vr = image_alloc(&req.memoryRequirements, prefer_sysmem, dr.requiresDedicatedAllocation, v);
        if (vr != VK_SUCCESS) {
            why = vr == VK_ERROR_FEATURE_NOT_PRESENT ? "no compatible image memory type" : "vkAllocateMemory failed";
            goto fail;
        }
        why = "vkBindImageMemory failed";
        if ((vr = VK(vkBindImageMemory)(g.dev, v->image, v->memory, 0)) != VK_SUCCESS)
            goto fail;
        v->memory_size = req.memoryRequirements.size;
    } else {
        nvn_memsites_retag(v->memory, v->memory_purpose);
    }
    image_bytes_live += v->memory_size;
    if (v->sysmem)
        image_bytes_sysmem += v->memory_size;
    v->usage = ci.usage;
    v->ci = ci;
    nvn_label_object(VK_OBJECT_TYPE_IMAGE, (uint64_t)v->image, "nvn 0x%llx format %u %ux%ux%u%s%s",
                     (unsigned long long)storage, d->format, d->width, d->height, d->depth ? d->depth : 1,
                     depth ? " depth" : "", target ? " target" : "");
    if (nvn_label_on())
        nvn_label_apply(tex, NVN_TEXTURE, VK_OBJECT_TYPE_IMAGE, (uint64_t)v->image);
    why = "vkCreateImageView failed";
    if ((vr = main_view(v)) != VK_SUCCESS)
        goto fail;
    if (!nvn_vk_begin_report(r, NULL))
        goto fail;
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = v->image,
                                .subresourceRange = nvn_vk_barrier_range(v) };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
    watch_storage(v);
    why = "the host device failed a submit before reading the guest bytes";
    vr = VK_SUCCESS;
    if (!nvn_vk_reading_guest(storage, d->size))
        goto fail;
    v->hash = bytes_hash(nvn_rd("texture hash at first use", r->mem, storage, d->size), d->size);
    v->edge_hash = edge_hash(r, v);
    why = "its upload failed";
    astc_reuse_for = v;
    if ((!depth || samples != VK_SAMPLE_COUNT_1_BIT) &&
        !upload(r, v, tx_seen_before(storage, d) ? TX_GENERATION : TX_FIRST)) {
        if (samples != VK_SAMPLE_COUNT_1_BIT)
            why = ms_why;
        goto fail;
    }
    astc_reuse_for = NULL;
    why = "the host device failed a submit";
    if (samples != VK_SAMPLE_COUNT_1_BIT && !nvn_vk_flush(r))
        goto fail;
    v->hash_frame = g.presents + 1;
    why = "the host device failed a submit";
    if (depth && !nvn_vk_flush(r))
        goto fail;
    if (g.nimages == g.capimages) {
        uint32_t cap = g.capimages ? 2 * g.capimages : 4096;
        vimg **grown = realloc(g.images, (size_t)cap * sizeof *grown);
        why = "out of host memory";
        if (!grown)
            goto fail;
        g.images = grown;
        g.capimages = cap;
    }
    bool linked = by_storage.epoch == g.image_epoch && by_storage.capnext > g.nimages;
    /* the images over its bytes whose alias lists are current take it in */
    for (uint32_t i = 0; i < g.nimages; i++) {
        vimg *u = g.images[i];
        if (u->alias_epoch != g.alias_epoch + 1 || !overlaps(u, v))
            continue;
        vimg **a = realloc(u->aliases, (u->naliases + 1) * sizeof *a);
        adbg.new_added++;
        if (!a) {
            u->alias_epoch = 0;
            continue;
        }
        u->aliases = a;
        u->aliases[u->naliases++] = v;
    }
    g.images[g.nimages++] = v;
    if (linked) {
        uint32_t b = storage_bucket(v->storage);
        by_storage.next[g.nimages - 1] = by_storage.head[b];
        by_storage.head[b] = g.nimages;
        by_storage.epoch = g.image_epoch + 1;
    }
    g.image_epoch++;
    if (nvn_flash_on())
        nvn_trace_note("image", "\"texture\":\"0x%llx\",\"storage\":\"0x%llx\",\"format\":%u,\"vk_format\":%d,\"width\":%u,"
                       "\"height\":%u,\"levels\":%u,\"target\":%u,\"as_target\":%d,\"size\":%llu",
                       (unsigned long long)tex, (unsigned long long)storage, d->format, (int)f, d->width, d->height,
                       d->levels, d->target, (int)target, (unsigned long long)d->size);
    if (target)
        defer_sync(v);
    else if (!sync_alias(r, v) && r->begin_failed)
        return NULL;
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "host image for texture 0x%llx: storage 0x%llx, format %u (%d), %ux%u",
               (unsigned long long)tex, (unsigned long long)storage, d->format, (int)f, d->width, d->height);
    return v;
fail:
    astc_reuse_for = NULL;
    image_free(v, false);
    if (r->begin_failed)
        return NULL;
    nvn_vk_fatal(r->c, "cannot make a host image for texture 0x%llx (format %u, target %u, %ux%ux%u, %u levels, %u samples, %llu bytes): %s (%d)",
                 (unsigned long long)tex, d->format, d->target, d->width, d->height, d->depth, d->levels, d->samples,
                 (unsigned long long)d->size, why, (int)vr);
    return NULL;
}

/**
 * @brief RELIFT_NVN_IMAGE_MEMO=1: the host image a texture object found last, kept with the image list's epoch and the
 * valid generation (registrations, objects made or freed, the pools). While both stand the same texture has the same
 * descriptor, storage and image, so a bind skips the descriptor copy, the storage lookup and the image search; the
 * image is still brought up to date with what the GPU wrote over it (sync_alias), as every read of an image is.
 */
#define IMAGE_MEMO 1024u
static struct {
    uint64_t tex, epoch, gen;
    vimg *v;
} image_memo[IMAGE_MEMO];

vimg *nvn_vk_image(replay *r, uint64_t tex)
{
    if (NVN_OWNER("an image memo lookup"))
        return NULL;
    static int on = -1;
    static int8_t is_ab = -1;
    if (!nvn_flag("RELIFT_NVN_IMAGE_MEMO", &on, &is_ab))
        return image_of(r, tex);
    if (!retire_images(r))
        return NULL;
    uint64_t gen = nvn_valid_key();
    uint32_t k = (uint32_t)((tex >> 4) * 0x9E3779B97F4A7C15ull >> 54);
    if (image_memo[k].tex == tex && image_memo[k].epoch == g.image_epoch && image_memo[k].gen == gen) {
        vimg *m = image_memo[k].v;
        nvn_span_touch(m->storage, m->d.size);
        if (m->sysmem && !nvn_texset_syncing() && !nvn_vk_to_device(r, m))
            return NULL;
        return sync_alias(r, m);
    }
    vimg *v = image_of(r, tex);
    if (v) {
        image_memo[k].tex = tex;
        image_memo[k].epoch = g.image_epoch;
        image_memo[k].gen = gen;
        image_memo[k].v = v;
    }
    return v;
}

vimg *nvn_vk_image_desc(replay *r, const nvn_tex_desc *d, uint64_t tex) { return image_of_desc(r, d, tex, false); }

vimg *nvn_vk_image_sync(replay *r, vimg *v) { return sync_alias(r, v); }

bool nvn_vk_fill_plain(replay *r, vimg *v) { return nvn_vk_sample_bits(&v->d) == VK_SAMPLE_COUNT_1_BIT && upload_body(r, v); }

bool nvn_vk_store_plain(replay *r, vimg *v)
{
    return nvn_vk_sample_bits(&v->d) == VK_SAMPLE_COUNT_1_BIT && write_back_body(r, v, false);
}

void nvn_vk_image_drop(vimg *v) { image_free(v, false); }

/** @brief On unless RELIFT_NVN_GPU_REFILL=0 (a measurement): see nvn_vk_refresh. */
static bool gpu_refill_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_GPU_REFILL", &on, &is_ab);
}

bool nvn_vk_bytes_changed(vimg *v, const uint8_t *bytes)
{
    uint64_t h = bytes_hash(bytes, v->d.size);
    hash_stat[1] += v->d.size;
    hash_stat[5]++;
    bool changed = h != v->hash || v->hash_unknown;
    v->hash = h;
    v->hash_unknown = false;
    return changed;
}

/**
 * @brief Refills v from its storage when the CPU changed the bytes: a
 * buffer texture at every use, any texture the GPU never wrote (the game
 * fills it through the CPU, as a glyph cache) when the hash of its storage
 * differs, checked at most once per presented frame. For a watched texture,
 * a write to a page wholly inside it leads to that hash; a write only to the
 * pages it shares with other bytes compares just its bytes on those pages
 * first. A game writing the same bytes again (as at each scene load) costs a
 * hash, not a fill. A render target whose sync is pending (vimg.sync_pending)
 * takes the newer images' bytes first, as every read of an image does.
 */
int nvn_vk_quiet_reason(const vimg *v)
{
    if (v->sync_pending || v->d.target == NVN_TARGET_BUFFER)
        return NVN_QUIET_NOT;
    if (v->written)
        return NVN_QUIET_WRITTEN;
    if (!v->watch.on && v->hash_frame == g.presents + 1)
        return NVN_QUIET_FRAME;
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096, end = v->storage + v->d.size;
    bool covers = v->watch.on && v->watch.addr <= v->storage / hp * hp &&
                  v->watch.addr + v->watch.size >= (end + hp - 1) / hp * hp;
    return covers && !nvn_vk_range_worker() && !nvn_watch_changed(&v->watch)
               ? NVN_QUIET_WATCHED : NVN_QUIET_NOT;
}

bool nvn_vk_refresh_quiet(const vimg *v) { return nvn_vk_quiet_reason(v) != NVN_QUIET_NOT; }

/**
 * @brief Whether buffer texture v's upload copies its bytes from an imported, unmirrored pool on the device (as
 * upload_body chooses), so no CPU reads them.
 */
static bool buffer_tex_from_pool(const vimg *v)
{
    uint32_t bpb, bw, bh;
    uint64_t off;
    void *pool;
    if (nvn_mirror_guest(v->storage, v->d.size) || !nvn_tex_format(v->d.format, &bpb, &bw, &bh))
        return false;
    return nvn_guest_buffer(v->storage, (uint64_t)v->d.width * bpb, &pool, &off) && off % bpb == 0 &&
           !nvn_mirror_buffer(pool);
}

/* The no-source branch of sync_alias for an already validated idle image:
 * no pending copy, current empty alias list, no refresh or allocation. */
void nvn_vk_publish_idle_image(vimg *v, bool trim, bool syncing)
{
    v->used_present = g.presents;
    if (!syncing)
        v->hot_present = g.presents;
    adbg.syncs++;
    (void)trim;
}

bool nvn_vk_image_idle(const vimg *v)
{
    /* sync_alias with an alias list that is current and empty finds no source (sync_from); nvn_vk_refresh of a texture
     * the GPU wrote, or one checked this frame, reads nothing */
    return v && !v->sync_pending && v->alias_epoch == g.alias_epoch + 1 && !v->naliases &&
           nvn_vk_refresh_quiet(v);
}

bool nvn_vk_refresh(replay *r, vimg *v)
{
    if (NVN_OWNER("refresh a shared image"))
        return false;
    if ((v->sync_pending || v->written < g.write_stamp) && !sync_alias(r, v))
        return false;
    /* A texture the GPU wrote, or one checked this frame, is not read from guest memory: no wait for the batches that
     * write its bytes (the upscaler's output, read by the next pass, made each frame's replay wait for the GPU). */
    bool checked = v->hash_frame == g.presents + 1;
    if (v->d.target != NVN_TARGET_BUFFER && (v->written || (checked && (!v->watch.on || !nvn_watch_changed(&v->watch)))))
        return true;
    /* A buffer texture in an imported, unmirrored pool is copied from the pool on the device, after the batches before
     * it in queue order: nothing waits and nothing is checked (RELIFT_NVN_POOL_TEX_DEVICE=0 waits, for a measurement). Others are read through
     * the upload arena: with RELIFT_NVN_SPEC_KEY without waiting, checked before the submit (spec_check). */
    uint64_t spec_seq = 0;
    if (v->d.target == NVN_TARGET_BUFFER) {
        bool dev = buffer_tex_from_pool(v);
        if (dev && nvn_vk_pool_tex_device_on())
            spec_seq = writer_in_flight(v->storage, v->storage + (v->d.size ? v->d.size : 1));
        else if (!dev && nvn_vk_spec_key_on())
            spec_seq = nvn_vk_spec_writer(v->storage, v->d.size);
        if (spec_seq && dev) {
            spec.pool_reads++;
            spec.all_pool_reads++;
        }
    }
    if (spec_seq) {
        spec_upload_seq = spec_seq;
        bool ok = upload(r, v, TX_BUFFER);
        spec_upload_seq = 0;
        return ok;
    }
    /* A texture over storage a batch in flight writes takes the GPU's bytes on the GPU, after that batch in queue order
     * (a move from the pool, recorded after the batch being recorded or after those submitted), instead of the CPU
 * waiting for the batch and checking the bytes: memory the GPU writes is
     * the GPU's to hand on (the reference recompiler's rule; design only). */
    static int after_on = -1;
    static int8_t after_ab = -1;
    if (v->d.target != NVN_TARGET_BUFFER && nvn_flag_on("RELIFT_NVN_TEX_GPU_AFTER", &after_on, &after_ab) &&
        nvn_vk_unsettled(v->storage, v->d.size) && !nvn_mirror_guest(v->storage, v->d.size) && gpu_moves() && v->watch.on &&
        !nvn_watch_cpu_changed(&v->watch) && nvn_untile_can_upload(v)) {
        nvn_stat_add(&nvn_ab_engaged, 1);
        watch_storage(v);
        v->hash_unknown = true;
        nvn_ab_ctr[3]++;
        v->hash_frame = g.presents + 1;
        return upload(r, v, TX_CONTENT);
    }
    nvn_vk_wait_why(v->d.target == NVN_TARGET_BUFFER ? "buffer texture" : "texture", v->storage, v->storage + v->d.size);
    if (nvn_vk_unsettled(v->storage, v->d.size)) {
        /* why the CPU reads these bytes behind a batch in flight, for the per-present line */
        uint32_t why = v->d.target == NVN_TARGET_BUFFER ? 0 : nvn_mirror_guest(v->storage, v->d.size) ? 1 : !v->watch.on ? 2
                     : nvn_watch_cpu_changed(&v->watch) ? 3 : !nvn_untile_can_upload(v) ? 4 : 5;
        refresh_wait[why]++;
        refresh_wait_bytes[why] += v->d.size;
        static uint32_t said;
        if (why == 4 && kind_on() && said < 12 && ++said)
            rl_log(RL_LOG_INFO, "nvn", "texture refresh behind a batch in flight: 0x%llx format %u target %u %ux%ux%u, %u "
                   "levels, %u samples, %llu bytes: %s", (unsigned long long)v->storage, v->d.format, v->d.target,
                   v->d.width, v->d.height, v->d.depth, v->d.levels, v->d.samples, (unsigned long long)v->d.size,
                   nvn_untile_refusal(v));
    }
    if (!nvn_vk_reading_guest(v->storage, v->d.size))
        return false;
    if (v->d.target == NVN_TARGET_BUFFER)
        return upload(r, v, TX_BUFFER);
    v->hash_frame = g.presents + 1;
    hash_stat[3]++;
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 4096, end = v->storage + v->d.size;
    uint64_t lo = (v->storage + hp - 1) / hp * hp, hi = end / hp * hp;
    bool covers = v->watch.on && v->watch.addr <= v->storage / hp * hp &&
                  v->watch.addr + v->watch.size >= (end + hp - 1) / hp * hp;
    if (v->watch.on && !nvn_watch_changed(&v->watch) && (covers || edge_hash(r, v) == v->edge_hash))
        return true;
    /* Storage that only GPU batches wrote since the watch began (placed pools stamp their
     * watches when a batch that wrote them finishes) is refilled by a move on the GPU without hashing its bytes on
     * the CPU; the kept hash is unknown after it, so the next CPU change refills too. */
    if (gpu_refill_on() && covers && gpu_moves() && !nvn_watch_cpu_changed(&v->watch) && nvn_untile_can_upload(v)) {
        watch_storage(v);
        v->hash_unknown = true;
        nvn_ab_ctr[3]++;
        return upload(r, v, TX_CONTENT);
    }
    bool inner = !v->watch.on || (hi > lo && nvn_watch_changed_in(&v->watch, lo, hi - lo));
    watch_storage(v);
    uint64_t e = edge_hash(r, v);
    if (!inner && e == v->edge_hash)
        return true;
    v->edge_hash = e;
    const uint8_t *bytes = nvn_rd("texture change check", r->mem, v->storage, v->d.size);
    if (!bytes)
        return false;
    if (!nvn_vk_bytes_changed(v, bytes)) {
        __atomic_fetch_add(&tx_total.watch, 1, __ATOMIC_RELAXED);
        return true;
    }
    if (gpu_moves() && v->watch.on && nvn_untile_can(v))
        return upload(r, v, TX_CONTENT);
    return v->aspect != VK_IMAGE_ASPECT_COLOR_BIT || upload(r, v, TX_CONTENT);
}

/**
 * @brief RELIFT_NVN_VIEW_CACHE=0 (dev, lane and debug-key builds only; player packages always keep views,
 * RL_NO_DEBUG_STUB): a view per slot write, as before. An in-run A/B takes it (RELIFT_NVN_AB=VIEW_CACHE:<n>).
 */
static bool view_cache_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_VIEW_CACHE", &on, &is_ab) != 0;
#endif
}

/**
 * @brief The view of ci (usage: its view usage, 0 for none given) that v keeps, made and kept the first time (*own
 * false); once v keeps NVN_VK_KEPT_MAX views, a new view the caller destroys (*own true). NULL when it cannot be made.
 */
static VkImageView kept_view(vimg *v, const VkImageViewCreateInfo *ci, VkImageUsageFlags usage, bool *own)
{
    *own = false;
    struct vkept k;
    memset(&k, 0, sizeof k);
    if (!view_cache_on()) {
        /* the path before: a view per slot write, destroyed by the slot */
        *own = true;
        return VK(vkCreateImageView)(g.dev, ci, NULL, &k.view) == VK_SUCCESS ? k.view : NULL;
    }
    k.type = ci->viewType;
    k.format = ci->format;
    k.comp = ci->components;
    k.range = ci->subresourceRange;
    k.usage = usage;
    for (uint32_t i = 0; i < v->nkept; i++) {
        struct vkept *e = &v->kept[i];
        if (e->type == k.type && e->format == k.format && !memcmp(&e->comp, &k.comp, sizeof k.comp) &&
            !memcmp(&e->range, &k.range, sizeof k.range) && e->usage == k.usage)
            return e->view;
    }
    if (v->nkept >= NVN_VK_KEPT_MAX) {
        *own = true;
        return VK(vkCreateImageView)(g.dev, ci, NULL, &k.view) == VK_SUCCESS ? k.view : NULL;
    }
    if (v->nkept == v->capkept) {
        uint32_t cap = v->capkept ? 2 * v->capkept : 4;
        struct vkept *n = realloc(v->kept, cap * sizeof *n);
        if (!n)
            return NULL;
        v->kept = n;
        v->capkept = cap;
    }
    if (VK(vkCreateImageView)(g.dev, ci, NULL, &k.view) != VK_SUCCESS)
        return NULL;
    v->kept[v->nkept++] = k;
    return k.view;
}

/** @brief The storage view create info nvn_vk_storage_view makes (u is its usage struct); false when there is none. */
static bool storage_info(const vimg *v, VkImageViewType t, VkFormat f, uint32_t level, uint32_t layer, uint32_t layers,
                         VkImageViewUsageCreateInfo *u, VkImageViewCreateInfo *vci)
{
    if (!v->storage_ok)
        return false;
    VkImageSubresourceRange rr = range_of(v);
    rr.baseMipLevel = level;
    rr.levelCount = 1;
    if (layer >= rr.layerCount)
        return false;
    rr.baseArrayLayer = layer;
    rr.layerCount = layers && layers < rr.layerCount - layer ? layers : rr.layerCount - layer;
    if (t == VK_IMAGE_VIEW_TYPE_1D || t == VK_IMAGE_VIEW_TYPE_2D)
        rr.layerCount = 1;
    *u = (VkImageViewUsageCreateInfo){ .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
                                       .usage = VK_IMAGE_USAGE_STORAGE_BIT };
    *vci = (VkImageViewCreateInfo){ .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                    .pNext = u,
                                    .image = v->image,
                                    .viewType = t,
                                    .format = f,
                                    .subresourceRange = rr };
    return true;
}

VkImageView nvn_vk_storage_view_kept(vimg *v, VkImageViewType t, VkFormat f, uint32_t level, uint32_t layer,
                                     uint32_t layers, bool *own)
{
    VkImageViewUsageCreateInfo u;
    VkImageViewCreateInfo vci;
    *own = false;
    if (!storage_info(v, t, f, level, layer, layers, &u, &vci))
        return NULL;
    return kept_view(v, &vci, u.usage, own);
}

VkImageView nvn_vk_storage_view(const vimg *v, VkImageViewType t, VkFormat f, uint32_t level, uint32_t layer,
                                uint32_t layers)
{
    VkImageViewUsageCreateInfo u;
    VkImageViewCreateInfo vci;
    if (!storage_info(v, t, f, level, layer, layers, &u, &vci))
        return NULL;
    VkImageView out;
    return VK(vkCreateImageView)(g.dev, &vci, NULL, &out) == VK_SUCCESS ? out : NULL;
}

VkFormat nvn_vk_view_format(const vimg *v, uint32_t format, VkImageAspectFlags *aspect)
{
    uint32_t b0, w0, h0, b1, w1, h1;
    *aspect = 0;
    VkFormat f = nvn_vk_format(format, aspect);
    if (f == VK_FORMAT_UNDEFINED || v->decoded || *aspect != VK_IMAGE_ASPECT_COLOR_BIT || v->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        !nvn_tex_format(format, &b1, &w1, &h1) || !nvn_tex_format(v->d.format, &b0, &w0, &h0) || b0 != b1 ||
        w0 != w1 || h0 != h1)
        return VK_FORMAT_UNDEFINED;
    return f;
}

/* Compose the guest view's component selection with the packed host format's channel order. */
static void nvn_vk_view_swizzle(uint32_t format, const uint32_t swz[4], VkComponentSwizzle out[4])
{
    bool reverse = format == 57 && !g.a4b4g4r4_exact;
    bool swap_rb = (format == 58 || format == 59) && !g.a1b5g5r5_exact;
    bool alpha_one = format == 58 || format == 0x37 || (format >= 0x6d && format <= 0x78) ||
                     format == 0x96 || format == 0x99 || format == 0x9b;
    for (uint32_t i = 0; i < 4; i++) {
        if (!reverse && !swap_rb && !alpha_one && swz[i] > 5) {
            out[i] = VK_COMPONENT_SWIZZLE_IDENTITY;
            continue;
        }
        uint32_t s = swz[i] <= 5 ? swz[i] : i + 2;
        if (alpha_one && s == 5)
            s = 1;
        if (reverse && s >= 2)
            s = 7 - s;
        else if (swap_rb && (s == 2 || s == 4))
            s = 6 - s;
        out[i] = (VkComponentSwizzle)(s + 1);
    }
}

uint32_t nvn_vk_view_components(const nvn_tex_desc *d, const nvn_view *nv, VkComponentSwizzle out[4])
{
    const uint32_t *swz = nv && nv->has_swizzle ? nv->swizzle : d->swizzle;
    uint32_t guest_format = nv && nv->has_format ? nv->format : d->format;
    nvn_vk_view_swizzle(guest_format, swz, out);
    return guest_format;
}

static VkImageView view_of(vimg *v, VkImageViewType t, const nvn_view *nv, bool *own);

VkImageView nvn_vk_view(vimg *v, VkImageViewType t, const nvn_view *nv) { return view_of(v, t, nv, NULL); }

VkImageView nvn_vk_view_kept(vimg *v, VkImageViewType t, const nvn_view *nv, bool *own)
{
    *own = false;
    return view_of(v, t, nv, own);
}

/** @brief nvn_vk_view; with own, a view made for nv is kept by v (nvn_vk_view_kept). */
static VkImageView view_of(vimg *v, VkImageViewType t, const nvn_view *nv, bool *own)
{
    if ((uint32_t)t >= 7)
        return NULL;
    if (!nv && v->views[t])
        return v->views[t];
    VkImageSubresourceRange rr = range_of(v);
    bool stencil = nv && nv->has_ds_mode && nv->ds_mode == 1;
    VkImageAspectFlags logical = nvn_vk_guest_aspect(v);
    rr.aspectMask = stencil ? logical & VK_IMAGE_ASPECT_STENCIL_BIT : logical & ~VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!rr.aspectMask)
        rr.aspectMask = logical;
    if (nv && nv->has_levels) {
        rr.baseMipLevel = (uint32_t)nv->base_level;
        rr.levelCount = nv->num_levels ? (uint32_t)nv->num_levels : VK_REMAINING_MIP_LEVELS;
    }
    if (nv && nv->has_layers) {
        rr.baseArrayLayer = (uint32_t)nv->min_layer;
        rr.layerCount = nv->num_layers ? (uint32_t)nv->num_layers : VK_REMAINING_ARRAY_LAYERS;
    }
    if (t == VK_IMAGE_VIEW_TYPE_2D || t == VK_IMAGE_VIEW_TYPE_1D)
        rr.layerCount = 1;
    else if (t == VK_IMAGE_VIEW_TYPE_CUBE)
        rr.layerCount = 6;
    VkComponentSwizzle sw[4];
    uint32_t guest_format = nvn_vk_view_components(&v->d, nv, sw);
    VkFormat f = v->format;
    if (guest_format != v->d.format) {
        VkImageAspectFlags a;
        f = nvn_vk_view_format(v, guest_format, &a);
        if (f == VK_FORMAT_UNDEFINED)
            return NULL;
    }
    VkImageViewUsageCreateInfo vu;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                  .pNext = plain_usage(v, &vu),
                                  .image = v->image,
                                  .viewType = t,
                                  .format = f,
                                  .components = { sw[0], sw[1], sw[2], sw[3] },
                                  .subresourceRange = rr };
    if (nv && own)
        return kept_view(v, &vci, vci.pNext ? vu.usage : 0, own);
    VkImageView out;
    if (VK(vkCreateImageView)(g.dev, &vci, NULL, &out) != VK_SUCCESS)
        return NULL;
    if (!nv)
        v->views[t] = out;
    return out;
}

/**
 * @brief Begins dynamic rendering on r's render targets, limited to their common extent; with none (a draw that
 * only writes storage images) over the first viewport's size. A pass left open on the same attachments goes on.
 */
static VkImageView sub_view(vimg *v, uint32_t level, uint32_t layer, uint32_t count, VkFormat format);

/**
 * @brief The layers a layered draw renders to: the fewest any bound target spans (a layer past one of them is
 * undefined on the host, as the console draws nothing there), 1 when a target is missing a view.
 */
static uint32_t draw_layers(const nvn_gfx *st)
{
    uint32_t n = UINT32_MAX;
    for (uint32_t i = 0; i < st->ncolor; i++)
        if (st->color[i].v && st->color[i].layers < n)
            n = st->color[i].layers;
    if (st->depth.v && st->depth.layers < n)
        n = st->depth.layers;
    return n == UINT32_MAX || !n ? 1 : n;
}

/** @brief The view of target t a draw over layers layers renders into (layers > 1: a 2D array view). */
static VkImageView draw_view(rt *t, uint32_t layers)
{
    if (!t->v || layers <= 1)
        return t->view;
    return sub_view(t->v, t->level, t->layer, layers, t->format ? t->format : t->v->format);
}

static VkRect2D clip(const replay *r, VkRect2D area);
static bool begin_rendering(replay *r, VkRect2D *area, bool layered, const VkRect2D *part, const vimg *discard, uint32_t scale);

bool nvn_vk_no_targets(uint32_t ncolor, const rt *color, const vimg *depth)
{
    if (depth)
        return false;
    for (uint32_t i = 0; i < ncolor; i++)
        if (color[i].v)
            return false;
    return true;
}

bool nvn_vk_no_target_area(const nvn_gfx *st, uint32_t *w, uint32_t *h)
{
    const float *v = st->viewports[0];
    if (v[2] >= 1 && v[3] >= 1) {
        *w = (uint32_t)v[2];
        *h = (uint32_t)v[3];
        return true;
    }
    if (!st->scissor_set || !st->scissor.extent.width || !st->scissor.extent.height)
        return false;
    int64_t x = (int64_t)st->scissor.offset.x + st->scissor.extent.width;
    int64_t y = (int64_t)st->scissor.offset.y + st->scissor.extent.height;
    if (x < 1 || y < 1 || x > 16384 || y > 16384)
        return false;
    *w = (uint32_t)x;
    *h = (uint32_t)y;
    return true;
}

bool nvn_vk_begin_rendering(replay *r, VkRect2D *area) { return begin_rendering(r, area, false, NULL, NULL, 0); }

bool nvn_vk_begin_rendering_layered(replay *r, VkRect2D *area, bool layered)
{
    return begin_rendering(r, area, layered, NULL, NULL, 0);
}

static bool ssaa_feedback(const nvn_gfx *st)
{
    if (RC()->op_reads.full)
        return true;
    for (uint32_t j = 0; j < RC()->op_reads.n; j++) {
        const vimg *in = RC()->op_reads.v[j];
        if (!in)
            continue;
        for (uint32_t i = 0; i <= st->ncolor; i++) {
            const vimg *out = i == st->ncolor ? st->depth.v : st->color[i].v;
            if (out && (out->image == in->image ||
                        (in->storage < out->storage + out->d.size && out->storage < in->storage + in->d.size)))
                return true;
        }
    }
    return false;
}

bool nvn_vk_begin_geometry(replay *r, VkRect2D *area, bool layered, const nvn_module *fs)
{
    uint32_t scale = !rc_cur && !layered && fs && !fs->reads_frag_coord && !fs->stores_guest && !fs->images &&
                     !fs->trace_words ? rl_post_ssaa_scale() : 0;
    if (scale && ssaa_feedback(r->st))
        scale = 0;
    return begin_rendering(r, area, layered, NULL, NULL, scale);
}

/**
 * @brief Opens rendering into the bound targets; *area is their full extent. With part, the pass's render area is
 * only part (inside the targets): a tiling GPU loads and stores the render area of every pass, so a pass made for a
 * small clear of a large texture must not cover all of it.
 */
/** @brief Whether rectangle a holds all of b. */
static bool rect_holds(VkRect2D a, VkRect2D b)
{
    return b.offset.x >= a.offset.x && b.offset.y >= a.offset.y &&
           (int64_t)b.offset.x + b.extent.width <= (int64_t)a.offset.x + a.extent.width &&
           (int64_t)b.offset.y + b.extent.height <= (int64_t)a.offset.y + a.extent.height;
}

static bool begin_rendering(replay *r, VkRect2D *area, bool layered, const VkRect2D *part, const vimg *discard, uint32_t scale)
{
    uint32_t writes = RC()->next_writes;
    RC()->next_writes = ALL_ATTACHMENTS;
    RC()->open_pass.op_writes = writes;
    for (uint32_t i = 0; i <= r->st->ncolor; i++) {
        vimg *v = i == r->st->ncolor ? r->st->depth.v : r->st->color[i].v;
        if (v && v != discard && (v->sync_pending || v->written < g.write_stamp) && !sync_alias(r, v))
            return false;
    }
    VkRenderingAttachmentInfo ca[MAX_RT], da = { 0 };
    VkImageView cv[MAX_RT], dv = NULL;
    uint32_t w = UINT32_MAX, h = UINT32_MAX;
    uint32_t layers = layered ? draw_layers(r->st) : 1;
    for (uint32_t i = 0; i < r->st->ncolor; i++) {
        rt *t = &r->st->color[i];
        cv[i] = draw_view(t, layers);
        if (t->v && !cv[i])
            return false;
        ca[i] = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = cv[i],
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
        if (t->v) {
            uint32_t lw = t->v->d.width >> t->level, lh = t->v->d.height >> t->level;
            w = (lw ? lw : 1) < w ? (lw ? lw : 1) : w;
            h = (lh ? lh : 1) < h ? (lh ? lh : 1) : h;
        }
    }
    if (r->st->depth.v) {
        if (!(dv = draw_view(&r->st->depth, layers)))
            return false;
        da = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                          .imageView = dv,
                                          .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
        uint32_t lw = r->st->depth.v->d.width >> r->st->depth.level, lh = r->st->depth.v->d.height >> r->st->depth.level;
        w = (lw ? lw : 1) < w ? (lw ? lw : 1) : w;
        h = (lh ? lh : 1) < h ? (lh ? lh : 1) : h;
    }
    if (!rc_cur) {
        uint32_t nw, nh;
        VkImageView nv = nvn_motion_native_target(r, layers, part != NULL, &nw, &nh);
        if (nv) {
            /* The scene upscale stage: the UI's draws go to the native image (nvn_motion.c). */
            cv[0] = ca[0].imageView = nv;
            w = nw;
            h = nh;
            scale = 0;
        }
    }
    if (w == UINT32_MAX) {
        /* No texture in any slot: nvnCommandBufferSetRenderTargets with every color slot NULL and no depth binds no
         * target, as a count of zero does (a draw for its image stores alone); its null slots are unused attachments
         * with an undefined format in the pipeline. Without a viewport, size the pass to the scissor's far corner. */
        if (!nvn_vk_no_targets(r->st->ncolor, r->st->color, r->st->depth.v) || !nvn_vk_no_target_area(r->st, &w, &h))
            return false;
    }
    VkImageAspectFlags ds_aspects = r->st->depth.v ? nvn_vk_guest_aspect(r->st->depth.v) : 0;
    bool stencil = ds_aspects & VK_IMAGE_ASPECT_STENCIL_BIT;
    bool depth = ds_aspects & VK_IMAGE_ASPECT_DEPTH_BIT;
    *area = (VkRect2D){ { 0, 0 }, { w, h } };
    if (!rc_cur && !part && r->st->ncolor == 1) {
        vimg *v = r->st->color[0].v;
        if (v && v->black_border) {
            if (v->damage.extent.width || r->st->last_viewport || layered || scale || cv[0] != r->st->color[0].view)
                v->black_border = false;
            else
                v->damage = clip(r, *area);
        }
    }
    VkRect2D ra = *area;
    if (part && part->offset.x >= 0 && part->offset.y >= 0 && part->extent.width && part->extent.height &&
        (uint32_t)part->offset.x + part->extent.width <= w && (uint32_t)part->offset.y + part->extent.height <= h)
        ra = *part;
    VkImageView rate = part ? NULL : r->st->shading.attachment;
    /* Without robustFragmentShadingRateAttachmentAccess the attachment must cover the whole render area. */
    if (rate && (w > 16u * r->st->shading.grid.width || h > 16u * r->st->shading.grid.height))
        return false;
    if (RC()->open_pass.open && g_recording && (rc_cur || requested_ssaa == scale) &&
        RC()->open_pass.rate == rate && RC()->open_pass.ncolor == r->st->ncolor &&
        RC()->open_pass.has_depth == depth && RC()->open_pass.has_stencil == stencil &&
        (!(depth || stencil) || RC()->open_pass.depth == dv) && rect_holds(RC()->open_pass.area, ra) &&
        (part || RC()->open_pass.area.extent.width == w) && (part || RC()->open_pass.area.extent.height == h) &&
        RC()->open_pass.layers == layers) {
        bool same = true;
        for (uint32_t i = 0; i < r->st->ncolor && same; i++)
            same = RC()->open_pass.color[i] == cv[i];
        if (same && !(RC()->open_pass.read & writes)) {
            RC()->open_pass.wrote |= writes;
            RC()->open_pass.read |= op_read_bits();
            RC()->op_reads.n = 0;
            RC()->op_reads.full = false;
            return true;
        }
        if (same) {
            /* the op writes an attachment a draw of the pass sampled: the read must see what came before the write */
            nvn_stat_add(&passes_ended_rw, 1);
            nvn_vk_end_rendering();
        }
    }
    /* VkRenderingFragmentShadingRateAttachmentInfoKHR. */
    struct {
        VkStructureType sType;
        const void *pNext;
        VkImageView view;
        VkImageLayout layout;
        VkExtent2D texel;
    } attachment = { (VkStructureType)1000044006, NULL, rate, VK_IMAGE_LAYOUT_GENERAL, { 16, 16 } };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                           .pNext = rate ? &attachment : NULL,
                           .renderArea = ra,
                           .layerCount = layers,
                           .colorAttachmentCount = r->st->ncolor,
                           .pColorAttachments = ca,
                           .pDepthAttachment = depth ? &da : NULL,
                           .pStencilAttachment = stencil ? &da : NULL };
    if (!nvn_vk_begin_report(r, NULL))
        return false;
    if (!rc_cur) {
        nvn_gpuprof_mark_kinds();
        requested_ssaa = scale;
        if (scale)
            nvn_ssaa_begin(r->st, scale, &ri, ca, &da);
        nvn_gpucount_pass_begin();
    }
    VK(vkCmdBeginRendering)(g.cb, &ri);
    if (!rc_cur)
        nvn_gpuprof_pass_begun(ra.extent.width, ra.extent.height);
    nvn_stat_add(&passes_begun, 1);
    RC()->open_pass.open = true;
    RC()->open_pass.what = NULL;
    RC()->open_pass.draws = 0;
    snprintf(RC()->open_pass.fs, sizeof RC()->open_pass.fs, "%s", ra.extent.width != w || ra.extent.height != h ? "part" : "");
    RC()->open_pass.ncolor = r->st->ncolor;
    RC()->open_pass.rate = rate;
    memset(RC()->open_pass.images, 0, sizeof RC()->open_pass.images);
    for (uint32_t i = 0; i < r->st->ncolor; i++) {
        RC()->open_pass.color[i] = cv[i];
        RC()->open_pass.images[i] = r->st->color[i].v;
        RC()->open_pass.level[i] = r->st->color[i].level;
        RC()->open_pass.layer[i] = r->st->color[i].layer;
    }
    RC()->open_pass.images[MAX_RT] = depth || stencil ? r->st->depth.v : NULL;
    RC()->open_pass.depth = depth || stencil ? dv : NULL;
    RC()->open_pass.layers = layers;
    RC()->open_pass.has_depth = depth;
    RC()->open_pass.has_stencil = stencil;
    RC()->open_pass.area = ra;
    RC()->open_pass.wrote = writes;
    RC()->open_pass.read = op_read_bits();
    RC()->op_reads.n = 0;
    RC()->op_reads.full = false;
    return true;
}

/** @brief The scissor rectangle clipped to area. */
static VkRect2D clip(const replay *r, VkRect2D area)
{
    if (!r->st->scissor_set)
        return area;
    int64_t x0 = r->st->scissor.offset.x;
    int64_t y0 = nvn_window_top(nvn_device_origin_mode(), area.extent.height, r->st->scissor.offset.y,
                                   r->st->scissor.extent.height);
    int64_t x1 = x0 + r->st->scissor.extent.width, y1 = y0 + r->st->scissor.extent.height;
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > area.extent.width ? area.extent.width : x1;
    y1 = y1 > area.extent.height ? area.extent.height : y1;
    if (x1 <= x0 || y1 <= y0)
        return (VkRect2D){ { 0, 0 }, { 0, 0 } };
    return (VkRect2D){ { (int32_t)x0, (int32_t)y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } };
}


size_t nvn_vk_lost_stop_text(const char *msg, char *out, size_t cap)
{
    if (!cap)
        return 0;
    size_t n = (size_t)snprintf(out, cap, "%s (then: %s)", nvn_vk_lost_text() ? nvn_vk_lost_text() : "", msg);
    if (n >= cap)
        return cap - 1;
    nvn_draw_history_text(&nvn_recent_draws, nvn_vk_finished(), nvn_vk_submitted(), out + n, cap - n);
    n += strlen(out + n);
    nvn_crumb_lost_text(out + n, cap - n);
    return n + strlen(out + n);
}

/** @brief Keep the fault summary intact; the ordinary formatted fatal path is limited to 512 bytes. */
static int lost_stop(rl_ctx *c, const char *msg)
{
    char *text = malloc(48 * 1024);
    if (!text)
        return rl_guest_fatal(c, "nvn", "%s (then: %s)", nvn_vk_lost_text(), msg);
    nvn_vk_lost_stop_text(msg, text, 48 * 1024);
    rl_report_stop(c, "nvn", text, NULL, NULL, 0);
    free(text);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

/** @brief Stops the game with a report; with capture on, the 8-bit RGBA host images go to the capture folder first. */
int nvn_vk_fatal(rl_ctx *c, const char *fmt, ...)
{
    if (__builtin_expect(rc_cur != NULL, 0))
        return nvn_vk_range_fail("a fatal error inside the range");
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (nvn_vk_lost_text())
        return lost_stop(c, msg);
    return rl_guest_fatal(c, "nvn", "%s", msg);
}

int nvn_vk_stop(replay *r, const char *fmt, ...)
{
    if (r->begin_failed)
        return RL_PENDING;
    /* a thread preparing a range never stops the game: the range is replayed on the replay thread, which stops if the
     * same thing happens there */
    if (__builtin_expect(rc_cur != NULL, 0))
        return nvn_vk_range_fail("a stop inside the range");
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (nvn_vk_lost_text())
        return lost_stop(r->c, msg);
    nvn_vk_flush(r);
    for (uint32_t i = 0; i < g.nimages && i < 16; i++) {
        uint64_t frame;
        vimg *v = g.images[i];
        uint8_t *px = nvn_vk_read_rgba8(r, v);
        if (px && vkf_capture_due(&frame) &&
            vkf_capture_write_stop(frame, i, v->d.width, v->d.height, px, (size_t)v->d.width * 4))
            rl_log(RL_LOG_INFO, "nvn", "texture storage 0x%llx at the stop captured as stop-%06llu-image%02u-%ux%u.png",
                   (unsigned long long)v->storage, (unsigned long long)frame, i, v->d.width, v->d.height);
        free(px);
    }
    return rl_guest_fatal(r->c, "nvn", "%s", msg);
}

/**
 * @brief The part of the bound targets a clear writes (the scissor inside the smallest target), for a pass opened only
 * for it; empty when there is no target. A pass already open over the targets is kept as it is (begin_rendering).
 */
static VkRect2D clear_part(const replay *r)
{
    uint32_t w = UINT32_MAX, h = UINT32_MAX;
    for (uint32_t i = 0; i < r->st->ncolor; i++)
        if (r->st->color[i].v) {
            uint32_t lw = r->st->color[i].v->d.width >> r->st->color[i].level;
            uint32_t lh = r->st->color[i].v->d.height >> r->st->color[i].level;
            w = (lw ? lw : 1) < w ? (lw ? lw : 1) : w;
            h = (lh ? lh : 1) < h ? (lh ? lh : 1) : h;
        }
    if (r->st->depth.v) {
        uint32_t lw = r->st->depth.v->d.width >> r->st->depth.level, lh = r->st->depth.v->d.height >> r->st->depth.level;
        w = (lw ? lw : 1) < w ? (lw ? lw : 1) : w;
        h = (lh ? lh : 1) < h ? (lh ? lh : 1) : h;
    }
    if (w == UINT32_MAX)
        return (VkRect2D){ 0 };
    return clip(r, (VkRect2D){ { 0, 0 }, { w, h } });
}

static bool full_target(const rt *t, VkRect2D rect)
{
    VkImageSubresourceRange rr = range_of(t->v);
    return rr.levelCount == 1 && rr.layerCount == 1 && !t->level && !t->layer && t->v->d.depth <= 1 &&
           !rect.offset.x && !rect.offset.y && rect.extent.width == t->v->d.width && rect.extent.height == t->v->d.height;
}

bool nvn_vk_clears_all(const replay *r, const rt *t)
{
    uint32_t w = t->v->d.width, h = t->v->d.height;
    for (uint32_t i = 0; i < r->st->ncolor; i++) {
        const rt *o = &r->st->color[i];
        if (o->v && ((o->v->d.width >> o->level) < w || (o->v->d.height >> o->level) < h))
            return false;
    }
    const rt *d = &r->st->depth;
    if (d->v && ((d->v->d.width >> d->level) < w || (d->v->d.height >> d->level) < h))
        return false;
    VkRect2D full = { { 0, 0 }, { w, h } }, c = clip(r, full);
    return full_target(t, c);
}

static bool full_color_mask(VkFormat f, uint32_t mask)
{
    if (mask == 0xf)
        return true;
    if ((f >= VK_FORMAT_R8_UNORM && f <= VK_FORMAT_R8_SRGB) ||
        (f >= VK_FORMAT_R16_UNORM && f <= VK_FORMAT_R16_SFLOAT) ||
        (f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32_SFLOAT))
        return (mask & 1) != 0;
    if ((f >= VK_FORMAT_R8G8_UNORM && f <= VK_FORMAT_R8G8_SRGB) ||
        (f >= VK_FORMAT_R16G16_UNORM && f <= VK_FORMAT_R16G16_SFLOAT) ||
        (f >= VK_FORMAT_R32G32_UINT && f <= VK_FORMAT_R32G32_SFLOAT))
        return (mask & 3) == 3;
    return false;
}

/**
 * @brief Isolate a clear from other attachments and any open samples-passed query. Keep the original target set
 * for subsequent guest draws. A texture supplies its own rect; attachment clears use the original set's scissor.
 */
static int clear_one(replay *r, rt t, VkRect2D rect, const uint8_t *color, uint32_t mask, uint32_t stencil,
                     const char *what)
{
    if (!rect.extent.width || !rect.extent.height)
        return RL_OK;
    nvn_gfx *st = r->st;
    rt saved_color = st->color[0], saved_depth = st->depth;
    uint32_t saved_n = st->ncolor;
    nvn_vk_end_rendering();
    st->ncolor = color ? 1 : 0;
    st->color[0] = color ? t : (rt){ 0 };
    st->depth = color ? (rt){ 0 } : t;
    VkRect2D area;
    bool full = color && !st->cond_buf && full_color_mask(t.format ? t.format : t.v->format, mask) &&
                full_target(&t, rect);
    bool ok = begin_rendering(r, &area, false, &rect, full ? t.v : NULL, 0);
    if (ok) {
        if (color && !rc_cur && !t.level)
            nvn_motion_ui_written(t.v);
        RC()->open_pass.what = "clear";
        if (color && mask == 0xf) {
            VkClearAttachment ca = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
            memcpy(&ca.clearValue.color, color, 16);
            VkClearRect cr = { .rect = rect, .layerCount = 1 };
            nvn_cond_begin(st);
            VK(vkCmdClearAttachments)(g.cb, 1, &ca, 1, &cr);
            nvn_cond_end(st);
        } else {
            ok = nvn_clear_draw(st, &t, rect, color, mask, stencil);
        }
        nvn_vk_end_rendering();
        if (ok && !st->cond_buf && color && full_color_mask(t.format ? t.format : t.v->format, mask))
            written_rect(t.v, t.level, t.layer, 1, rect);
        else if (ok)
            nvn_vk_written(t.v);
    }
    st->ncolor = saved_n;
    st->color[0] = saved_color;
    st->depth = saved_depth;
    return ok ? RL_OK : nvn_vk_stop(r, "no host pass for %s", what);
}

static int clear_color_to(replay *r, uint32_t idx, const uint8_t *val);

/**
 * @brief Whether a clear runs: like draws, clears obey the render enable (nvnCommandBufferSetRenderEnable and its
 * conditional form). A game guards a pass's setup clears with a query result, and the console skips them when the
 * condition fails, keeping what the targets hold.
 */
static int clear_enabled(replay *r, bool *run)
{
    return nvn_draw_render_enabled_gpu(r, run);
}

/**
 * @brief nvnCommandBufferClearColor, Colori and Colorui(index, color, mask): render target index set to color, four
 * floats, signed or unsigned integers. The 16 bytes go to the host clear as they are: Vulkan reads a clear color as
 * float, int or uint by the attachment's format, as the console's clear reads it by the target's.
 */
static int clear_color(replay *r, const nvn_cmd *e)
{
    bool run = true;
    int rc = clear_enabled(r, &run);
    if (rc != RL_OK || !run)
        return rc;
    uint32_t idx = (uint32_t)e->x[1], mask = (uint32_t)e->x[3];
    const uint8_t *val = nvn_cmd_bytes(r->s, e->x[2]);
    if (idx >= r->st->ncolor || !r->st->color[idx].v)
        return nvn_vk_stop(r, "%s of render target %u, which is not set", nvn_cmd_name(e->op), idx);
    if (!val)
        return nvn_vk_stop(r, "%s without a color", nvn_cmd_name(e->op));
    if (mask == 0)
        return RL_OK;
    if (mask > 0xf)
        return nvn_vk_stop(r, "%s with channel mask 0x%x", nvn_cmd_name(e->op), mask);
    if (mask != 0xf && NVN_OWNER("a partial-channel color clear"))
        return RL_PENDING;
    if (mask != 0xf)
        return clear_one(r, r->st->color[idx], clear_part(r), val, mask, 0, nvn_cmd_name(e->op));
    return clear_color_to(r, idx, val);
}

static int clear_color_to(replay *r, uint32_t idx, const uint8_t *val)
{
    vimg *v = r->st->color[idx].v;
    bool full = !r->st->cond_buf && nvn_vk_clears_all(r, &r->st->color[idx]);
    if (v->sync_pending && NVN_OWNER("clear an attachment awaiting sync"))
        return RL_PENDING;
    VkRect2D area, part = clear_part(r);
    static const float black[4] = { 0, 0, 0, 1 };
    bool display = !rc_cur && full && r->st->ncolor == 1 && !r->st->depth.v && (v->d.flags & 1u) &&
                   v->d.target == 1 && v->format == VK_FORMAT_R8G8B8A8_SRGB &&
                   (!r->st->color[idx].format || r->st->color[idx].format == v->format) &&
                   !memcmp(val, black, sizeof black);
    bool bounded = display && v->black_border && v->damage.extent.width && rect_holds(part, v->damage);
    if (bounded)
        part = v->damage;
    r->st->shading.attachment = NULL; /* Clears do not consume the previous draw's shading rate. */
    if (!begin_rendering(r, &area, false, part.extent.width ? &part : NULL, full ? v : NULL, 0))
        return nvn_vk_stop(r, "a color clear without render targets");
    VkClearAttachment ca = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = idx };
    memcpy(&ca.clearValue.color, val, 16);
    if (rl_cfg()->trace_os)
        NVN_OWNER_LOG(RL_LOG_INFO, "nvn", "clear target %u (storage 0x%llx) to %g %g %g %g", idx,
               (unsigned long long)r->st->color[idx].v->storage, (double)ca.clearValue.color.float32[0],
               (double)ca.clearValue.color.float32[1], (double)ca.clearValue.color.float32[2],
               (double)ca.clearValue.color.float32[3]);
    VkRect2D actual = clip(r, area);
    VkClearRect cr = { .rect = bounded ? part : actual, .layerCount = 1 };
    if (cr.rect.extent.width && cr.rect.extent.height) {
        if (!rc_cur && !r->st->color[idx].level)
            nvn_motion_ui_written(r->st->color[idx].v);
        nvn_cond_begin(r->st);
        VK(vkCmdClearAttachments)(g.cb, 1, &ca, 1, &cr);
        nvn_cond_end(r->st);
        rt *t = &r->st->color[idx];
        if (!r->st->cond_buf)
            written_rect(v, t->level, t->layer, 1, actual);
        else
            nvn_vk_written(v);
        if (display) {
            v->black_border = full_target(t, actual);
            v->damage = (VkRect2D){ 0 };
        }
    }
    return RL_OK;
}

int nvn_vk_clear_check(replay *r, vimg *v)
{
    nvn_gfx *st = r->st;
    st->ncolor = 1;
    st->color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    const float red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 };
    st->scissor_set = false;
    if (clear_color_to(r, 0, (const uint8_t *)red) != RL_OK)
        return 1;
    nvn_vk_end_rendering();
    st->scissor_set = true;
    st->scissor = (VkRect2D){ { 2, 2 }, { 3, 3 } };
    VkRect2D want = clip(r, (VkRect2D){ { 0, 0 }, { v->d.width, v->d.height } });
    if (clear_color_to(r, 0, (const uint8_t *)green) != RL_OK)
        return 2;
    bool area_ok = RC()->open_pass.open && RC()->open_pass.area.offset.x == want.offset.x && RC()->open_pass.area.offset.y == want.offset.y &&
                   RC()->open_pass.area.extent.width == want.extent.width && RC()->open_pass.area.extent.height == want.extent.height;
    nvn_vk_end_rendering();
    st->scissor_set = false;
    if (!area_ok)
        return 3; /* the pass covers only the scissor */
    uint8_t *px = nvn_vk_read_rgba8(r, v);
    if (!px)
        return 4;
    int rc = 0;
    for (uint32_t y = 0; y < v->d.height && !rc; y++)
        for (uint32_t x = 0; x < v->d.width && !rc; x++) {
            bool in = (int32_t)x >= want.offset.x && x < want.offset.x + want.extent.width && (int32_t)y >= want.offset.y &&
                      y < want.offset.y + want.extent.height;
            const uint8_t *p = px + ((size_t)y * v->d.width + x) * 4;
            if (in ? p[1] != 255 || p[0] != 0 : p[0] != 255 || p[1] != 0)
                rc = 5; /* inside green, outside still red */
        }
    free(px);
    return rc;
}

static int clear_depth_stencil(replay *r, const nvn_cmd *e)
{
    bool run = true;
    int rc = clear_enabled(r, &run);
    if (rc != RL_OK || !run)
        return rc;
    float depth;
    memcpy(&depth, &e->d[0], sizeof depth);
    bool depth_mask = (uint32_t)e->x[1] != 0;
    uint32_t stencil = (uint32_t)e->x[2], stencil_mask = (uint32_t)e->x[3] & 0xff;
    if (!r->st->depth.v)
        return nvn_vk_stop(r, "nvnCommandBufferClearDepthStencil without a depth target");
    VkImageAspectFlags logical = nvn_vk_guest_aspect(r->st->depth.v);
    if (stencil_mask && stencil_mask != 0xff && (logical & VK_IMAGE_ASPECT_STENCIL_BIT)) {
        rc = clear_one(r, r->st->depth, clear_part(r), NULL, stencil_mask, stencil, nvn_cmd_name(e->op));
        if (rc != RL_OK)
            return rc;
        stencil_mask = 0; /* The ordinary clear below still handles an enabled depth write. */
    }
    VkImageAspectFlags aspect = 0;
    if (depth_mask && (logical & VK_IMAGE_ASPECT_DEPTH_BIT))
        aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (stencil_mask && (logical & VK_IMAGE_ASPECT_STENCIL_BIT))
        aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!aspect)
        return RL_OK;
    vimg *v = r->st->depth.v;
    bool full = aspect == logical && !r->st->cond_buf && nvn_vk_clears_all(r, &r->st->depth);
    VkRect2D area, part = clear_part(r);
    r->st->shading.attachment = NULL;
    if (!begin_rendering(r, &area, false, part.extent.width ? &part : NULL, full ? v : NULL, 0))
        return nvn_vk_stop(r, "a depth clear without render targets");
    VkClearAttachment ca = { .aspectMask = aspect, .clearValue.depthStencil = { depth, stencil & 0xff } };
    VkClearRect cr = { .rect = clip(r, area), .layerCount = 1 };
    if (cr.rect.extent.width && cr.rect.extent.height) {
        nvn_cond_begin(r->st);
        VK(vkCmdClearAttachments)(g.cb, 1, &ca, 1, &cr);
        nvn_cond_end(r->st);
        if (aspect == logical && !r->st->cond_buf)
            written_rect(v, r->st->depth.level, r->st->depth.layer, 1, cr.rect);
        else
            nvn_vk_written(v);
    }
    return RL_OK;
}

bool nvn_vk_rt_inside(const nvn_tex_desc *d, uint32_t level, uint32_t layer)
{
    vimg v = { .d = *d };
    VkImageSubresourceRange rr = range_of(&v);
    if (level >= rr.levelCount)
        return false;
    return layer < (d->target == NVN_TARGET_3D ? depth_of(d, level) : rr.layerCount);
}

/**
 * @brief The view of level and count layers from layer of v (depth slices of a 3D image, which is made 2D array
 * compatible): 2D for one layer, else a 2D array that a layered draw renders into. Made the first time.
 */
static VkImageView sub_view(vimg *v, uint32_t level, uint32_t layer, uint32_t count, VkFormat format)
{
    VkFormat own = format == v->format ? VK_FORMAT_UNDEFINED : format;
    for (uint32_t i = 0; i < v->nsub; i++)
        if (v->sub[i].level == level && v->sub[i].layer == layer && v->sub[i].count == count &&
            v->sub[i].format == own)
            return v->sub[i].view;
    if (NVN_OWNER("a layered image view cache miss"))
        return NULL;
    if (v->nsub == v->capsub) {
        uint32_t cap = v->capsub ? 2 * v->capsub : 8;
        struct vsub *n = realloc(v->sub, cap * sizeof *n);
        if (!n)
            return NULL;
        v->sub = n;
        v->capsub = cap;
    }
    VkImageViewUsageCreateInfo vu;
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                  .pNext = plain_usage(v, &vu),
                                  .image = v->image,
                                  .viewType = count > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                                  .format = format,
                                  .subresourceRange = { v->aspect, level, 1, layer, count } };
    VkImageView view;
    if (VK(vkCreateImageView)(g.dev, &vci, NULL, &view) != VK_SUCCESS)
        return NULL;
    v->sub[v->nsub++] = (struct vsub){ level, layer, count, view, own };
    return view;
}

/** @brief The linear or sRGB twin of an 8-bit color format a texture view may name for a render target, else VK_FORMAT_UNDEFINED. */
VkFormat nvn_vk_color_twin(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    default: return VK_FORMAT_UNDEFINED;
    }
}

bool nvn_vk_block_alias(const nvn_tex_desc *d, uint32_t view_format, nvn_tex_desc *ad)
{
    uint32_t bpb, bw, bh, vbpb, vbw, vbh;
    if (!nvn_tex_format(d->format, &bpb, &bw, &bh) || !nvn_tex_format(view_format, &vbpb, &vbw, &vbh) ||
        (bw == 1 && bh == 1) || vbw != 1 || vbh != 1 || vbpb != bpb || (d->levels ? d->levels : 1) != 1 ||
        d->samples > 1 || d->target == NVN_TARGET_BUFFER)
        return false;
    *ad = *d;
    ad->format = view_format;
    ad->width = (d->width + bw - 1) / bw;
    ad->height = (d->height + bh - 1) / bh;
    return nvn_tex_layout(ad) && ad->size == d->size;
}

/* A mutable-format image can be rendered through another color format in the same texel-size class. */
static bool rt_view_format_ok(uint32_t tex_format, uint32_t view_format)
{
    uint32_t bpb, bw, bh, vbpb, vbw, vbh;
    VkImageAspectFlags ta = 0, va = 0;
    if (!nvn_tex_format(tex_format, &bpb, &bw, &bh) || !nvn_tex_format(view_format, &vbpb, &vbw, &vbh) ||
        bw != 1 || bh != 1 || vbw != 1 || vbh != 1 || bpb != vbpb ||
        !nvn_vk_format_renders_as_guest(tex_format) || !nvn_vk_format_renders_as_guest(view_format))
        return false;
    VkFormat tf = nvn_vk_format(tex_format, &ta), vf = nvn_vk_format(view_format, &va);
    return tf != VK_FORMAT_UNDEFINED && vf != VK_FORMAT_UNDEFINED && ta == VK_IMAGE_ASPECT_COLOR_BIT &&
           va == VK_IMAGE_ASPECT_COLOR_BIT;
}

/** @brief The shape family of an NVN texture target for drawing: 1D, single-sample 2D (2D, rectangle, arrays, cubes, 3D), multisample. */
static int rt_family(uint32_t target)
{
    switch (target) {
    case 0: case 3: return 1;                                          /* 1D, 1D array */
    case 1: case 2: case 4: case 7: case NVN_TARGET_CUBEMAP: case NVN_TARGET_CUBEMAP_ARRAY: return 2;
    case NVN_TARGET_2D_MULTISAMPLE: case NVN_TARGET_2D_MULTISAMPLE_ARRAY: return 3;
    default: return 0;                                                 /* buffer, unknown */
    }
}

bool nvn_vk_rt_view_target(uint32_t tex_target, uint32_t view_target, bool *single)
{
    *single = false;
    if (view_target == tex_target)
        return rt_family(tex_target) != 0;
    if (!rt_family(tex_target) || rt_family(view_target) != rt_family(tex_target))
        return false;
    /* a 3D view draws depth slices: only of a 3D texture */
    if (view_target == NVN_TARGET_3D)
        return false;
    *single = view_target == 0 || view_target == 1 || view_target == 7 || view_target == NVN_TARGET_2D_MULTISAMPLE;
    return true;
}

/** @brief Makes *t the render target of texture tex seen through the view bytes view (NULL for none). */
static int target_of(replay *r, uint64_t tex, const uint8_t *view, rt *t)
{
    memset(t, 0, sizeof *t);
    if (!tex)
        return RL_OK;
    if (!(t->v = image_of_use(r, tex, true)))
        return NVN_PENDING();
    if (!nvn_vk_format_renders_as_guest(t->v->d.format))
        return nvn_vk_stop(r, "render target 0x%llx: format %u is sampled only", (unsigned long long)tex, t->v->d.format);
    t->format = VK_FORMAT_UNDEFINED;
    uint32_t view_layers = 0;
    if (view) {
        nvn_view nv;
        int rc = nvn_view_read(r->c, r->mem, view, &nv);
        if (rc != RL_OK)
            return rc;
        nvn_tex_desc alias_desc;
        if (nv.has_format && nv.format != t->v->d.format && (!nv.has_levels || nv.base_level == 0) &&
            nvn_vk_block_alias(&t->v->d, nv.format, &alias_desc)) {
            if (!(t->v = image_of_desc(r, &alias_desc, tex, true)))
                return NVN_PENDING();
        }
        if (nv.has_format && nv.format != t->v->d.format) {
            VkImageAspectFlags va = 0;
            VkFormat want = nvn_vk_format(nv.format, &va);
            if (va == VK_IMAGE_ASPECT_COLOR_BIT || va == 0) {
                if (want != VK_FORMAT_UNDEFINED && (t->v->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
                    (want == nvn_vk_color_twin(t->v->format) ||
                     (t->v->d.samples <= 1 && rt_view_format_ok(t->v->d.format, nv.format)))) {
                    VkFormatProperties fp;
                    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, want, &fp);
                    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
                        t->format = want;
                }
            }
        }
        /* A view's swizzle and depth-stencil mode are texture header (TIC) fields that only sampling reads; the
         * render target state (address, format, tile mode, array mode, base layer) has neither, so drawing ignores
         * them. A view target of the texture's own shape family picks one layer (2D, rectangle, 2D multisample) or
         * the layers of the view (arrays, cubes). */
        bool single = false;
        if ((nv.has_format && nv.format != t->v->d.format && !t->format) ||
            (nv.has_target && !nvn_vk_rt_view_target(t->v->d.target, nv.target, &single)) ||
            (nv.has_levels && nv.base_level < 0) || (nv.has_layers && (nv.min_layer < 0 || nv.num_layers < 0)))
            return nvn_vk_stop(r,
                        "render target 0x%llx (format %u, target %u) through a texture view: format %d:%u, "
                        "swizzle %d:%u,%u,%u,%u, target %d:%u, levels %d:%d+%d, layers %d:%d+%d",
                        (unsigned long long)tex, t->v->d.format, t->v->d.target, nv.has_format, nv.format,
                        nv.has_swizzle, nv.swizzle[0], nv.swizzle[1], nv.swizzle[2], nv.swizzle[3], nv.has_target,
                        nv.target, nv.has_levels, nv.base_level, nv.num_levels, nv.has_layers, nv.min_layer,
                        nv.num_layers);
        t->level = nv.has_levels ? (uint32_t)nv.base_level : 0;
        t->layer = nv.has_layers ? (uint32_t)nv.min_layer : 0;
        view_layers = nv.has_layers && nv.num_layers > 0 ? (uint32_t)nv.num_layers : 0;
        if (single)
            view_layers = 1;
    }
    VkImageSubresourceRange rr = range_of(t->v);
    if (!nvn_vk_rt_inside(&t->v->d, t->level, t->layer))
        return nvn_vk_stop(r, "render target 0x%llx at level %u layer %u, outside it", (unsigned long long)tex, t->level,
                    t->layer);
    VkFormat drawn = t->format ? t->format : t->v->format;
    bool whole = rr.levelCount == 1 && rr.layerCount == 1 && t->v->d.target != NVN_TARGET_3D && drawn == t->v->format;
    t->format = drawn;
    t->view = whole ? t->v->view : sub_view(t->v, t->level, t->layer, 1, drawn);
    uint32_t total = t->v->d.target == NVN_TARGET_3D ? depth_of(&t->v->d, t->level) : rr.layerCount;
    t->layers = total - t->layer;
    if (view_layers && view_layers < t->layers)
        t->layers = view_layers;
    if (!t->view)
        return nvn_vk_stop(r, "no host view of render target 0x%llx", (unsigned long long)tex);
    return RL_OK;
}

/** @brief Images moved to device memory and their bytes (nvn_vk_moved_stats). */
static uint64_t moved_images, moved_bytes;

void nvn_vk_moved_stats(uint64_t *images, uint64_t *bytes)
{
    *images = moved_images;
    *bytes = moved_bytes;
}

/** @brief Makes t's view again after its image moved (nvn_vk_to_device), as target_of made it. */
static void rt_view_again(rt *t)
{
    VkImageSubresourceRange rr = range_of(t->v);
    VkFormat drawn = t->format ? t->format : t->v->format;
    bool whole = rr.levelCount == 1 && rr.layerCount == 1 && t->v->d.target != NVN_TARGET_3D && drawn == t->v->format;
    t->view = whole ? t->v->view : sub_view(t->v, t->level, t->layer, 1, drawn);
}

/** @brief Decoded ASTC images moved back to system memory by nvn_vk_demote_idle, and their bytes. */
static uint64_t demoted_images, demoted_bytes;

/**
 * @brief Moves v into device memory (to_sys false) or system memory (to_sys true): a twin image in that memory takes
 * all of its levels and layers by a copy on the device, v takes the twin's image, memory and views, the old ones are
 * freed once the batch being recorded has run, and the slots and render target state naming v are written again.
 */
static bool image_move(replay *r, vimg *v, bool to_sys)
{
    if (v->sysmem == to_sys)
        return true;
    int32_t t = -1;
    VkImage image = NULL;
    VkDeviceMemory memory = NULL;
    VkMemoryRequirements req;
    vimg *husk = calloc(1, sizeof *husk);
    vimg **grown = g.nretired == g.capretired ? realloc(g.retired, (g.capretired ? 2 * g.capretired : 64) * sizeof *grown)
                                              : g.retired;
    if (grown && grown != g.retired) {
        g.retired = grown;
        g.capretired = g.capretired ? 2 * g.capretired : 64;
    }
    if (husk && grown && VK(vkCreateImage)(g.dev, &v->ci, NULL, &image) == VK_SUCCESS) {
        VK(vkGetImageMemoryRequirements)(g.dev, image, &req);
        t = to_sys ? nvn_vk_mem_type_outside(req.memoryTypeBits)
                   : nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                     .allocationSize = req.size,
                                     .memoryTypeIndex = (uint32_t)t };
        if (t < 0 || nvn_memsites_allocate(v->memory_purpose, &mai, &memory) != VK_SUCCESS ||
            VK(vkBindImageMemory)(g.dev, image, memory, 0) != VK_SUCCESS)
            t = -1;
    }
    if (t < 0) {
        if (memory)
            VK(vkFreeMemory)(g.dev, memory, NULL);
        if (image)
            VK(vkDestroyImage)(g.dev, image, NULL);
        free(husk);
        /* a demotion that finds no room leaves the image in device memory: it reads the same */
        if (to_sys)
            return true;
        /* the image stays in system memory: it reads the same, only slower */
        (void)rl_report_unknown(0x4e564e53594d4f56ull, "nvn",
                                "an image in system memory could not be moved to device memory (no room or no memory): "
                                "it stays there");
        v->sysmem = false;
        v->memory_type = v->reuse_type = -1;
        image_bytes_sysmem -= v->memory_size;
        return true;
    }
    if (!nvn_vk_begin(r)) {
        VK(vkFreeMemory)(g.dev, memory, NULL);
        VK(vkDestroyImage)(g.dev, image, NULL);
        free(husk);
        nvn_vk_fatal(r->c, "the host device could not begin a command buffer");
        return false;
    }
    VkImageSubresourceRange br = nvn_vk_barrier_range(v);
    VkImageMemoryBarrier ib[2] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
          .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
          .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = v->image,
          .subresourceRange = br },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = image,
          .subresourceRange = br },
    };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2,
                             ib);
    for (uint32_t l = 0; l < v->ci.mipLevels; l++) {
        VkExtent3D e = { v->ci.extent.width >> l ? v->ci.extent.width >> l : 1,
                         v->ci.extent.height >> l ? v->ci.extent.height >> l : 1,
                         v->ci.extent.depth >> l ? v->ci.extent.depth >> l : 1 };
        VkImageSubresourceLayers sl = { v->aspect, l, 0, v->ci.arrayLayers };
        VkImageCopy ic = { .srcSubresource = sl, .dstSubresource = sl, .extent = e };
        VK(vkCmdCopyImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    }
    VkImageMemoryBarrier after = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                   .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = image,
                                   .subresourceRange = br };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                             1, &after);
    husk->image = v->image;
    husk->memory = v->memory;
    husk->memory_size = v->memory_size;
    husk->reuse_type = -1;
    v->reuse_type = -1;
    husk->sysmem = v->sysmem;
    husk->view = v->view;
    memcpy(husk->views, v->views, sizeof husk->views);
    husk->rate_view = v->rate_view;
    husk->sub = v->sub;
    husk->nsub = v->nsub;
    husk->capsub = v->capsub;
    /* the kept views are of the old image: they go with it */
    husk->kept = v->kept;
    husk->nkept = v->nkept;
    husk->capkept = v->capkept;
    husk->retire_after = nvn_vk_submitted() + 1;
    g.retired[g.nretired++] = husk;
    image_bytes_live += req.size;
    if (to_sys) {
        demoted_images++;
        demoted_bytes += req.size;
        image_bytes_sysmem += req.size;
    } else {
        moved_images++;
        moved_bytes += req.size;
    }
    v->image = image;
    v->memory = memory;
    v->memory_size = req.size;
    v->memory_type = t;
    v->sysmem = to_sys;
    v->view = NULL;
    memset(v->views, 0, sizeof v->views);
    v->rate_view = NULL;
    v->sub = NULL;
    v->nsub = v->capsub = 0;
    v->kept = NULL;
    v->nkept = v->capkept = 0;
    nvn_label_object(VK_OBJECT_TYPE_IMAGE, (uint64_t)v->image, "nvn 0x%llx format %u %ux%ux%u", (unsigned long long)v->storage,
                     v->d.format, v->d.width, v->d.height, v->d.depth ? v->d.depth : 1);
    if (main_view(v) != VK_SUCCESS) {
        nvn_vk_fatal(r->c, "texture over 0x%llx: no view of it after its move to device memory",
                     (unsigned long long)v->storage);
        return false;
    }
    for (uint32_t q = 0; q < MAX_QUEUES && queues[q].st; q++) {
        nvn_gfx *st = queues[q].st;
        if (st->depth.v == v)
            rt_view_again(&st->depth);
        for (uint32_t i = 0; i < MAX_RT; i++)
            if (st->color[i].v == v)
                rt_view_again(&st->color[i]);
    }
    return nvn_texset_image_moved(r, v);
}

bool nvn_vk_to_device(replay *r, vimg *v) { return image_move(r, v, false); }

bool nvn_vk_demotable(const vimg *v, uint64_t presents, uint64_t idle)
{
    return v->decoded && !v->sysmem && !v->written && presents - v->hot_present >= idle;
}

uint32_t nvn_vk_demote_idle(replay *r, uint64_t idle, uint64_t budget)
{
    if (nvn_vk_mem_type_outside(~0u) < 0)
        return 0;
    uint32_t n = 0;
    uint64_t moved = 0;
    for (uint32_t i = 0; i < g.nimages && moved < budget; i++) {
        vimg *v = g.images[i];
        if (!nvn_vk_demotable(v, g.presents, idle) || image_named(v))
            continue;
        uint64_t before = demoted_images;
        if (!image_move(r, v, true))
            return n;
        if (demoted_images != before) {
            n++;
            moved += v->memory_size;
        }
    }
    return n;
}

void nvn_vk_demoted_stats(uint64_t *images, uint64_t *bytes)
{
    *images = demoted_images;
    *bytes = demoted_bytes;
}

static int set_render_targets(replay *r, const nvn_cmd *e)
{
    uint32_t n = (uint32_t)e->x[1];
    const uint64_t *colors = nvn_cmd_bytes(r->s, e->x[2]), *views = nvn_cmd_bytes(r->s, e->x[3]);
    if (n > MAX_RT)
        return nvn_vk_stop(r, "nvnCommandBufferSetRenderTargets with %u color targets", n);
    r->st->ncolor = n;
    for (uint32_t i = 0; i < n; i++) {
        int rc = target_of(r, colors ? colors[i] : 0, views && views[i] ? nvn_cmd_bytes(r->s, views[i]) : NULL,
                           &r->st->color[i]);
        if (rc != RL_OK)
            return rc;
    }
    return target_of(r, e->x[4], nvn_cmd_bytes(r->s, e->x[5]), &r->st->depth);
}

static int zcull_transfer(replay *r, const nvn_cmd *e)
{
    if (rc_cur)
        return nvn_vk_range_fail("ZCull metadata requires serial replay");
    uint64_t size = e->x[2];
    if (!size)
        return RL_OK;
    serial_queue_state *owner = serial_queue(r->queue);
    if (!owner || owner->st != r->st)
        return nvn_vk_stop(r, "ZCull metadata needs an owning queue");
    const uint64_t max_size = 64ull * 1024 * 1024;
    uint64_t addr = nvn_gpu_guest(e->x[1]);
    bool restore = e->op == NVN_CMD_RESTORE_ZCULL_DATA;
    nvn_guest_view view = nvn_guest(r->mem);
    if (size > max_size || !nvn_guest_access(view, addr, size, restore ? RL_VM_R : RL_VM_W))
        return nvn_vk_stop(r, "%s: invalid ZCull storage span", nvn_cmd_name(e->op));
    if (!nvn_vk_flush(r) || !nvn_vk_reading_guest(addr, size))
        return nvn_vk_stop(r, "the host device failed a submit");
    nvn_span_touch(addr, size);
    if (restore) {
        const uint8_t *src = nvn_rd("ZCull restore", r->mem, addr, size);
        if (!src)
            return RL_PENDING;
        uint8_t *data = realloc(owner->zcull, (size_t)size);
        if (!data)
            return nvn_vk_stop(r, "out of memory storing ZCull metadata");
        memcpy(data, src, (size_t)size);
        owner->zcull = data;
        owner->zcull_size = (size_t)size;
    } else {
        uint64_t copy = owner->zcull_size < size ? owner->zcull_size : size;
        if (copy)
            nvn_replay_write(NVN_RW_COPY, view, addr, owner->zcull, copy);
        static const uint8_t zeros[4096];
        for (uint64_t at = copy; at < size;) {
            uint64_t len = size - at < sizeof zeros ? size - at : sizeof zeros;
            nvn_replay_write(NVN_RW_FILL, view, addr + at, zeros, len);
            at += len;
        }
    }
    return RL_OK;
}

static int copy_buffer_to_buffer(replay *r, const nvn_cmd *e)
{
    uint64_t src = nvn_gpu_guest(e->x[1]), dst = nvn_gpu_guest(e->x[2]), size = e->x[3];
    if (!size)
        return RL_OK;
    /* Snapshot an overlapping source before cancelling reports on the destination.
     * A host copy depends on its source, not on every command recorded before it. */
    uint8_t *snapshot = NULL;
    if (nvn_counters_report_due(src, size)) {
        snapshot = malloc(size);
        if (!snapshot)
            return nvn_vk_stop(r, "no memory for a buffer copy source");
        for (uint64_t i = 0; i < size;) {
            unsigned n = size - i < 16 ? (unsigned)(size - i) : 16, mask;
            if (!nvn_counters_forward(r, src + i, n, snapshot + i, &mask))
                goto failed;
            for (unsigned j = 0; j < n; j++) {
                if (mask & (1u << j))
                    continue;
                if (!nvn_vk_reading_guest(src + i + j, 1))
                    goto failed;
                snapshot[i + j] = *nvn_rd("buffer copy source", r->mem, src + i + j, 1);
            }
            i += n;
        }
    } else if (!nvn_vk_reading_guest(src, size))
        goto failed;
    if (!nvn_vk_reading_guest(dst, size))
        goto failed;
    nvn_wwatch_note(dst, size, "nvnCommandBufferCopyBufferToBuffer on the CPU");
    nvn_replay_write(NVN_RW_COPY, nvn_guest(r->mem), dst, snapshot ? snapshot : nvn_rd("buffer copy source", r->mem, src, size), size);
    nvn_indirect_write(dst, size, NVN_IND_COPY);
    free(snapshot);
    return RL_OK;
failed:
    free(snapshot);
    return nvn_vk_stop(r, "the host device failed a submit");
}

/**
 * @brief nvnCommandBufferClearBuffer(buffer address, size, value): the size bytes at the address become the 32-bit
 * value repeated, in the order the commands execute. In a pool imported into the host device it is a GPU fill of the
 * pool's buffer; elsewhere the guest bytes are written once the work before it is done. A mirrored pool takes the
 * CPU's writes (and a new one its first upload) before the fill, and the fill's bytes are noted for the readback, so
 * a CPU read after the batch sees the value with no NVN sync of its own.
 */
static int clear_buffer(replay *r, const nvn_cmd *e)
{
    uint64_t at = nvn_gpu_guest(e->x[1]), size = e->x[2], off;
    uint32_t value = (uint32_t)e->x[3];
    void *pool;
    if (!size)
        return RL_OK;
    if (size % 4 == 0 && nvn_guest_buffer(at, size, &pool, &off) && off % 4 == 0) {
        bool mirror = nvn_mirror_buffer(pool);
        if (mirror && rc_cur)
            return nvn_vk_range_fail("a mirrored buffer write");
        if (mirror && !nvn_mirror_sync(r, false))
            return nvn_vk_stop(r, "the host device failed to bring a memory pool up to date for "
                                  "nvnCommandBufferClearBuffer: %s",
                               nvn_mirror_failure());
        if (!nvn_vk_begin_report(r, NULL))
            return RL_PENDING;
        nvn_vk_barrier(g.cb);
        if (!nvn_vk_fill(g.cb, (VkBuffer)pool, off, size, value))
            return nvn_vk_stop(r, "the host device cannot clear a buffer past %llu MiB",
                               (unsigned long long)(NVN_VK_FILL_LIMIT >> 20));
        nvn_vk_barrier(g.cb);
#ifdef RL_CHECKS
        if (nvn_test_store_gpu && e->x[1] == nvn_test_store_gpu)
            nvn_pool_stored(e->x[1]);
#endif
        if (mirror)
            nvn_mirror_written_by(e->x[1], size, NVN_MW_FILL);
        if (rc_cur)
            mark_log(MARK_RANGE, NULL, 0, NVN_WRITE_DEVICE, false, at, size, NULL, 0, NULL, 0);
        else
            nvn_notify_write(at, size, NVN_WRITE_DEVICE, NULL);
        return RL_OK;
    }
    if (NVN_OWNER("clear guest memory on the CPU"))
        return RL_PENDING;
    if (!nvn_vk_reading_guest(at, size))
        return nvn_vk_stop(r, "the host device failed a submit");
    nvn_replay_fill32(NVN_RW_FILL, nvn_guest(r->mem), at, value, size);
    return RL_OK;
}

/**
 * @brief nvnCommandBufferUpdateUniformBuffer(buffer address, buffer size, offset, size, data): the data, copied when
 * the command was recorded, lands at the buffer's offset in the order the commands execute, so draws before it read
 * the old bytes and draws after it the new ones. In a pool imported into the host device it is a GPU write into
 * the pool's buffer, where the draws read their uniform buffers from; elsewhere it is a copy into guest memory. A
 * mirrored pool syncs first and the bytes are noted for the readback, as for ClearBuffer.
 */
/** @brief UpdateUniformBuffer commands by where they fell (RELIFT_NVN_KIND_STATS): with a render pass open,
 * right after another update (no other command between), and the commands between two updates of one set. */
static struct {
    uint64_t n, in_pass, after_update, same_set;
    const nvn_cmdset *last_set;
    uint32_t last_pos;
} ubo_stat;

static int update_uniform_buffer(replay *r, const nvn_cmd *e)
{
    if (kind_on()) {
        ubo_stat.n++;
        ubo_stat.in_pass += RC()->open_pass.open;
        if (ubo_stat.last_set == r->s) {
            ubo_stat.same_set++;
            ubo_stat.after_update += r->pos == ubo_stat.last_pos + 1;
        }
        ubo_stat.last_set = r->s;
        ubo_stat.last_pos = r->pos;
    }
    uint64_t size = e->x[4];
    const void *data = nvn_cmd_bytes(r->s, e->x[5]);
    if (!size)
        return RL_OK;
    if (!data)
        return nvn_vk_stop(r, "%s without its data", nvn_cmd_name(e->op));
    uint64_t at = nvn_gpu_guest(e->x[1]) + e->x[3], off;
    void *pool;
    if (size <= 65536 && size % 4 == 0 && nvn_guest_buffer(at, size, &pool, &off) && off % 4 == 0) {
        bool mirror = nvn_mirror_buffer(pool);
        if (mirror && rc_cur)
            return nvn_vk_range_fail("a mirrored buffer write");
        if (mirror && !nvn_mirror_sync(r, false))
            return nvn_vk_stop(r, "the host device failed to bring a memory pool up to date for %s: %s",
                               nvn_cmd_name(e->op), nvn_mirror_failure());
        RC()->ubo_in_update = true;
        bool begun = nvn_vk_begin_report(r, NULL);
        RC()->ubo_in_update = false;
        if (!begun)
            return RL_PENDING;
        /* the barrier before it orders every earlier command's reads and writes of the bytes; one owed by updates
         * just before it already does, unless they wrote the same bytes */
        static int share_on = -1;
        static int8_t share_ab = -1;
        bool share = nvn_flag_on("RELIFT_NVN_UBO_SHARE", &share_on, &share_ab);
        if (!share)
            ubo_pay();
        bool hit = !RC()->ubo_owed.owed || RC()->ubo_owed.n == sizeof RC()->ubo_owed.lo / sizeof RC()->ubo_owed.lo[0];
        for (uint32_t i = 0; i < RC()->ubo_owed.n && !hit; i++)
            hit = at < RC()->ubo_owed.hi[i] && RC()->ubo_owed.lo[i] < at + size;
        if (hit) {
            RC()->ubo_owed.owed = false;
            RC()->ubo_owed.n = 0;
            nvn_vk_barrier(g.cb);
        }
        VK(vkCmdUpdateBuffer)(g.cb, (VkBuffer)pool, off, size, data);
        if (mirror)
            nvn_mirror_written_by(e->x[1] + e->x[3], size, NVN_MW_UNIFORM);
        nvn_vk_mark_uniform_update(at, size, data);
        RC()->ubo_owed.lo[RC()->ubo_owed.n] = at;
        RC()->ubo_owed.hi[RC()->ubo_owed.n] = at + size;
        RC()->ubo_owed.n++;
        RC()->ubo_owed.owed = true;
        if (!share)
            ubo_pay();
        if (!rc_cur)
            g.uniform_pending = true;
        return RL_OK;
    }
    if (rc_cur)
        return nvn_vk_range_fail("a uniform update that writes guest memory on the CPU");
    if (!nvn_vk_reading_guest(at, size))
        return nvn_vk_stop(r, "the host device failed a submit");
    nvn_wwatch_note(at, size, "nvnCommandBufferUpdateUniformBuffer on the CPU");
    nvn_replay_write(NVN_RW_UNIFORM, nvn_guest(r->mem), at, data, size);
    nvn_indirect_write(at, size, NVN_IND_COPY);
    return RL_OK;
}

/** @brief The level and first layer a copy names: its view's, or 0, plus the region's z (the layer of an array). */
static int copy_side(replay *r, uint64_t view, const nvn_region *rg, uint32_t *level, uint32_t *layer)
{
    *level = 0;
    *layer = (uint32_t)rg->z;
    const uint8_t *vb = nvn_cmd_bytes(r->s, view);
    if (!vb)
        return RL_OK;
    nvn_view nv;
    int rc = nvn_view_read(r->c, r->mem, vb, &nv);
    if (rc != RL_OK)
        return rc;
    if (nv.has_levels)
        *level = (uint32_t)nv.base_level;
    if (nv.has_layers)
        *layer += (uint32_t)nv.min_layer;
    return RL_OK;
}

/** Check a view-relative slice range before turning it into either array layers or volume coordinates. */
static bool copy_inside(const vimg *v, uint32_t level, uint32_t first, const nvn_region *rg)
{
    if (rg->x < 0 || rg->y < 0 || rg->z < 0 || rg->width <= 0 || rg->height <= 0 || rg->depth <= 0 ||
        level >= NVN_TEX_MAX_LEVELS || first > UINT32_MAX - (uint32_t)rg->depth ||
        !nvn_vk_rt_inside(&v->d, level, first + (uint32_t)rg->depth - 1))
        return false;
    uint32_t w = v->d.width >> level, h = v->d.height >> level;
    uint32_t right = (uint32_t)rg->x + (uint32_t)rg->width, bottom = (uint32_t)rg->y + (uint32_t)rg->height;
    uint32_t bytes, bw, bh;
    return nvn_tex_format(v->d.format, &bytes, &bw, &bh) && right <= (w ? w : 1) && bottom <= (h ? h : 1) &&
           !(rg->x % bw) && !(rg->y % bh) && (!(right % bw) || right == (w ? w : 1)) &&
           (!(bottom % bh) || bottom == (h ? h : 1));
}

/** Decoding ASTC is not invertible. Keep the guest's blocks authoritative, including for partial writes,
 * and rebuild the sampled image from them. Never substitute stale blocks for a host-only GPU write. */
static bool copy_blocks(replay *r, vimg *v, uint32_t level, uint32_t first, const nvn_region *rg,
                        uint8_t *data, uint64_t slice, bool write)
{
    if (v->written || !nvn_vk_reading_guest(v->storage, v->d.size))
        return false;
    bool volume = v->d.target == NVN_TARGET_3D;
    nvn_region one = *rg;
    one.depth = 1;
    for (uint32_t i = 0; i < (uint32_t)rg->depth; i++) {
        one.z = volume ? (int32_t)(first + i) : 0;
        if (!nvn_tex_guest_copy(&v->d, r->mem, v->storage, level, volume ? 0 : first + i, &one, data + i * slice, write))
            return false;
    }
    if (!write)
        return true;
    nvn_mark_dirty(nvn_guest(r->mem), v->storage, v->d.size);
    v->hash_unknown = true;
    return upload(r, v, TX_CONTENT);
}

static int copy_depth_color_words(replay *r, vimg *src, vimg *dst, uint32_t sl, uint32_t slayer,
                                  uint32_t dl, uint32_t dlayer, const nvn_region *sr, const nvn_region *dr)
{
    uint64_t row_bytes = (uint64_t)sr->width * sizeof(uint32_t), offset;
    uint32_t rows = (uint32_t)((1024 * 1024) / row_bytes);
    if (!rows)
        rows = 1;
    if (rows > (uint32_t)sr->height)
        rows = (uint32_t)sr->height;
    if (!nvn_vk_reserve_upload(r, row_bytes * rows, 16, &offset) || !nvn_vk_begin(r))
        return nvn_vk_stop(r, "cannot reserve a transfer for a depth/color texture copy");
    nvn_vk_barrier(g.cb);
    for (uint32_t layer = 0; layer < (uint32_t)sr->depth; ++layer) {
        for (uint32_t y = 0; y < (uint32_t)sr->height; y += rows) {
            uint32_t count = (uint32_t)sr->height - y;
            if (count > rows)
                count = rows;
            VkBufferImageCopy pull = { .bufferOffset = offset,
                                       .imageSubresource = { src->aspect, sl, slayer + layer, 1 },
                                       .imageOffset = { sr->x, sr->y + (int32_t)y, 0 },
                                       .imageExtent = { (uint32_t)sr->width, count, 1 } };
            VkBufferImageCopy push = pull;
            push.imageSubresource = (VkImageSubresourceLayers){ dst->aspect, dl, dlayer + layer, 1 };
            push.imageOffset = (VkOffset3D){ dr->x, dr->y + (int32_t)y, 0 };
            VK(vkCmdCopyImageToBuffer)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, g.arena.buf, 1, &pull);
            nvn_vk_barrier(g.cb);
            VK(vkCmdCopyBufferToImage)(g.cb, g.arena.buf, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &push);
            nvn_vk_barrier(g.cb);
        }
    }
    written_rect(dst, dl, dlayer, (uint32_t)dr->depth,
                 (VkRect2D){ { dr->x, dr->y }, { (uint32_t)dr->width, (uint32_t)dr->height } });
    return RL_OK;
}

/**
 * @brief nvnCommandBufferCopyTextureToTexture(src, srcView, srcRegion, dst,
 * dstView, dstRegion, flags): a texel copy between same-sized regions of
 * size-compatible formats, otherwise a blit (nearest, or linear with the
 * linear filter flag), with the source turned around by the mirror flags
 * (nvn_copy_plan_of).
 */
static int copy_texture_to_texture(replay *r, const nvn_cmd *e)
{
    const nvn_region *sr = nvn_cmd_bytes(r->s, e->x[3]), *dr = nvn_cmd_bytes(r->s, e->x[6]);
    uint32_t flags = (uint32_t)e->x[7];
    if (!sr || !dr)
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture without a region");
    if (sr->depth <= 0 || dr->depth <= 0 || sr->width <= 0 || sr->height <= 0 || dr->width <= 0 || dr->height <= 0)
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture of %dx%dx%d to %dx%dx%d texels", sr->width,
                           sr->height, sr->depth, dr->width, dr->height, dr->depth);
    vimg *src = image_of(r, e->x[1]);
    if (!src)
        return NVN_PENDING();
    vimg *dst = image_of(r, e->x[4]);
    if (!dst)
        return NVN_PENDING();
    if (!nvn_vk_refresh(r, src))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture: the source texture's bytes could not be uploaded");
    uint32_t sl, slayer, dl, dlayer;
    int rc = copy_side(r, e->x[2], sr, &sl, &slayer);
    if (rc == RL_OK)
        rc = copy_side(r, e->x[5], dr, &dl, &dlayer);
    if (rc != RL_OK)
        return rc;
    bool sv = src->d.target == NVN_TARGET_3D, dv = dst->d.target == NVN_TARGET_3D;
    if (!copy_inside(src, sl, slayer, sr) || !copy_inside(dst, dl, dlayer, dr) ||
        (sr->depth != dr->depth && !(sv && dv)))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture: invalid subresource range");
    uint32_t sb, sw, sh, db, dw, dh;
    if (!nvn_tex_format(src->d.format, &sb, &sw, &sh) || !nvn_tex_format(dst->d.format, &db, &dw, &dh))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture of formats %u and %u", src->d.format,
                           dst->d.format);
    if (nvn_copy_reinterprets(src->d.format, dst->d.format) && !flags && src->d.samples <= 1 && dst->d.samples <= 1 &&
        !sv && !dv && !src->decoded && !dst->decoded && sr->width == dr->width && sr->height == dr->height &&
        sr->depth == dr->depth)
        return copy_depth_color_words(r, src, dst, sl, slayer, dl, dlayer, sr, dr);
    bool src_d32 = src->d.format == 52 && src->format == VK_FORMAT_D32_SFLOAT && src->aspect == VK_IMAGE_ASPECT_DEPTH_BIT;
    bool dst_d32 = dst->d.format == 52 && dst->format == VK_FORMAT_D32_SFLOAT && dst->aspect == VK_IMAGE_ASPECT_DEPTH_BIT;
    bool color_pair = (src_d32 && dst->aspect == VK_IMAGE_ASPECT_COLOR_BIT && !rgb_component_bytes(dst->d.format)) ||
                      (dst_d32 && src->aspect == VK_IMAGE_ASPECT_COLOR_BIT && !rgb_component_bytes(src->d.format));
    if (color_pair && sb == 4 && db == 4 && sw == 1 && sh == 1 && dw == 1 && dh == 1 && !flags && !sv && !dv &&
        !src->decoded && !dst->decoded && nvn_vk_sample_bits(&src->d) == VK_SAMPLE_COUNT_1_BIT &&
        nvn_vk_sample_bits(&dst->d) == VK_SAMPLE_COUNT_1_BIT && sr->width == dr->width && sr->height == dr->height)
        return copy_depth_color_words(r, src, dst, sl, slayer, dl, dlayer, sr, dr);
    nvn_copy_plan plan;
    const char *why = "";
    if (!nvn_copy_plan_of(sr, dr, flags, sb, sw, sh, db, dw, dh, src->aspect == dst->aspect,
                          src->aspect == VK_IMAGE_ASPECT_COLOR_BIT, &plan, &why))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture with flags 0x%x from format %u to format %u (%s)",
                           flags, src->d.format, dst->d.format, why);
    if ((src->d.samples > 1 || dst->d.samples > 1) &&
        (nvn_vk_sample_bits(&src->d) != nvn_vk_sample_bits(&dst->d) || !plan.texel_copy))
        return nvn_vk_stop(r,
                           "nvnCommandBufferCopyTextureToTexture from a texture of %u samples to one of %u, other "
                           "than a texel copy between equal sample counts",
                           src->d.samples, dst->d.samples);
    if (src->decoded || dst->decoded) {
        nvn_copy_pitch p;
        if (!src->decoded || !dst->decoded || !plan.texel_copy || !nvn_copy_pitch_of(src->d.format, sr, 0, 0, &p))
            return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture: incompatible compressed blocks");
        uint8_t *blocks = malloc(p.span);
        bool ok = blocks && nvn_vk_flush(r) && copy_blocks(r, src, sl, slayer, sr, blocks, p.image_bytes, false) &&
                  copy_blocks(r, dst, dl, dlayer, dr, blocks, p.image_bytes, true);
        free(blocks);
        return ok ? RL_OK : nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture: original blocks unavailable");
    }
    if (src->image == dst->image && sl == dl && slayer < dlayer + (uint64_t)dr->depth &&
        dlayer < slayer + (uint64_t)sr->depth && sr->x < (int64_t)dr->x + dr->width &&
        dr->x < (int64_t)sr->x + sr->width && sr->y < (int64_t)dr->y + dr->height &&
        dr->y < (int64_t)sr->y + sr->height)
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToTexture: overlapping regions within one image");
    if (!nvn_vk_begin_report(r, NULL))
        return RL_PENDING;
    nvn_vk_barrier(g.cb);
    bool flip = (flags & NVN_COPY_MIRROR_Z) && sw == 1 && sh == 1;
    if (!rc_cur && !dl && !dlayer)
        nvn_motion_ui_written(dst);
    /* Array layers never interpolate. A volume blit, in contrast, filters across the whole Z interval. */
    bool volume_blit = sv && dv && !plan.texel_copy;
    for (int32_t i = 0; i < (volume_blit ? 1 : dr->depth); i++) {
        uint32_t s = slayer + (uint32_t)(flip && !volume_blit ? sr->depth - 1 - i : i);
        uint32_t d = dlayer + (uint32_t)i;
        VkImageSubresourceLayers ss = { src->aspect, sl, sv ? 0 : s, 1 }, ds = { dst->aspect, dl, dv ? 0 : d, 1 };
        int32_t sz = sv ? (int32_t)s : 0, dz = dv ? (int32_t)d : 0;
        if (plan.texel_copy) {
            VkImageCopy ic = { ss, { sr->x, sr->y, sz }, ds, { dr->x, dr->y, dz },
                               { (uint32_t)sr->width, (uint32_t)sr->height, 1 } };
            VK(vkCmdCopyImage)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
        } else {
            int32_t end = sz + (volume_blit ? sr->depth : 1);
            VkImageBlit ib = { ss,
                               { { plan.src[0][0], plan.src[0][1], volume_blit && flip ? end : sz },
                                 { plan.src[1][0], plan.src[1][1], volume_blit && flip ? sz : end } },
                               ds,
                               { { plan.dst[0][0], plan.dst[0][1], dz },
                                 { plan.dst[1][0], plan.dst[1][1], dz + (volume_blit ? dr->depth : 1) } } };
            VK(vkCmdBlitImage)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &ib,
                               plan.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        }
    }
    nvn_vk_barrier(g.cb);
    written_rect(dst, dl, dlayer, (uint32_t)dr->depth,
                 (VkRect2D){ { dr->x, dr->y }, { (uint32_t)dr->width, (uint32_t)dr->height } });
    if (nvn_flash_on()) {
        nvn_trace_note("copy", "\"from\":\"0x%llx\",\"to\":\"0x%llx\",\"from_format\":%u,\"to_format\":%u,\"texel_copy\":%d",
                       (unsigned long long)src->storage, (unsigned long long)dst->storage, src->d.format, dst->d.format,
                       (int)plan.texel_copy);
        nvn_flash_wrote(dst, dl, dlayer);
        nvn_flash_thumbs(r, "copy");
    }
    return RL_OK;
}

static uint32_t integer_texel_bytes(VkFormat f);

/** @brief Whether f is an sRGB format. */
static bool srgb_format(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_SRGB: case VK_FORMAT_R8G8_SRGB: case VK_FORMAT_R8G8B8_SRGB: case VK_FORMAT_B8G8R8_SRGB:
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
        return true;
    default:
        return false;
    }
}

/**
 * @brief nvnCommandBufferDownsample(src, dst) and TiledDownsample, and their TextureView forms (src, srcView, dst,
 * dstView): the selected mip and layer of dst, over the smaller of the two sizes, gets the mean of src's Downsample taps
 * (nvn_msaa.c downsample_taps, read from the driver and Mesa's nvc0 2D blit). The tiled forms record the same blit
 * in the driver. The mean is a float sum of the taps times one over their count, which the host writes through
 * dst's format; how the 2D engine's bilinear filter rounds is not in NVIDIA's headers or Mesa, so only formats the
 * host filters and renders to are taken, between textures of one format, not integer or depth ones
 * (.work/s2-console-questions.md, question 34). For RGBA8 sRGB the same float shader reads linear samples
 * and writes through an sRGB attachment: the driver's 2D format table (sdk 0xeb4528 + 48*f + 28, read at
 * 0x6506a0 and 0x6507d0) gives 0xd6 (RGBA8_SRGB in Mesa g80_defs.xml.h) for 56, versus 0xd5 for 37.
 * Formats 39/40 both give 0xcf (BGRA8_UNORM), not integer arithmetic: don't infer a typed integer mean.
 *
 * SDK 22.2.8 sdk 0x650a34/44 builds both surfaces with 0x66b6f0, which offsets the address by base mip
 * and first layer (0x66ba0c, 0x66ba8c). One 2D blit follows at 0x650b40, not a loop over the view's layers.
 * The 2D formats come from the textures (0x650a98..a4), not a sampling swizzle or depth/stencil mode.
 */
static int downsample(replay *r, const nvn_cmd *e, bool views)
{
    nvn_view decoded[2] = { 0 };
    for (uint32_t i = 0; views && i < 2; i++) {
        const uint8_t *vb = nvn_cmd_bytes(r->s, e->x[2 + 2 * i]);
        if (!vb)
            continue;
        int rc = nvn_view_read(r->c, r->mem, vb, &decoded[i]);
        if (rc != RL_OK)
            return rc;
    }
    return nvn_vk_downsample(r, e, decoded);
}

int nvn_vk_downsample(replay *r, const nvn_cmd *e, const nvn_view views[2])
{
    const char *name = nvn_cmd_name(e->op);
    vimg *src = image_of(r, e->x[1]);
    if (!src)
        return NVN_PENDING();
    bool viewed = e->op == NVN_CMD_DOWNSAMPLE_TEXTURE_VIEW || e->op == NVN_CMD_TILED_DOWNSAMPLE_TEXTURE_VIEW;
    vimg *dst = image_of(r, viewed ? e->x[3] : e->x[2]);
    if (!dst)
        return NVN_PENDING();
    uint32_t taps, n;
    if (!nvn_msaa_downsample_taps(src->d.samples, &taps, &n) || dst->d.samples > 1)
        return nvn_vk_stop(r, "%s from a texture of %u samples to one of %u", name, src->d.samples, dst->d.samples);
    uint32_t levels[2], layers[2];
    for (uint32_t i = 0; i < 2; i++) {
        const nvn_view *v = &views[i];
        const nvn_tex_desc *d = i ? &dst->d : &src->d;
        levels[i] = v->has_levels ? (uint32_t)v->base_level : 0;
        layers[i] = v->has_layers ? (uint32_t)v->min_layer : 0;
        bool single;
        if (!nvn_vk_rt_inside(d, levels[i], layers[i]) || (v->has_layers && v->num_layers < 0) ||
            (v->has_levels && v->num_levels < 0) || (v->has_format && v->format != d->format) ||
            (v->has_target && !nvn_vk_rt_view_target(d->target, v->target, &single)))
            return nvn_vk_stop(r, "%s: unsupported %s view at mip %u layer %u (format %u, target %u)", name,
                               i ? "destination" : "source", levels[i], layers[i], v->format, v->target);
    }
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, src->format, &fp);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (src->d.format != dst->d.format || src->format != dst->format || src->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        src->decoded || dst->decoded || (fp.optimalTilingFeatures & need) != need ||
        (srgb_format(src->format) && src->d.format != 56) || integer_texel_bytes(src->format))
        return nvn_vk_stop(r, "%s from format %u to format %u: unsupported 2D filter format pair",
                           name, src->d.format, dst->d.format);
    if (!nvn_vk_refresh(r, src))
        return nvn_vk_stop(r, "%s: the source texture's bytes could not be uploaded", name);
    uint32_t level = levels[1], w = dst->d.width >> level, h = dst->d.height >> level;
    w = !w ? 1 : w < src->d.width ? w : src->d.width;
    h = !h ? 1 : h < src->d.height ? h : src->d.height;
    if (!nvn_vk_refresh(r, dst))
        return nvn_vk_stop(r, "%s: the destination texture's remaining texels could not be preserved", name);
    VkImageView target = sub_view(dst, level, layers[1], 1, dst->format);
    if (!target)
        return nvn_vk_stop(r, "%s: no view of the destination's mip %u layer %u", name, level, layers[1]);
    const char *why = "";
    if (!nvn_msaa_resolve(r, src, layers[0], target, dst->format, w, h, &why))
        return nvn_vk_stop(r, "%s from a texture of %u samples: %s", name, src->d.samples, why);
    written_rect(dst, level, layers[1], 1, (VkRect2D){ { 0, 0 }, { w, h } });
    if (!rc_cur && !level && !layers[1])
        nvn_motion_ui_written(dst);
    return RL_OK;
}

#define COPY_MIRRORS (NVN_COPY_MIRROR_X | NVN_COPY_MIRROR_Y | NVN_COPY_MIRROR_Z)

/** Mirror only the texels in a staging copy. The reflection is its own inverse, so swap each pair once.
 * The driver ignores mirrors for block-compressed data, as in nvn_copy_plan_of. */
static void mirror_texels(uint8_t *data, const nvn_region *rg, uint32_t flags, uint32_t bytes,
                          uint64_t row, uint64_t slice)
{
    uint32_t w = (uint32_t)rg->width, h = (uint32_t)rg->height, d = (uint32_t)rg->depth;
    for (uint32_t z = 0; z < d; z++)
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *a = data + z * slice + y * row;
            uint8_t *b = data + ((flags & NVN_COPY_MIRROR_Z) ? d - z - 1 : z) * slice +
                         ((flags & NVN_COPY_MIRROR_Y) ? h - y - 1 : y) * row;
            if (a > b)
                continue;
            for (uint32_t x = 0; x < w; x++) {
                uint8_t *p = a + x * bytes, *q = b + ((flags & NVN_COPY_MIRROR_X) ? w - x - 1 : x) * bytes;
                if (p >= q)
                    break;
                uint8_t tmp[16];
                memcpy(tmp, p, bytes);
                memcpy(p, q, bytes);
                memcpy(q, tmp, bytes);
            }
        }
}

/** Vulkan buffer transfers name just one aspect. Put the stencil bytes after tightly packed depth words. */
static void copy_ds_regions(VkBufferImageCopy regions[2], uint64_t count)
{
    regions[0].bufferRowLength = regions[0].bufferImageHeight = 0;
    regions[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    regions[1] = regions[0];
    regions[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    regions[1].bufferOffset += 4 * count;
}

/** D24S8 is the Z24S8 word of nvn_z24s8_split, on either host format. D32FS8 has a second word with stencil in its
 * low byte. */
static void copy_ds_texels(const vimg *v, uint8_t *planes, uint8_t *packed, uint64_t count, bool upload_data)
{
    uint8_t *stencil = planes + count * 4;
    if (v->d.format == 53) {
        bool float_depth = v->format == VK_FORMAT_D32_SFLOAT_S8_UINT;
        if (upload_data)
            nvn_z24s8_split(packed, count, float_depth, planes, stencil);
        else
            nvn_z24s8_join(planes, stencil, count, float_depth, packed);
        return;
    }
    for (uint64_t i = 0; i < count; i++, packed += 8) {
        uint8_t *depth = planes + i * 4;
        if (upload_data) {
            stencil[i] = packed[4];
            memcpy(depth, packed, 4);
        } else {
            memcpy(packed, depth, 4);
            memset(packed + 5, 0, 3);
            packed[4] = stencil[i];
        }
    }
}

/**
 * @brief nvnCommandBufferCopyBufferToTexture(buffer, dst, dstView,
 * dstRegion, flags): the region's texels from the buffer, laid out with the
 * copy strides the command buffer had when it was recorded.
 */
static int copy_buffer_to_texture(replay *r, const nvn_cmd *e)
{
    const nvn_region *rg = nvn_cmd_bytes(r->s, e->x[4]);
    uint32_t flags = (uint32_t)e->x[5];
    if (!rg)
        return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture without a region");
    if (flags & ~(NVN_COPY_LINEAR_FILTER | COPY_MIRRORS))
        return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture with flags 0x%x", flags);
    vimg *dst = image_of(r, e->x[2]);
    if (!dst)
        return NVN_PENDING();
    if (dst->d.samples > 1)
        return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture into a texture of %u samples", dst->d.samples);
    if (dst->aspect != nvn_vk_guest_aspect(dst))
        return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: format %u has combined fallback backing", dst->d.format);
    nvn_copy_pitch p;
    if (!nvn_copy_pitch_of(dst->d.format, rg, (uint32_t)e->x[NVN_COPY_ROW_STRIDE_ARG],
                           (uint32_t)e->x[NVN_COPY_IMAGE_STRIDE_ARG], &p))
        return nvn_vk_stop(r,
                           "nvnCommandBufferCopyBufferToTexture of %dx%dx%d texels of format %u with row stride %u "
                           "and image stride %u",
                           rg->width, rg->height, rg->depth, dst->d.format, (uint32_t)e->x[NVN_COPY_ROW_STRIDE_ARG],
                           (uint32_t)e->x[NVN_COPY_IMAGE_STRIDE_ARG]);
    uint32_t level, layer;
    int rc = copy_side(r, e->x[3], rg, &level, &layer);
    if (rc != RL_OK)
        return rc;
    uint32_t bpb, bw, bh;
    if (!copy_inside(dst, level, layer, rg) || !nvn_tex_format(dst->d.format, &bpb, &bw, &bh))
        return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: invalid subresource range");
    bool is3d = dst->d.target == NVN_TARGET_3D;
    uint32_t component = rgb_component_bytes(dst->d.format);
    bool ds = dst->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    uint64_t at = nvn_gpu_guest(e->x[1]), off;
    if (!nvn_vk_flush(r) || !nvn_vk_reading_guest(at, p.span))
        return nvn_vk_stop(r, "the host device failed a submit");
    const uint8_t *from = nvn_rd("buffer to texture copy source", r->mem, at, p.span);
    if (dst->decoded) {
        uint64_t row = (uint64_t)((rg->width + bw - 1) / bw) * bpb, rows = (rg->height + bh - 1) / bh;
        uint8_t *blocks = malloc(row * rows * rg->depth);
        if (!blocks)
            return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: no memory for compressed blocks");
        for (int32_t z = 0; z < rg->depth; z++)
            for (uint64_t y = 0; y < rows; y++)
                memcpy(blocks + (z * rows + y) * row, from + z * p.image_bytes + y * p.row_bytes, row);
        bool ok = copy_blocks(r, dst, level, layer, rg, blocks, row * rows, true);
        free(blocks);
        return ok ? RL_OK : nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: compressed upload failed");
    }
    uint64_t count = (uint64_t)rg->width * rg->height * rg->depth;
    if (ds) {
        uint8_t *scratch = malloc(count * (bpb + 5));
        if (!scratch)
            return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: no depth/stencil staging memory");
        uint64_t row = (uint64_t)rg->width * bpb, slice = row * rg->height;
        for (int32_t z = 0; z < rg->depth; z++)
            for (int32_t y = 0; y < rg->height; y++)
                memcpy(scratch + z * slice + y * row, from + z * p.image_bytes + y * p.row_bytes, row);
        if (flags & COPY_MIRRORS)
            mirror_texels(scratch, rg, flags, bpb, row, slice);
        uint8_t *planes = scratch + count * bpb;
        copy_ds_texels(dst, planes, scratch, count, true);
        bool ok = nvn_vk_upload_bytes(r, planes, count * 5, 0, 16, &off);
        free(scratch);
        if (!ok)
            return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: no room for depth/stencil planes");
    } else if (component) {
        uint64_t host_bytes = count * (bpb + component);
        uint8_t *scratch = malloc(host_bytes);
        if (!scratch)
            return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: no RGB staging memory");
        uint64_t row = (uint64_t)rg->width * bpb, slice = row * rg->height;
        for (int32_t z = 0; z < rg->depth; z++)
            for (int32_t y = 0; y < rg->height; y++)
                memcpy(scratch + z * slice + y * row, from + z * p.image_bytes + y * p.row_bytes, row);
        if (flags & COPY_MIRRORS)
            mirror_texels(scratch, rg, flags, bpb, row, slice);
        rgb_expand(scratch, count, component, rgb_alpha_one(dst->d.format));
        bool ok = nvn_vk_upload_bytes(r, scratch, host_bytes, 0, 16, &off);
        free(scratch);
        if (!ok)
            return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture: no room for widened RGB texels");
    } else {
        if (!nvn_vk_upload_bytes(r, from, p.span, 0, 16, &off))
            return nvn_vk_stop(r, "nvnCommandBufferCopyBufferToTexture of %llu bytes, more than the upload arena holds",
                               (unsigned long long)p.span);
        if ((flags & COPY_MIRRORS) && bw == 1 && bh == 1) {
            if (rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
                return nvn_vk_stop(r, "upload arena unavailable");
            mirror_texels(g.arena.map + off, rg, flags, bpb, p.row_bytes, p.image_bytes);
            rl_vkdev_read_end();
        }
    }
    if (!nvn_vk_begin_report(r, NULL))
        return RL_PENDING;
    nvn_vk_barrier(g.cb);
    if (!rc_cur && !level && (is3d ? !rg->z : !layer))
        nvn_motion_ui_written(dst);
    VkBufferImageCopy bic[2] = { {
        .bufferOffset = off,
        .bufferRowLength = component ? 0 : p.row_texels,
        .bufferImageHeight = component ? 0 : p.image_rows,
        .imageSubresource = { dst->aspect, level, is3d ? 0 : layer, is3d ? 1u : (uint32_t)rg->depth },
        .imageOffset = { rg->x, rg->y, is3d ? (int32_t)layer : 0 },
        .imageExtent = { (uint32_t)rg->width, (uint32_t)rg->height, is3d ? (uint32_t)rg->depth : 1u },
    } };
    if (ds)
        copy_ds_regions(bic, count);
    VK(vkCmdCopyBufferToImage)(g.cb, nvn_vk_arena_buf(), dst->image, VK_IMAGE_LAYOUT_GENERAL, ds ? 2 : 1, bic);
    nvn_vk_barrier(g.cb);
    written_rect(dst, level, layer, (uint32_t)rg->depth,
                 (VkRect2D){ { rg->x, rg->y }, { (uint32_t)rg->width, (uint32_t)rg->height } });
    if (nvn_flash_on()) {
        nvn_trace_note("copy_buffer", "\"buffer\":\"0x%llx\",\"to\":\"0x%llx\",\"format\":%u,\"bytes\":%llu",
                       (unsigned long long)e->x[1], (unsigned long long)dst->storage, dst->d.format,
                       (unsigned long long)p.span);
        nvn_flash_wrote(dst, level, layer);
        nvn_flash_thumbs(r, "copy_buffer");
    }
    return RL_OK;
}

/**
 * @brief nvnCommandBufferCopyTextureToBuffer(src, srcView, srcRegion, buffer, flags): the region's texels (blocks of
 * a compressed format) written to the buffer in the copy strides the command buffer had when it was recorded, rows
 * of blocks row_bytes apart and layers or slices image_bytes apart; the bytes between rows and layers are left as
 * they are. A directly representable copy into an imported pool runs on the GPU in command order. Otherwise
 * stage the rows, reassemble the separate depth/stencil aspects or read the original compressed blocks, and
 * apply any mirrors before scattering into the guest strides. Linear filtering has no effect without scaling.
 */
static int copy_texture_to_buffer(replay *r, const nvn_cmd *e)
{
    const nvn_region *rg = nvn_cmd_bytes(r->s, e->x[3]);
    uint32_t flags = (uint32_t)e->x[5];
    if (!rg)
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToBuffer without a region");
    if (flags & ~(NVN_COPY_LINEAR_FILTER | COPY_MIRRORS))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToBuffer with flags 0x%x", flags);
    vimg *src = image_of(r, e->x[1]);
    if (!src)
        return NVN_PENDING();
    if (src->aspect != nvn_vk_guest_aspect(src))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToBuffer: format %u has combined fallback backing", src->d.format);
    VkImageAspectFlags a;
    bool ds = src->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    if (!src->decoded && (src->format != nvn_vk_format(src->d.format, &a) || src->aspect != a))
        return nvn_vk_stop(r,
                           "nvnCommandBufferCopyTextureToBuffer of format %u, kept on the host device in VkFormat %d "
                           "with aspects 0x%x, whose texels are not its guest bytes",
                           src->d.format, (int)src->format, (unsigned)src->aspect);
    nvn_copy_pitch p;
    uint32_t bpb, bw, bh;
    if (!nvn_tex_format(src->d.format, &bpb, &bw, &bh) ||
        !nvn_copy_pitch_of(src->d.format, rg, (uint32_t)e->x[NVN_COPY_ROW_STRIDE_ARG],
                           (uint32_t)e->x[NVN_COPY_IMAGE_STRIDE_ARG], &p))
        return nvn_vk_stop(r,
                           "nvnCommandBufferCopyTextureToBuffer of %dx%dx%d texels of format %u with row stride %u "
                           "and image stride %u",
                           rg->width, rg->height, rg->depth, src->d.format, (uint32_t)e->x[NVN_COPY_ROW_STRIDE_ARG],
                           (uint32_t)e->x[NVN_COPY_IMAGE_STRIDE_ARG]);
    if (!nvn_vk_refresh(r, src))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToBuffer: the source texture's bytes could not be uploaded");
    uint32_t level, layer;
    int rc = copy_side(r, e->x[2], rg, &level, &layer);
    if (rc != RL_OK)
        return rc;
    if (!copy_inside(src, level, layer, rg) || src->d.samples > 1)
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToBuffer: invalid subresource range or sample count");
    bool is3d = src->d.target == NVN_TARGET_3D;
    bool mirror = (flags & COPY_MIRRORS) && bw == 1 && bh == 1;
    uint32_t component = rgb_component_bytes(src->d.format);
    uint32_t layers = (uint32_t)rg->depth;
    VkBufferImageCopy bic = {
        .imageSubresource = { src->aspect, level, is3d ? 0 : layer, is3d ? 1u : layers },
        .imageOffset = { rg->x, rg->y, is3d ? (int32_t)layer : 0 },
        .imageExtent = { (uint32_t)rg->width, (uint32_t)rg->height, is3d ? layers : 1u },
    };
    uint64_t row = (uint64_t)((rg->width + bw - 1) / bw) * bpb, rows = (uint64_t)(rg->height + bh - 1) / bh;
    uint64_t gpu = e->x[4], at = nvn_gpu_guest(gpu), off;
    void *pool;
    uint32_t align = src->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? bpb : 4;
    if (!src->decoded && !ds && !mirror && !component && nvn_guest_buffer(at, p.span, &pool, &off) && off % align == 0) {
        /* A mirror takes the CPU's writes, and a new one its first upload, before the device writes it, as before a
         * draw: else a pool made since the last sync took the copy over device bytes never uploaded, its pages dirty
         * with no shadow, and the readback kept the guest's bytes whole, dropping the copy. */
        if (nvn_mirror_buffer(pool) && !nvn_mirror_sync(r, false))
            return nvn_vk_stop(r, "the host device failed to bring a memory pool up to date for "
                                  "nvnCommandBufferCopyTextureToBuffer: %s",
                               nvn_mirror_failure());
        bic.bufferOffset = off;
        bic.bufferRowLength = p.row_texels;
        bic.bufferImageHeight = p.image_rows;
        if (!nvn_vk_begin_report(r, NULL))
            return RL_PENDING;
        nvn_vk_barrier(g.cb);
        VK(vkCmdCopyImageToBuffer)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, (VkBuffer)pool, 1, &bic);
        nvn_vk_barrier(g.cb);
        /* Only texel blocks are written. Collapse contiguous rows/layers, never pitch gaps. */
        uint64_t run = p.row_bytes == row ? rows * row : row;
        if (run == p.image_bytes)
            run *= layers;
        for (uint64_t z = 0; z < layers; z += run == p.span ? layers : 1)
            for (uint64_t y = 0; y < rows; y += run == row ? 1 : rows) {
                uint64_t delta = z * p.image_bytes + y * p.row_bytes;
                nvn_mirror_written_by(gpu + delta, run, NVN_MW_COPY);
                nvn_notify_write(at + delta, run, NVN_WRITE_DEVICE, NULL);
                nvn_watch_touch(at + delta, run);
            }
        return RL_OK;
    }
    staging s;
    uint64_t bytes = row * rows * layers, count = bytes / bpb;
    uint64_t staging_bytes = bytes + count * (ds ? 5 : component);
    if (!nvn_vk_readback_new(&s, staging_bytes))
        return nvn_vk_stop(r, "nvnCommandBufferCopyTextureToBuffer of %llu bytes: no readback buffer",
                           (unsigned long long)(row * rows * layers));
    bool ok;
    uint8_t *copy = NULL;
    if (src->decoded) {
        copy = malloc(bytes);
        ok = copy && nvn_vk_flush(r) && copy_blocks(r, src, level, layer, rg, copy, row * rows, false);
    } else {
        if (!nvn_vk_begin_report(r, NULL)) {
            nvn_vk_staging_free(&s);
            return RL_PENDING;
        }
        nvn_vk_barrier(g.cb);
        VkBufferImageCopy regions[2] = { bic };
        if (ds) {
            regions[0].bufferOffset = bytes;
            copy_ds_regions(regions, count);
        }
        VK(vkCmdCopyImageToBuffer)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, ds ? 2 : 1, regions);
        nvn_vk_barrier(g.cb);
        copy = nvn_vk_flush(r) ? nvn_vk_snapshot(s.map, staging_bytes) : NULL;
        ok = copy != NULL;
        if (ok && ds)
            copy_ds_texels(src, copy + bytes, copy, count, false);
        else if (ok && component)
            rgb_contract(copy, count, component);
    }
    ok = ok && nvn_vk_reading_guest(at, p.span);
    if (ok && mirror)
        mirror_texels(copy, rg, flags, bpb, row, row * rows);
    nvn_rw_seg *segs = ok && nvn_replay_writes_on() ? malloc(sizeof *segs * rows * layers) : NULL;
    for (uint64_t z = 0; ok && z < layers; z++)
        for (uint64_t y = 0; y < rows; y++) {
            uint64_t to = at + z * p.image_bytes + y * p.row_bytes;
            const uint8_t *from = copy + (z * rows + y) * row;
            nvn_wwatch_note(to, row, "nvnCommandBufferCopyTextureToBuffer by readback");
            if (segs)
                segs[z * rows + y] = (nvn_rw_seg){ to, row, from };
            else
                nvn_replay_write(NVN_RW_READBACK, nvn_guest(r->mem), to, from, row);
        }
    /* The rows as one write (nvn_track_write takes rows out of address order a row at a time). */
    if (segs)
        nvn_replay_writev_at(NVN_RW_READBACK, nvn_capture_replay_take(), nvn_guest(r->mem), segs, (uint32_t)(rows * layers));
    free(segs);
    free(copy);
    nvn_vk_staging_free(&s);
    return ok ? RL_OK : nvn_vk_stop(r, "the host device failed a submit");
}

/** @brief Clear color layers or depth slices through single-layer attachment views at the selected mip. */
static int clear_slices(replay *r, rt t, uint32_t layers, VkRect2D rect, const uint8_t val[16], uint32_t mask,
                        const char *what)
{
    const nvn_tex_desc *d = &t.v->d;
    if (!layers || !nvn_vk_rt_inside(d, t.level, t.layer) || layers - 1 > UINT32_MAX - t.layer ||
        !nvn_vk_rt_inside(d, t.level, t.layer + layers - 1))
        return nvn_vk_stop(r, "%s outside the texture's slices", what);
    uint32_t w = d->width >> t.level, h = d->height >> t.level;
    if (!rect_holds((VkRect2D){ { 0, 0 }, { w ? w : 1, h ? h : 1 } }, rect))
        return nvn_vk_stop(r, "%s outside the texture's mip", what);
    t.layers = 1;
    for (uint32_t i = 0; i < layers; i++, t.layer++) {
        if (!t.view || i)
            rt_view_again(&t);
        if (!t.view)
            return nvn_vk_stop(r, "no host view of the texture %s clears", what);
        int rc = clear_one(r, t, rect, val, mask, 0, what);
        if (rc != RL_OK)
            return rc;
    }
    return RL_OK;
}

/** @brief ClearTexture, Texturei and Textureui: region coordinates are relative to the texture view. */
static int clear_texture(replay *r, const nvn_cmd *e)
{
    bool run;
    int rc = clear_enabled(r, &run);
    if (rc != RL_OK || !run)
        return rc;
    const nvn_region *rg = nvn_cmd_bytes(r->s, e->x[3]);
    const uint8_t *val = nvn_cmd_bytes(r->s, e->x[4]);
    uint32_t mask = (uint32_t)e->x[5];
    const char *what = nvn_cmd_name(e->op);
    if (!rg || !val)
        return nvn_vk_stop(r, "%s without a region or a color", what);
    if (!mask)
        return RL_OK;
    if (mask > 0xf)
        return nvn_vk_stop(r, "%s with channel mask 0x%x", what, mask);
    rt t;
    rc = target_of(r, e->x[1], nvn_cmd_bytes(r->s, e->x[2]), &t);
    if (rc != RL_OK)
        return rc;
    if (!t.v || t.v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return nvn_vk_stop(r, "%s without a color texture", what);
    uint32_t layers = rg->depth > 1 ? (uint32_t)rg->depth : 1;
    if (rg->z < 0 || (uint32_t)rg->z >= t.layers || layers > t.layers - (uint32_t)rg->z ||
        rg->x < 0 || rg->y < 0 || rg->width < 0 || rg->height < 0 || rg->depth < 0)
        return nvn_vk_stop(r, "%s outside the texture view", what);
    if (rg->z) {
        t.layer += (uint32_t)rg->z;
        t.view = NULL;
    }
    VkRect2D rect = { { rg->x, rg->y }, { (uint32_t)rg->width, (uint32_t)rg->height } };
    return clear_slices(r, t, layers, rect, val, mask, what);
}

int nvn_vk_clear_image(replay *r, vimg *v, uint32_t level, uint32_t layer, uint32_t layers, VkRect2D clear,
                       const uint8_t val[16], const char *what)
{
    defer_sync(v);
    rt t = { .v = v, .level = level, .layer = layer, .format = v->format };
    return clear_slices(r, t, layers, clear, val, 0xf, what);
}

/**
 * @brief Runs one recorded command on the host device. ZCull is the GPU's
 * coarse depth-culling memory and ZF32 compression its lossless storage of
 * 32-bit float depth: both only speed up depth tests and leave every depth
 * value and test result as it is. The driver's SetZCullZF32CompressionEnable
 * writes one command word (method 0x23, one flag bit) and Save/RestoreZCullData
 * copy the culling memory to and from the game's buffer, an opaque blob the
 * game only hands back to the restore. The host device has neither, so these
 * three do nothing. The overlap mode, the two workload priorities and the resource occupancy are scheduling hints
 * for the GPU (how compute overlaps graphics, which queue work runs first, how much of the GPU a launch may take):
 * they change no result, only timing, and the host device schedules its own work, so they do nothing as well.
 */
static int run_cmd(replay *r, const nvn_cmd *e);

static bool sync_each_command(void)
{
    static int sync_each = -1;
    if (sync_each < 0)
        sync_each = getenv("RELIFT_NVN_SYNC") != NULL;
    return sync_each;
}

/** @brief Set by run_one when the command reached no host handler. */
static _Thread_local bool unhandled;

/** @brief The game's barriers by their bits and what was open (RELIFT_NVN_KIND_STATS). */
static struct {
    uint32_t bits[16];
    uint64_t n[16], pass[16], cs[16];
} gbar;

static void game_barrier_note(uint32_t bits, bool pass, bool cs)
{
    uint32_t k = 0;
    while (k < 16 && gbar.n[k] && gbar.bits[k] != bits)
        k++;
    if (k == 16)
        return;
    gbar.bits[k] = bits;
    gbar.n[k]++;
    gbar.pass[k] += pass;
    gbar.cs[k] += cs;
}

/* A closed dispatch surface. The worker never enters the serial-only switch,
 * even for malformed commands or after a change to the pre-pass allow-list. */
static int range_operation(replay *r, const nvn_cmd *e)
{
    switch (e->op) {
    case NVN_CMD_SET_SCISSOR:
        r->st->scissor = (VkRect2D){ { (int32_t)e->x[1], (int32_t)e->x[2] }, { (uint32_t)e->x[3], (uint32_t)e->x[4] } };
        r->st->scissor_set = true;
        return RL_OK;
    case NVN_CMD_CLEAR_COLOR:
        return e->x[3] == 0xf ? clear_color(r, e) : NVN_PENDING();
    case NVN_CMD_CLEAR_BUFFER:
        return clear_buffer(r, e);
    default:
        return nvn_draw_range_cmd(r, e);
    }
}

static int spec_command(replay *r, const nvn_cmd *e)
{
    nvn_texset_select_pools(r->st->texture_pool, r->st->sampler_pool);
    if (rc_cur->failed)
        return RL_PENDING;
    nvn_stat_add(&ab.cmds, 1);
    nvn_span_cmd(e->op);
    if (nvn_vk_count_on)
        nvn_stat_add(&nvn_vk_count_cmds, 1);
    nvn_stats_begin();
    uint32_t saved = cur_op;
    cur_op = e->op;
    int rc = range_operation(r, e);
    cur_op = saved;
    nvn_stats_end(e->op, rc, rc == NVN_UNHANDLED);
    return rc;
}

static int run_one(replay *r, const nvn_cmd *e)
{
    /* The scheduler can resume another queue between any two commands. */
    if (e->op == NVN_CMD_SET_TEXTURE_POOL)
        r->st->texture_pool = e->x[1];
    if (e->op == NVN_CMD_SET_SAMPLER_POOL)
        r->st->sampler_pool = e->x[1];
    nvn_texset_select_pools(r->st->texture_pool, r->st->sampler_pool);
    if (e->op == NVN_CMD_SET_TEXTURE_POOL || e->op == NVN_CMD_SET_SAMPLER_POOL)
        return RL_OK;
    if (nvn_gpuprof_on() && e->op < NVN_CMD_COUNT) {
        /* Whether the op's name marks a GPU profile label, worked out once per op (1 no, 2 yes). */
        static uint8_t labelled[NVN_CMD_COUNT];
        const char *nm = nvn_cmd_name(e->op);
        if (!labelled[e->op])
            labelled[e->op] = nm && (strstr(nm, "Copy") || strstr(nm, "Clear") || strstr(nm, "Blit") ||
                                     strstr(nm, "Resolve") || strstr(nm, "Downsample"))
                                  ? 2
                                  : 1;
        if (labelled[e->op] == 2)
            nvn_gpuprof_note(strncmp(nm, "nvnCommandBuffer", 16) ? nm : nm + 16);
    }
    switch (e->op) {
    case NVN_CMD_WAIT_EVENT:
    case NVN_CMD_SIGNAL_EVENT:
        return nvn_vk_stop(r, "%s on 0x%llx, which is not an event the layer made", nvn_cmd_name(e->op),
                           (unsigned long long)e->x[1]);
    case NVN_CMD_CLEAR_COLOR:
    case NVN_CMD_CLEAR_COLORI:
    case NVN_CMD_CLEAR_COLORUI:
        return clear_color(r, e);
    case NVN_CMD_CLEAR_TEXTURE:
    case NVN_CMD_CLEAR_TEXTUREI:
    case NVN_CMD_CLEAR_TEXTUREUI:
        return clear_texture(r, e);
    case NVN_CMD_CLEAR_DEPTH_STENCIL:
        return clear_depth_stencil(r, e);
    case NVN_CMD_SET_RENDER_TARGETS:
        return set_render_targets(r, e);
    case NVN_CMD_SET_SCISSOR:
        return range_operation(r, e);
    case NVN_CMD_UPDATE_UNIFORM_BUFFER:
        return update_uniform_buffer(r, e);
    case NVN_CMD_COPY_BUFFER_TO_BUFFER:
        return copy_buffer_to_buffer(r, e);
    case NVN_CMD_CLEAR_BUFFER:
        return clear_buffer(r, e);
    case NVN_CMD_COPY_TEXTURE_TO_TEXTURE:
        return copy_texture_to_texture(r, e);
    case NVN_CMD_DOWNSAMPLE:
    case NVN_CMD_TILED_DOWNSAMPLE:
        return downsample(r, e, false);
    case NVN_CMD_DOWNSAMPLE_TEXTURE_VIEW:
    case NVN_CMD_TILED_DOWNSAMPLE_TEXTURE_VIEW:
        return downsample(r, e, true);
    case NVN_CMD_COPY_BUFFER_TO_TEXTURE:
        return copy_buffer_to_texture(r, e);
    case NVN_CMD_COPY_TEXTURE_TO_BUFFER:
        return copy_texture_to_buffer(r, e);
    case NVN_CMD_EVALUATE_DLSS: {
        if (g_recording && !RC()->open_pass.open)
            nvn_gpuprof_mark_kinds();
        int rc = nvn_dlss_run(r, e);
        if (rc == RL_OK && g_recording && !RC()->open_pass.open)
            nvn_gpuprof_mark("upscaler (DLSS evaluation)");
        return rc;
    }
    case NVN_CMD_DEBUG:
        if (nvn_label_on() && nvn_vk_begin(r))
            nvn_label_event(r, g.cb, e);
        return RL_OK;
    case NVN_CMD_CUDA_LAUNCH: {
        if (g_recording && !RC()->open_pass.open)
            nvn_gpuprof_mark_kinds();
        int rc = nvn_dlss_launch(r, e);
        if (rc == RL_OK && g_recording && !RC()->open_pass.open)
            nvn_gpuprof_mark("console DLSS (CUDA kernels)");
        return rc;
    }
    case NVN_CMD_BARRIER:
        if (kind_on())
            game_barrier_note((uint32_t)e->x[1], RC()->open_pass.open, RC()->open_cs.open);
        nvn_vk_game_barrier_bits(r, (uint32_t)e->x[1]);
        return RL_OK;
    case NVN_CMD_SET_SHADER_SCRATCH_MEMORY:
        /* The pool range backs per-thread spills, not a shader-visible binding. Both guest GPUs lower LDL/STL
         * to a per-invocation SPIR-V Private array (gpus/nv/src/translate/mem/scratch.rs). Vulkan provides that
         * storage and any spills its own compiler needs. Replay neither touches the guest range nor retains the
         * pool; the async span walk already counts the pool object in the queued command's arguments. */
        return RL_OK;
    case NVN_CMD_FENCE_SYNC:
        if (r->nsyncs == sizeof r->syncs / sizeof r->syncs[0])
            return nvn_vk_stop(r, "more than %u fence syncs in one command set", r->nsyncs);
        r->syncs[r->nsyncs++] = e->x[1];
        return RL_OK;
    case NVN_CMD_RESOLVE_DEPTH_BUFFER:
        nvn_vk_game_barrier(r);
        return RL_OK;
    case NVN_CMD_SET_ZCULL_ZF32_COMPRESSION_ENABLE:
        /* Lossless D32 storage hint: Vulkan owns the encoding. No change to depth or samples passed. */
        return RL_OK;
    case NVN_CMD_SET_COLOR_REDUCTION_ENABLE:
    case NVN_CMD_SET_COLOR_REDUCTION_THRESHOLDS:
        /* The driver sets REDUCE_COLOR_THRESHOLDS_ENABLE and two coverage-dependent
         * thresholds per format, not a conversion of each output color. Treat reduction
         * as optional: retaining every sample has zero error for any threshold. No
         * evidence of a required lossy result; keep destination and alias reads exact. */
        return RL_OK;
    case NVN_CMD_SET_COMPUTE_WORKLOAD_PRIORITY:
    case NVN_CMD_SET_GRAPHICS_WORKLOAD_PRIORITY:
    case NVN_CMD_SET_RESOURCE_OCCUPANCY:
        /* Scheduling hints, not dependencies. Draws and dispatches share a Vulkan queue; its driver chooses
         * priority and occupancy. Preserve the open pass and dispatch hazards: only barriers and actual accesses
         * order the work, not a change in the requested share of GPU resources. */
        return RL_OK;
    case NVN_CMD_SAVE_ZCULL_DATA:
    case NVN_CMD_RESTORE_ZCULL_DATA:
        return zcull_transfer(r, e);
    case NVN_CMD_WAIT_SYNC:
    case NVN_CMD_SET_TEXTURE_POOL:
    case NVN_CMD_SET_SAMPLER_POOL:
        return nvn_stats_mark(NVN_STATS_IGNORED);
    case NVN_CMD_SET_TILED_CACHE_TILE_SIZE:
        /* Tile dimensions are a host placement decision, not a visibility boundary. */
        return RL_OK;
    case NVN_CMD_SET_TILED_CACHE_ACTION:
        switch ((uint32_t)e->x[1]) {
        case 1: /* ENABLE */
        case 2: /* DISABLE */
        case 5: /* ENABLE_RENDER_TARGET_BINNING */
        case 6: /* DISABLE_RENDER_TARGET_BINNING */
            /* As with tile size, the host driver chooses how to place the work. */
            return RL_OK;
        case 3: /* FLUSH */
        case 4: /* FLUSH_NO_TILING */
            /* Store attachments and record their barrier in this batch without a submit or wait. */
            nvn_vk_end_rendering();
            return RL_OK;
        default:
            return nvn_stats_mark(NVN_STATS_IGNORED);
        }
    default: {
        int rc = nvn_draw_cmd(r, e);
        if (rc == NVN_UNHANDLED) {
            unhandled = true;
            return nvn_vk_stop(r, "%s is not handled on the host device yet", nvn_cmd_name(e->op));
        }
        return rc;
    }
    }
}

static int migrate_between(replay *r);

int nvn_vk_cmd(replay *r, const nvn_cmd *e)
{
    int rc = run_cmd(r, e);
    if (rc == RL_OK && nvn_pool_migrations_due())
        rc = migrate_between(r);
    return rc;
}

/**
 * @brief RELIFT_NVN_KIND_STATS=1: per-op replay time (wall, and the part spent blocked on a device fence) and counts,
 * summed between two rate lines and logged per present by command kind (kind_report).
 */
static struct {
    int on;
    uint32_t depth;
    uint64_t n[NVN_CMD_COUNT], ns[NVN_CMD_COUNT], wait[NVN_CMD_COUNT];
    /** @brief fence_wait_total when the current command began. */
    uint64_t cur_wait;
    /** @brief Instructions the replay thread retired in nvn_vk_run's pumps and submits, and its L1D and LLC misses. */
    uint64_t insns, l1d, llc;
} ks = { .on = -1 };

/**
 * @brief Instructions retired by the calling thread so far (a per-thread hardware counter, opened on first use), 0
 * where the host has none. Load on other cores does not move it, unlike wall or CPU time.
 */
uint64_t nvn_vk_thread_insns(void)
{
#if defined(__linux__) && !defined(__ANDROID__)
    static _Thread_local int fd = -2;
    if (fd == -2) {
        struct perf_event_attr a = { .type = PERF_TYPE_HARDWARE, .size = sizeof a, .config = PERF_COUNT_HW_INSTRUCTIONS,
                                     .exclude_kernel = 1, .exclude_hv = 1 };
        fd = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
        rl_log(RL_LOG_INFO, "nvn", "replay thread %ld counts its instructions%s", (long)syscall(SYS_gettid),
               fd >= 0 ? "" : ": no counter on this host");
    }
    uint64_t v = 0;
    if (fd >= 0 && read(fd, &v, sizeof v) != (ssize_t)sizeof v)
        v = 0;
    return v;
#else
    return 0;
#endif
}

/**
 * @brief The calling thread's L1 data cache read misses and last-level cache misses so far (out[0], out[1]), from
 * per-thread hardware counters opened on first use; zeros where the host has none.
 */
void nvn_vk_thread_misses(uint64_t out[2])
{
    out[0] = out[1] = 0;
#if defined(__linux__) && !defined(__ANDROID__)
    static _Thread_local int fd[2] = { -2, -2 };
    if (fd[0] == -2) {
        struct perf_event_attr a = { .type = PERF_TYPE_HW_CACHE, .size = sizeof a,
                                     .config = PERF_COUNT_HW_CACHE_L1D | PERF_COUNT_HW_CACHE_OP_READ << 8 |
                                               PERF_COUNT_HW_CACHE_RESULT_MISS << 16,
                                     .exclude_kernel = 1, .exclude_hv = 1 };
        fd[0] = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
        struct perf_event_attr b = { .type = PERF_TYPE_HARDWARE, .size = sizeof b, .config = PERF_COUNT_HW_CACHE_MISSES,
                                     .exclude_kernel = 1, .exclude_hv = 1 };
        fd[1] = (int)syscall(SYS_perf_event_open, &b, 0, -1, -1, 0);
    }
    for (int i = 0; i < 2; i++)
        if (fd[i] >= 0 && read(fd[i], &out[i], sizeof out[i]) != (ssize_t)sizeof out[i])
            out[i] = 0;
#endif
}

static bool kind_on(void)
{
    if (__builtin_expect(ks.on < 0, 0)) {
        const char *v = getenv("RELIFT_NVN_KIND_STATS");
        ks.on = v && *v && strcmp(v, "0");
    }
    return ks.on;
}

/** @brief Command kinds of the per-present kind line. */
enum { KIND_DRAW, KIND_BIND, KIND_STATE, KIND_COPY, KIND_BARRIER, KIND_QUERY, KIND_N };
static const char *const kind_names[KIND_N] = { "draw", "bind", "state", "copy", "barrier", "query" };

/** @brief The kind of op, from its proc name: draws and dispatches, binds, copies/clears/uploads, sync and barriers, counters, the rest state. */
static uint32_t kind_of_name(uint32_t op);

static uint32_t kind_of(uint32_t op)
{
    /* The kind of each op, worked out once (stored plus one). */
    static uint8_t memo[NVN_CMD_COUNT];
    if (op >= NVN_CMD_COUNT)
        return kind_of_name(op);
    if (!memo[op])
        memo[op] = (uint8_t)(kind_of_name(op) + 1);
    return memo[op] - 1u;
}

/** @brief The frame attribution's phase of a replayed command: its kind (nvn_attr.h). */
static const char *kind_attr_name(uint32_t op)
{
    static const char *const names[KIND_N] = { "replay: draw", "replay: bind", "replay: state",
                                               "replay: copy", "replay: barrier", "replay: query" };
    return names[kind_of(op)];
}

static uint32_t kind_of_name(uint32_t op)
{
    const char *nm = nvn_cmd_name(op);
    if (!nm)
        return KIND_STATE;
    if (!strncmp(nm, "nvnCommandBuffer", 16))
        nm += 16;
    if (strstr(nm, "Draw") || strstr(nm, "Dispatch") || strstr(nm, "Dlss") || op == NVN_CMD_CUDA_LAUNCH)
        return KIND_DRAW;
    if (!strncmp(nm, "Bind", 4))
        return KIND_BIND;
    if (strstr(nm, "Copy") || strstr(nm, "Clear") || strstr(nm, "Update") || strstr(nm, "Downsample"))
        return KIND_COPY;
    if (strstr(nm, "Barrier") || strstr(nm, "Sync") || strstr(nm, "Event"))
        return KIND_BARRIER;
    if (strstr(nm, "Counter"))
        return KIND_QUERY;
    return KIND_STATE;
}

/**
 * @brief RELIFT_NVN_KIND_STATS: what a replay of the same commands could save. Each command set a submit runs (called
 * sets included) is hashed by its commands' fields and its copied bytes; a set whose hash a set of an earlier present
 * had is a repeat, counted with its commands. The same set object submitted again is counted apart.
 */
static struct {
    struct {
        uint64_t h, present;
        const void *obj;
    } *slot;
    uint32_t cap, n;
    uint64_t sets, sets_rep, sets_obj, cmds, cmds_rep, sets_rep1, cmds_rep1;
} rs;

static uint64_t mix64(uint64_t h, uint64_t v)
{
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

static uint64_t set_hash(const nvn_cmdset *s)
{
    uint64_t h = 0x12345;
    for (uint32_t i = 0; i < s->n; i++) {
        const nvn_cmd *e = &s->cmds[i];
        h = mix64(h, e->op);
        for (uint32_t k = 0; k < 8; k++)
            h = mix64(mix64(h, e->x[k]), e->d[k]);
    }
    for (uint32_t i = 0; i + 8 <= s->nbytes; i += 8) {
        uint64_t v;
        memcpy(&v, s->bytes + i, 8);
        h = mix64(h, v);
    }
    return mix64(h, s->n) | 1;
}

/** @brief RELIFT_NVN_REPEAT_STATS=1 (with RELIFT_NVN_KIND_STATS): the repeat count, which hashes every set it runs. */
static bool repeat_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("RELIFT_NVN_REPEAT_STATS");
        on = v && *v && strcmp(v, "0");
    }
    return on;
}

/** @brief Counts the sets of one flattened submit as repeats or not (rs). */
static void repeat_note(const nvn_sched_item *items, uint32_t n, uint64_t present)
{
    if (rs.n * 2 >= rs.cap) {
        uint32_t cap = rs.cap ? rs.cap * 2 : 4096;
        void *p = calloc(cap, sizeof *rs.slot);
        if (!p)
            return;
        __typeof__(rs.slot) ns = p;
        for (uint32_t i = 0; i < rs.cap; i++)
            if (rs.slot[i].h) {
                uint32_t j = (uint32_t)rs.slot[i].h & (cap - 1);
                while (ns[j].h)
                    j = (j + 1) & (cap - 1);
                ns[j] = rs.slot[i];
            }
        free(rs.slot);
        rs.slot = ns;
        rs.cap = cap;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (i && items[i].s == items[i - 1].s)
            continue;
        const nvn_cmdset *s = items[i].s;
        uint32_t cmds = 0;
        for (uint32_t k = i; k < n && items[k].s == s; k++)
            cmds++;
        uint64_t h = set_hash(s);
        uint32_t j = (uint32_t)h & (rs.cap - 1);
        while (rs.slot[j].h && rs.slot[j].h != h)
            j = (j + 1) & (rs.cap - 1);
        rs.sets++;
        rs.cmds += cmds;
        if (rs.slot[j].h && rs.slot[j].present < present) {
            rs.sets_rep++;
            rs.cmds_rep += cmds;
            if (rs.slot[j].present + 1 == present) {
                rs.sets_rep1++;
                rs.cmds_rep1 += cmds;
            }
            if (rs.slot[j].obj == s)
                rs.sets_obj++;
        }
        if (!rs.slot[j].h)
            rs.n++;
        rs.slot[j].h = h;
        rs.slot[j].present = present;
        rs.slot[j].obj = s;
    }
}

/** @brief Bank uploads for RELIFT_NVN_KIND_STATS: found in the arena already, uploaded, bytes uploaded; all uploads and their bytes. */
static uint64_t up_stat[5];

/** @brief Arena upload bytes by caller (RELIFT_NVN_KIND_STATS). */
static struct {
    void *at[64];
    uint64_t n[64], bytes[64];
} up_sites;


/** @brief Barrier calls by caller (RELIFT_NVN_KIND_STATS). */
static struct {
    void *at[64];
    uint64_t n[64], open[64];
} bar_sites;

static void bar_note(void *at)
{
    if (rc_cur)
        return;
    if (!kind_on())
        return;
    for (uint32_t i = 0; i < 64; i++)
        if (bar_sites.at[i] == at || !bar_sites.at[i]) {
            bar_sites.at[i] = at;
            bar_sites.n[i]++;
            bar_sites.open[i] += RC()->open_pass.open;
            return;
        }
}

/** @brief Logs replay time per present by command kind and the ops that took the most. */
static void kind_report(double frames, double replay_ms)
{
    if (repeat_on())
        rl_log(RL_LOG_INFO, "nvn",
           "repeats per present: %.1f sets (%.0f commands) replayed, %.1f of them (%.0f commands) equal to a set of an "
           "earlier present, %.1f (%.0f commands) to one of the present before, %.1f the same set object",
           (double)rs.sets / frames, (double)rs.cmds / frames, (double)rs.sets_rep / frames, (double)rs.cmds_rep / frames,
           (double)rs.sets_rep1 / frames, (double)rs.cmds_rep1 / frames, (double)rs.sets_obj / frames);
    rs.sets = rs.sets_rep = rs.sets_obj = rs.cmds = rs.cmds_rep = rs.sets_rep1 = rs.cmds_rep1 = 0;
    uint64_t n[KIND_N] = { 0 }, ns[KIND_N] = { 0 }, wt[KIND_N] = { 0 }, tn = 0, tns = 0, twt = 0;
    for (uint32_t op = 0; op < NVN_CMD_COUNT; op++) {
        uint32_t k = kind_of(op);
        n[k] += ks.n[op];
        ns[k] += ks.ns[op];
        wt[k] += ks.wait[op];
        tn += ks.n[op];
        tns += ks.ns[op];
        twt += ks.wait[op];
    }
    char line[600];
    int len = 0;
    for (uint32_t k = 0; k < KIND_N; k++)
        len += snprintf(line + len, sizeof line - (size_t)len, " %s %.0f x %.2f us (%.2f ms, wait %.2f)", kind_names[k],
                        (double)n[k] / frames, n[k] ? (double)(ns[k] - wt[k]) / 1e3 / (double)n[k] : 0.0,
                        (double)ns[k] / 1e6 / frames, (double)wt[k] / 1e6 / frames);
    rl_log(RL_LOG_INFO, "nvn",
           "instructions per present: %.2f M in replay, %.0f per command; L1D read misses %.0f K, LLC misses %.1f K per present",
           (double)ks.insns / 1e6 / frames, tn ? (double)ks.insns / (double)tn : 0.0, (double)ks.l1d / 1e3 / frames,
           (double)ks.llc / 1e3 / frames);
    ks.l1d = ks.llc = 0;
    nvn_draw_phase_report(frames);
    rl_log(RL_LOG_INFO, "nvn",
           "per present: %.1f texture checks, %.1f with no watch; edge hash %.0f KiB, full hash %.0f KiB in %.1f, "
           "banks %.0f KiB",
           (double)hash_stat[3] / frames, (double)hash_stat[4] / frames, (double)hash_stat[0] / 1024 / frames,
           (double)hash_stat[1] / 1024 / frames, (double)hash_stat[5] / frames, (double)hash_stat[2] / 1024 / frames);
    memset(hash_stat, 0, sizeof hash_stat);
    {
        char pline[1600];
        size_t po = 0;
        for (int round = 0; round < 10; round++) {
            uint32_t best = UINT32_MAX;
            for (uint32_t i = 0; i <= NVN_CMD_COUNT; i++)
                if (pend_by_op[i] && (best == UINT32_MAX || pend_by_op[i] > pend_by_op[best]))
                    best = i;
            if (best == UINT32_MAX || po > sizeof pline - 120)
                break;
            po += (size_t)snprintf(pline + po, sizeof pline - po, "%s%s %.1f", round ? ", " : "",
                                  best < NVN_CMD_COUNT ? nvn_cmd_name(best) : "(between commands)", pend_by_op[best] / frames);
            pend_by_op[best] = 0;
        }
        memset(pend_by_op, 0, sizeof pend_by_op);
        rl_log(RL_LOG_INFO, "nvn", "render pass ends per present by command: %s; %.1f by a read of an open target",
               po ? pline : "none", pend_reading / frames);
        pend_reading = 0;
    }
    for (uint32_t k = 0; k < 16 && gbar.n[k]; k++) {
        rl_log(RL_LOG_INFO, "nvn", "game barrier bits 0x%x: %.1f per present, %.1f with a pass open, %.1f with "
               "dispatches open", gbar.bits[k], gbar.n[k] / frames, gbar.pass[k] / frames, gbar.cs[k] / frames);
        gbar.n[k] = gbar.pass[k] = gbar.cs[k] = 0;
    }
    rl_log(RL_LOG_INFO, "nvn", "per present: %.1f uniform buffer updates, %.1f with a render pass open, %.1f "
           "right after another update, %.1f after another of the same set", ubo_stat.n / frames,
           ubo_stat.in_pass / frames, ubo_stat.after_update / frames, ubo_stat.same_set / frames);
    ubo_stat.n = ubo_stat.in_pass = ubo_stat.after_update = ubo_stat.same_set = 0;
    rl_log(RL_LOG_INFO, "nvn",
           "texture refreshes behind a batch in flight per present (KiB): buffer texture %.1f (%.0f), mirrored %.1f "
           "(%.0f), no watch %.1f (%.0f), CPU wrote since the watch %.1f (%.0f), texels cannot move %.1f (%.0f), other "
           "%.1f (%.0f)",
           refresh_wait[0] / frames, refresh_wait_bytes[0] / 1024.0 / frames, refresh_wait[1] / frames,
           refresh_wait_bytes[1] / 1024.0 / frames, refresh_wait[2] / frames, refresh_wait_bytes[2] / 1024.0 / frames,
           refresh_wait[3] / frames, refresh_wait_bytes[3] / 1024.0 / frames, refresh_wait[4] / frames,
           refresh_wait_bytes[4] / 1024.0 / frames, refresh_wait[5] / frames, refresh_wait_bytes[5] / 1024.0 / frames);
    memset(refresh_wait, 0, sizeof refresh_wait);
    memset(refresh_wait_bytes, 0, sizeof refresh_wait_bytes);
    rl_log(RL_LOG_INFO, "nvn", "per present: %.1f stamp calls, %.0f pools visited, %.1f ranges stamped, %.0f KiB stamped",
           placed_stat[0] / frames, placed_stat[1] / frames, placed_stat[2] / frames, placed_stat[3] / 1024.0 / frames);
    memset(placed_stat, 0, sizeof placed_stat);
    rl_log(RL_LOG_INFO, "nvn",
           "per present: gpu_guest %.0f, tex_registered %.0f, pool_live %.0f, compute_base_span %.0f, "
           "dispatches %.0f",
           nvn_lookups[2] / frames, nvn_lookups[3] / frames, nvn_lookups[4] / frames, nvn_lookups[5] / frames,
           nvn_lookups[6] / frames);
    memset(nvn_lookups, 0, sizeof nvn_lookups);
    {
        static uint64_t pg0;
        uint64_t pg = nvn_pool_generation();
        rl_log(RL_LOG_INFO, "nvn",
               "per present: valid generation moved by texture registrations %.1f, sampler registrations %.1f, "
               "objects made %.1f (replacing a texture %.1f, another kind %.1f), objects freed %.1f, host images freed %.1f; "
               "pool span generation moved %.1f; registrations and texture inits that changed nothing %.1f",
               nvn_valid_causes[0] / frames, nvn_valid_causes[1] / frames, nvn_valid_causes[2] / frames,
               nvn_valid_causes[6] / frames, nvn_valid_causes[7] / frames, nvn_valid_causes[3] / frames,
               nvn_valid_causes[4] / frames, (double)(pg - pg0) / frames, nvn_valid_causes[5] / frames);
        pg0 = pg;
        memset(nvn_valid_causes, 0, sizeof nvn_valid_causes);
    }
    rl_log(RL_LOG_INFO, "nvn", "bank KiB hashed per present: c0 %.0f, c1 %.0f, bank2 %.0f, user %.0f, push %.0f, other %.0f",
           bank_hash[0] / 1024.0 / frames, bank_hash[1] / 1024.0 / frames, bank_hash[2] / 1024.0 / frames,
           bank_hash[3] / 1024.0 / frames, bank_hash[4] / 1024.0 / frames, bank_hash[5] / 1024.0 / frames);
    memset(bank_hash, 0, sizeof bank_hash);
    {
        extern uint64_t nvn_span_stat[3];
        rl_log(RL_LOG_INFO, "nvn", "per present: %.0f guest span lookups, %.0f last-span hits, %.0f searches",
               (double)nvn_span_stat[0] / frames, (double)nvn_span_stat[1] / frames, (double)nvn_span_stat[2] / frames);
        memset(nvn_span_stat, 0, sizeof nvn_span_stat);
    }
    nvn_vk_upimg_report(frames);
    for (uint32_t i = 0; i < 64 && up_sites.at[i]; i++) {
        if (up_sites.n[i])
            rl_log(RL_LOG_INFO, "nvn", "arena upload from %p (nvn_vk_barrier%+lld): %.1f per present, %.0f KiB",
                   up_sites.at[i], (long long)((const char *)up_sites.at[i] - (const char *)(uintptr_t)nvn_vk_barrier),
                   (double)up_sites.n[i] / frames, (double)up_sites.bytes[i] / 1024 / frames);
        up_sites.n[i] = up_sites.bytes[i] = 0;
    }
    for (uint32_t i = 0; i < 64 && bar_sites.at[i]; i++) {
        if (bar_sites.n[i])
            rl_log(RL_LOG_INFO, "nvn", "barrier from %p (nvn_vk_barrier%+lld): %.1f per present, %.1f inside a pass",
                   bar_sites.at[i], (long long)((const char *)bar_sites.at[i] - (const char *)(uintptr_t)nvn_vk_barrier),
                   (double)bar_sites.n[i] / frames, (double)bar_sites.open[i] / frames);
        bar_sites.n[i] = bar_sites.open[i] = 0;
    }
    rl_log(RL_LOG_INFO, "nvn",
           "uploads per present: banks %.0f found in the arena, %.0f uploaded (%.0f KiB); all arena uploads %.0f taking %.0f KiB "
           "of arena; %.1f flushes",
           (double)up_stat[0] / frames, (double)up_stat[1] / frames, (double)up_stat[2] / 1024 / frames,
           (double)up_stat[3] / frames, (double)up_stat[4] / 1024 / frames, (double)tm.flushes / frames);
    memset(up_stat, 0, sizeof up_stat);
    uint64_t ws[4];
    nvn_texset_words_stats(ws);
    rl_log(RL_LOG_INFO, "nvn", "handle sources per present: %.1f read (%.1f indexed), %.1f words read, %.1f of them registered ids",
           (double)ws[0] / frames, (double)ws[1] / frames, (double)ws[2] / frames, (double)ws[3] / frames);
    ks.insns = 0;
    rl_log(RL_LOG_INFO, "nvn",
           "kinds per present: replay %.2f ms, %.0f commands %.2f ms (%.2f us each without device waits, waits %.2f ms), "
           "outside commands %.2f ms;%s",
           replay_ms, (double)tn / frames, (double)tns / 1e6 / frames, tn ? (double)(tns - twt) / 1e3 / (double)tn : 0.0,
           (double)twt / 1e6 / frames, replay_ms - (double)tns / 1e6 / frames, line);
    for (int shown = 0; shown < 12; shown++) {
        uint32_t best = 0;
        for (uint32_t op = 1; op < NVN_CMD_COUNT; op++)
            if (ks.ns[op] - ks.wait[op] > ks.ns[best] - ks.wait[best])
                best = op;
        if (!ks.n[best])
            break;
        rl_log(RL_LOG_INFO, "nvn", "kind op %-40s %7.1f per present %6.2f us each %6.2f ms (wait %.2f)", nvn_cmd_name(best),
               (double)ks.n[best] / frames, (double)(ks.ns[best] - ks.wait[best]) / 1e3 / (double)ks.n[best],
               (double)ks.ns[best] / 1e6 / frames, (double)ks.wait[best] / 1e6 / frames);
        ks.n[best] = ks.ns[best] = ks.wait[best] = 0;
    }
    memset(ks.n, 0, sizeof ks.n);
    memset(ks.ns, 0, sizeof ks.ns);
    memset(ks.wait, 0, sizeof ks.wait);
}

static bool pump_exact_on(void);

/** @brief Runs one command (run_one) and counts how it ran for RELIFT_NVN_STATS. */
static int run_cmd(replay *r, const nvn_cmd *e)
{
    nvn_stat_add(&ab.cmds, 1);
    nvn_span_cmd(e->op);
    if (__builtin_expect(nvn_vk_count_on != 0, 0))
        nvn_stat_add(&nvn_vk_count_cmds, 1);
    bool timed = kind_on() && !ks.depth++ && e->op < NVN_CMD_COUNT;
    int64_t t0 = timed ? now_ns() : 0;
    if (timed)
        ks.cur_wait = fence_wait_total;
    nvn_stats_begin();
    unhandled = false;
    uint32_t op_was = cur_op;
    cur_op = e->op;
    bool attr = NVN_ATTR_ON();
    if (attr) {
        const char *ph = kind_attr_name(e->op);
        if (pump_exact_on() && e->op < NVN_CMD_COUNT) {
            static const char *opn[NVN_CMD_COUNT];
            if (!opn[e->op]) {
                char buf[96];
                const char *nm = nvn_cmd_name(e->op) ? nvn_cmd_name(e->op) : "?";
                snprintf(buf, sizeof buf, "op: %s", strncmp(nm, "nvnCommandBuffer", 16) ? nm : nm + 16);
                opn[e->op] = strdup(buf);
            }
            if (opn[e->op])
                ph = opn[e->op];
            nvn_attr_mark("pump: run_cmd entry (stats begin)");
        }
        nvn_attr_begin(ph);
    }
    int rc = run_one(r, e);
    if (attr) {
        if (kind_of(e->op) == KIND_DRAW && e->op < NVN_CMD_COUNT) {
            /* The time after the command's last mark, by command: what the marks inside it do not cover. */
            static const char *rest[NVN_CMD_COUNT];
            if (!rest[e->op]) {
                char buf[96];
                snprintf(buf, sizeof buf, "rest: %s", nvn_cmd_name(e->op) ? nvn_cmd_name(e->op) : "?");
                rest[e->op] = strdup(buf);
            }
            if (rest[e->op])
                nvn_attr_mark(rest[e->op]);
        }
        nvn_attr_end();
    }
    cur_op = op_was;
    nvn_stats_end(e->op, rc, unhandled);
    if (ks.on > 0)
        ks.depth--;
    if (timed) {
        ks.n[e->op]++;
        ks.ns[e->op] += (uint64_t)(now_ns() - t0);
        ks.wait[e->op] += fence_wait_total - ks.cur_wait;
    }
    return rc;
}

/** @brief The queue states as an item left them, copied on the worker when a pool span wait asks (nvn_async.c). */
#define SPAN_HANDLES (NVN_STAGES * (NVN_BANK2_BYTES / 4u + NVN_IMAGE_SLOTS))
static struct {
    uint64_t queue;
    nvn_gfx st;
    /** @brief Its render targets' storage [lo, hi) pairs (colors then depth; empty for none, [0, max) unknown), read
     * here on the worker where the images live. */
    uint64_t rts[2 * (MAX_RT + 1)];
    uint32_t handles[SPAN_HANDLES];
} span_snap[MAX_QUEUES];
static uint32_t span_snap_n;

void nvn_vk_span_snap(void)
{
    uint32_t i = 0;
    for (; i < MAX_QUEUES && queues[i].st; i++) {
        span_snap[i].queue = queues[i].queue;
        span_snap[i].st = *queues[i].st;
        const nvn_gfx *gs = queues[i].st;
        for (uint32_t k = 0; k <= MAX_RT; k++) {
            const vimg *im = k < MAX_RT ? gs->color[k].v : gs->depth.v;
            /* [lo, hi) of its storage; an image whose storage is unknown may lie anywhere */
            span_snap[i].rts[2 * k] = !im ? 0 : im->storage;
            span_snap[i].rts[2 * k + 1] = !im ? 0 : im->storage ? im->storage + im->d.size : UINT64_MAX;
        }
        uint32_t n = 0;
        for (uint32_t s = 0; s < NVN_STAGES; s++) {
            memcpy(&span_snap[i].handles[n], gs->bank2[s], NVN_BANK2_BYTES);
            n += NVN_BANK2_BYTES / 4u;
            memcpy(&span_snap[i].handles[n], gs->image[s], sizeof gs->image[s]);
            n += NVN_IMAGE_SLOTS;
        }
    }
    span_snap_n = i;
}

uint64_t nvn_vk_span_storage(int qi, uint32_t slot)
{
    return slot < NVN_STORAGE_SLOTS ? span_snap[qi].st.storage[slot].addr : 0;
}

uint64_t nvn_vk_span_ubo(int qi, uint32_t slot)
{
    return slot < NVN_UBO_SLOTS ? span_snap[qi].st.ubo[NVN_STAGE_COMPUTE][slot].addr : 0;
}

const uint64_t *nvn_vk_span_rts(int qi, uint32_t *n)
{
    *n = MAX_RT + 1;
    return span_snap[qi].rts;
}

const uint32_t *nvn_vk_span_handles(int qi, uint32_t *n)
{
    *n = SPAN_HANDLES;
    return span_snap[qi].handles;
}

int nvn_vk_span_queue(uint64_t queue)
{
    for (uint32_t i = 0; i < span_snap_n; i++)
        if (span_snap[i].queue == queue)
            return (int)i;
    return -1;
}

/** @brief Whether any 8-byte word of queue qi's copied state lies in one of the n ranges: an address it binds. */
bool nvn_vk_span_state_names(int qi, const uint64_t *lo, const uint64_t *hi, uint32_t n)
{
    const uint8_t *b = (const uint8_t *)&span_snap[qi].st;
    for (size_t k = 0; k + 8 <= sizeof(nvn_gfx); k += 8) {
        uint64_t w;
        memcpy(&w, b + k, 8);
        for (uint32_t i = 0; i < n; i++)
            if (w - lo[i] < hi[i] - lo[i])
                return true;
    }
    return false;
}

uint64_t nvn_vk_span_code(int qi, uint32_t stage) { return stage < NVN_STAGES ? span_snap[qi].st.code[stage] : 0; }

/** @brief The draw state of queue, made the first time. */
static nvn_gfx *state_of(uint64_t queue)
{
    uint32_t i = 0;
    for (; i < MAX_QUEUES && queues[i].st; i++)
        if (queues[i].queue == queue)
            return queues[i].st;
    if (i == MAX_QUEUES)
        return NULL;
    nvn_gfx *st = calloc(1, sizeof *st);
    if (!st)
        return NULL;
    nvn_gfx_init(st);
    queues[i].queue = queue;
    queues[i].st = st;
    return st;
}

#ifdef RL_CHECKS
int nvn_test_bank_budget = -1;
#endif

/* No destination byte (including a previously allocated bank) may change on
 * failure. A plan owns only the allocations absent from the destination. */
typedef struct {
    uint8_t *host[NVN_STAGES][NVN_UBO_SLOTS];
} bank_plan;

static void gfx_discard(const bank_plan *p, const nvn_gfx *to)
{
    for (unsigned s = 0; s < NVN_STAGES; s++)
        for (unsigned b = 0; b < NVN_UBO_SLOTS; b++)
            if (!to->ubo_host[s][b])
                free(p->host[s][b]);
}

static bool gfx_prepare(bank_plan *p, const nvn_gfx *to, const nvn_gfx *from)
{
    memcpy(p->host, to->ubo_host, sizeof p->host);
    for (unsigned s = 0; s < NVN_STAGES; s++)
        for (unsigned b = 0; b < NVN_UBO_SLOTS; b++) {
            if (!(from->ubo_patched[s] & 1u << b))
                continue;
            if (!from->ubo_host[s][b])
                goto fail;
            if (p->host[s][b])
                continue;
#ifdef RL_CHECKS
            if (nvn_test_bank_budget >= 0 && !nvn_test_bank_budget--)
                goto fail;
#endif
            if (!(p->host[s][b] = malloc(NVN_UBO_HOST_BYTES)))
                goto fail;
        }
    return true;
fail:
    gfx_discard(p, to);
    return false;
}

static void gfx_publish(const bank_plan *p, nvn_gfx *to, const nvn_gfx *from)
{
    /* Merge by owner in both directions. The destination owns its bank storage;
     * the reports thread owns counter_acc, even while we snapshot or publish.
     * Never read it into a worker or write it back. Queries and resets travel
     * via the ordered counter journal, not as deltas against a stale total.
     * The draw flags starting at counter_valid are ordinary replay state. */
    const size_t banks = offsetof(nvn_gfx, ubo_host), after_banks = banks + sizeof p->host;
    const size_t totals = offsetof(nvn_gfx, counter_acc), flags = offsetof(nvn_gfx, counter_valid);
    memcpy(to, from, banks);
    memcpy(to->ubo_host, p->host, sizeof p->host);
    memcpy((uint8_t *)to + after_banks, (const uint8_t *)from + after_banks, totals - after_banks);
    memcpy((uint8_t *)to + flags, (const uint8_t *)from + flags, sizeof *to - flags);
    for (unsigned s = 0; s < NVN_STAGES; s++)
        for (unsigned b = 0; b < NVN_UBO_SLOTS; b++)
            if (from->ubo_patched[s] & 1u << b)
                memcpy(to->ubo_host[s][b], from->ubo_host[s][b], NVN_UBO_HOST_BYTES);
}

bool nvn_gfx_range_copy(nvn_gfx *to, const nvn_gfx *from)
{
    bank_plan p;
    if (to == from)
        return true;
    if (!gfx_prepare(&p, to, from))
        return false;
    gfx_publish(&p, to, from);
    return true;
}

bool nvn_gfx_range_adopt(nvn_gfx *owner, const nvn_gfx *range)
{
    return nvn_gfx_range_copy(owner, range);
}

void nvn_gfx_range_free(nvn_gfx *st)
{
    for (uint32_t s = 0; s < NVN_STAGES; s++)
        for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
            free(st->ubo_host[s][b]);
            st->ubo_host[s][b] = NULL;
        }
}

void nvn_gfx_init(nvn_gfx *st)
{
    st->line_width = 1.0f;
    st->sample_mask = 0xffffu;
    st->bank2_dirty = ~0u;
    st->point_size = 1.0f;
    for (uint32_t k = 0; k < 16; k++)
        st->viewport_swizzle[k] = NVN_VIEWPORT_SWIZZLE_IDENTITY;
    for (uint32_t k = 0; k < 4; k++) {
        st->tess_outer[k] = 1.0f;
        if (k < 2)
            st->tess_inner[k] = 1.0f;
    }
    for (uint32_t k = 0; k < 16; k++) {
        st->depth_ranges[k][1] = 1.0f;
    }
    st->stencil_value_mask[0] = st->stencil_value_mask[1] = 0xff;
    st->stencil_mask[0] = st->stencil_mask[1] = 0xff;
    st->conservative_control = NVN_CONSERVATIVE_CONTROL_DEFAULT;
    st->shading.mode = NVN_SHADING_TABLE_SELECT_DEFAULT;
}

bool nvn_vk_upload(replay *r, uint64_t addr, uint64_t n, uint64_t pad, uint64_t align, uint64_t *off)
{
    if (!nvn_vk_reading_guest(nvn_gpu_guest(addr), n))
        return false;
    const uint8_t *src = nvn_rd("vertex or index upload", r->mem, nvn_gpu_guest(addr), n);
    return src && nvn_vk_upload_bytes(r, src, n, pad, align, off);
}

#define ARENA_CHUNK 256u

/**
 * @brief Which ARENA_CHUNK-byte chunks of the arena may hold nonzero bytes (a clear bit: all zero), so a padded
 * upload only zeroes the padding that is not zero already; a host copy of the uniform banks uploaded, and the banks
 * of the batch being recorded by their bytes, so a bank the batch already holds is not uploaded again.
 */
static bool bank_fast_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_BANK_FAST", &on, &is_ab) > 0;
}

uint64_t nvn_bank_hash(const void *src, uint64_t n)
{
    const uint8_t *p = src;
    uint64_t h0 = 0x9e3779b97f4a7c15ull ^ n, h1 = h0 + 1, h2 = h0 + 2, h3 = h0 + 3, w[4];
    uint64_t i = 0;
    for (; i + 32 <= n; i += 32) {
        memcpy(w, p + i, 32);
        h0 = (h0 ^ w[0]) * 0xff51afd7ed558ccdull;
        h1 = (h1 ^ w[1]) * 0xff51afd7ed558ccdull;
        h2 = (h2 ^ w[2]) * 0xff51afd7ed558ccdull;
        h3 = (h3 ^ w[3]) * 0xff51afd7ed558ccdull;
        h0 ^= h0 >> 32;
        h1 ^= h1 >> 32;
        h2 ^= h2 >> 32;
        h3 ^= h3 >> 32;
    }
    uint64_t h = (((h0 * 31 + h1) * 31 + h2) * 31 + h3);
    for (; i + 8 <= n; i += 8) {
        memcpy(&w[0], p + i, 8);
        h = (h ^ w[0]) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static struct arena_track {
    uint64_t *dirty;
    uint8_t *shadow;
    bool failed;
    struct bank_entry {
        uint64_t flushes, hash, n, off;
    } banks[BANK_CACHE];
} azs[NVN_SLOTS];
#define az azs[g.slot]

static bool arena_tracking(void)
{
    if (az.dirty || az.failed)
        return !az.failed;
    uint64_t words = (g.arena.size / ARENA_CHUNK + 63) / 64;
    az.dirty = malloc(words * 8);
    az.shadow = malloc(g.arena.size);
    if (!az.dirty || !az.shadow) {
        free(az.dirty);
        free(az.shadow);
        az.dirty = NULL;
        az.shadow = NULL;
        az.failed = true;
        return false;
    }
    memset(az.dirty, 0xff, words * 8);
    return true;
}

/** @brief Bits for the part of the nonempty chunk range [first,end) in its first word. */
static uint64_t arena_mask(uint64_t first, uint64_t end)
{
    uint64_t mask = UINT64_MAX << (first % 64);
    if (first / 64 == (end - 1) / 64)
        mask &= UINT64_MAX >> (63 - (end - 1) % 64);
    return mask;
}

void nvn_arena_mark(uint64_t *dirty, uint64_t at, uint64_t n)
{
    if (!n)
        return;
    uint64_t end = (at + n + ARENA_CHUNK - 1) / ARENA_CHUNK;
    for (uint64_t c = at / ARENA_CHUNK; c < end; c = (c / 64 + 1) * 64)
        dirty[c / 64] |= arena_mask(c, end);
}

void nvn_arena_zero(uint64_t *dirty, uint8_t *map, uint64_t p0, uint64_t p1)
{
    if (p0 >= p1)
        return;
    uint64_t end = (p1 + ARENA_CHUNK - 1) / ARENA_CHUNK;
    for (uint64_t c = p0 / ARENA_CHUNK; c < end; c = (c / 64 + 1) * 64) {
        uint64_t bits = dirty[c / 64] & arena_mask(c, end);
        /* Skip clean chunks, including unaligned prefixes and suffixes, and clear each dirty run together. */
        while (bits) {
            unsigned start = (unsigned)__builtin_ctzll(bits);
            uint64_t rest = bits + (1ull << start);
            unsigned stop = rest ? (unsigned)__builtin_ctzll(rest) : 64;
            uint64_t base = c / 64 * 64;
            uint64_t lo = (base + start) * ARENA_CHUNK, hi = (base + stop) * ARENA_CHUNK;
            uint64_t from = lo < p0 ? p0 : lo, to = hi > p1 ? p1 : hi;
            memset(map + from, 0, to - from);
            /* Adding the lowest bit carries through the run. Keep each partially cleared end marked. */
            uint64_t cleared = bits & ~rest;
            if (lo < p0)
                cleared &= ~(1ull << start);
            if (hi > p1)
                cleared &= ~(1ull << (stop - 1));
            dirty[c / 64] &= ~cleared;
            bits &= rest;
        }
    }
}

/** @brief nvn_vk_upload_bytes on a thread preparing a range: into the range's own window, at the offset a serial
 * replay would give relative to the range's start. */
static bool upload_window(const void *src, uint64_t n, uint64_t total, uint64_t align, uint64_t *off)
{
    __typeof__(rc_cur->arena) *a = &rc_cur->arena;
    uint64_t at = (a->used + align - 1) / align * align;
    if (RANGE_ALIGN % align || at + total > g.arena.size)
        return rctx_fail("an upload the range's window cannot place as a serial replay would");
    if (at + total > a->cap) {
        uint64_t cap = a->cap ? a->cap : 1u << 20;
        while (cap < at + total)
            cap *= 2;
        uint8_t *b = realloc(a->buf, cap);
        if (!b)
            return rctx_fail("no memory for the range's upload window");
        a->buf = b;
        a->cap = cap;
    }
    if (a->nspan == a->span_cap) {
        uint32_t c = a->span_cap ? a->span_cap * 2 : 64;
        void *s = realloc(a->span, c * sizeof *a->span);
        if (!s)
            return rctx_fail("no memory for the range's upload window");
        a->span = s;
        a->span_cap = c;
    }
    memcpy(a->buf + at, src, n);
    memset(a->buf + at + n, 0, total - n);
    a->span[a->nspan].off = at;
    a->span[a->nspan].n = n;
    a->span[a->nspan].total = total;
    a->nspan++;
    a->used = at + total;
    *off = at;
    return true;
}

static bool reserve_upload(replay *r, uint64_t n, uint64_t pad, uint64_t align, uint64_t *off, void *site)
{
    uint64_t total = n > pad ? n : pad;
    up_stat[3]++;
    up_stat[4] += total;
    if (kind_on()) {
        for (uint32_t i = 0; i < 64; i++)
            if (up_sites.at[i] == site || !up_sites.at[i]) {
                up_sites.at[i] = site;
                up_sites.n[i]++;
                up_sites.bytes[i] += total;
                break;
            }
    }
    uint64_t at = (g.arena_used + align - 1) / align * align;
    if (at + total > g.arena.size) {
        if (!nvn_vk_flush(r))
            return false;
        at = 0;
    }
    if (total > g.arena.size)
        return false;
    rl_gpumem_count(RL_GPUMEM_UPLOAD_BYTES, n);
    if (total > n) {
        if (arena_tracking()) {
            nvn_arena_mark(az.dirty, at, n);
            nvn_arena_zero(az.dirty, g.arena.map, at + n, at + total);
        } else {
            memset(g.arena.map + at + n, 0, total - n);
        }
    } else if (az.dirty) {
        nvn_arena_mark(az.dirty, at, n);
    }
    g.arena_used = at + total;
    *off = at;
    return true;
}

void *nvn_vk_reserve_upload(replay *r, uint64_t n, uint64_t align, uint64_t *off)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        rctx_fail("a direct upload reservation needs the replay thread");
        return NULL;
    }
    if (!reserve_upload(r, n, 0, align, off, __builtin_return_address(0)))
        return NULL;
    return g.arena.map + *off;
}

bool nvn_vk_upload_bytes(replay *r, const void *src, uint64_t n, uint64_t pad, uint64_t align, uint64_t *off)
{
    if (__builtin_expect(rc_cur != NULL, 0))
        return upload_window(src, n, n > pad ? n : pad, align, off);
    if (!reserve_upload(r, n, pad, align, off, __builtin_return_address(0)))
        return false;
    memcpy(g.arena.map + *off, src, n);
    return true;
}

bool nvn_vk_upload_bank(replay *r, const void *src, uint64_t n, uint64_t pad, uint64_t align, uint64_t *off)
{
    if (__builtin_expect(rc_cur != NULL, 0)) {
        /* the range's own bank memo, empty at its start as the batch's is at a range start (g.memo_gen) */
        __typeof__(rc_cur->arena) *a = &rc_cur->arena;
        if (!a->tracking || n > pad)
            return upload_window(src, n, n > pad ? n : pad, align, off);
        uint64_t h = (bank_fast_on() ? nvn_bank_hash(src, n) : bytes_hash(src, n)) ^ n * 0x9e3779b97f4a7c15ull;
        if (!a->banks && !(a->banks = calloc(BANK_CACHE, sizeof *a->banks)))
            return rctx_fail("no memory for the range's bank memo");
        __typeof__(a->banks[0]) *e = &a->banks[h % BANK_CACHE];
        if (e->used && e->hash == h && e->n == n && memcmp(a->buf + e->off, src, n) == 0) {
            *off = e->off;
            return true;
        }
        if (!upload_window(src, n, pad, align, off))
            return false;
        e->used = true;
        e->hash = h;
        e->n = n;
        e->off = *off;
        return true;
    }
    if (!arena_tracking() || n > pad)
        return nvn_vk_upload_bytes(r, src, n, pad, align, off);
    uint64_t h = (bank_fast_on() ? nvn_bank_hash(src, n) : bytes_hash(src, n)) ^ n * 0x9e3779b97f4a7c15ull;
    hash_stat[2] += n;
    bank_hash[nvn_bank_kind < 5 ? nvn_bank_kind : 5] += n;
    nvn_bank_kind = 5;
    struct bank_entry *e = &az.banks[h % BANK_CACHE];
    if (e->flushes == g.memo_gen && e->hash == h && e->n == n && memcmp(az.shadow + e->off, src, n) == 0) {
        *off = e->off;
        up_stat[0]++;
        return true;
    }
    up_stat[1]++;
    up_stat[2] += n;
    if (!nvn_vk_upload_bytes(r, src, n, pad, align, off))
        return false;
    memcpy(az.shadow + *off, src, n);
    *e = (struct bank_entry){ g.memo_gen, h, n, *off };
    return true;
}

static void getter_count(const char *name);

/** @brief Guest calls replay made through nvn_vk_getter since the last per-present line, by getter name (a diagnostic of what keeps replay on a guest thread). */
static struct {
    const char *name[64];
    _Atomic uint64_t n[64];
    _Atomic uint64_t view_reads;
} gc;

void nvn_vk_count_guest_call(const char *name) { getter_count(name); }

uint64_t nvn_vk_guest_call_count(const char *name)
{
    for (uint32_t i = 0; i < 64; i++)
        if (__atomic_load_n(&gc.name[i], __ATOMIC_ACQUIRE) == name)
            return atomic_load_explicit(&gc.n[i], memory_order_relaxed);
    return 0;
}

static void getter_count(const char *name)
{
    /* any thread that replays counts: a name takes the first free entry with a compare-and-swap */
    for (uint32_t i = 0; i < 64; i++) {
        const char *at = __atomic_load_n(&gc.name[i], __ATOMIC_ACQUIRE);
        if (!at && __atomic_compare_exchange_n(&gc.name[i], &at, name, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            at = name;
        if (at == name) {
            atomic_fetch_add_explicit(&gc.n[i], 1, memory_order_relaxed);
            return;
        }
    }
}

/**
 * @brief On unless RELIFT_NVN_GETTER_MEMO=0 (kept as an A/B switch): a state getter's answer kept by its inputs. The driver's getter reads only the copy
 * of the state object's bytes the layer puts on the stack and its arguments, so the same name, bytes and arguments
 * give the same results: one compare instead of a guest call.
 */
typedef struct getter_memo {
    /** @brief Held while a thread reads or writes the slot; a thread that finds it held treats the slot as a miss. */
    uint32_t busy;
    const char *name;
    uint32_t n, nargs, out_n;
    uint64_t args[8], ret;
    uint8_t blob[256];
    uint32_t out[4];
    __typeof__(((replay *)0)->fret) fret;
} getter_memo;

static bool getter_memo_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_GETTER_MEMO", &on, &is_ab);
}

int nvn_vk_getter_memo_enabled(void) { return getter_memo_on(); }

#define GETTER_MEMO_SLOTS 512u

int nvn_vk_getter(replay *r, const char *name, const void *blob, size_t n, const uint64_t *args, unsigned nargs,
                  unsigned out_n, uint32_t *out, uint64_t *ret)
{
    if (NVN_OWNER("driver getter on a range worker"))
        return RL_PENDING;
    rl_ctx *c = r->c;
    getter_count(name);
    NVN_S1_ADD(getters);
    /* One memo for every thread that replays (the replay thread, the threads that prepare its ranges, a game thread
     * replaying in place): an answer is a pure function of its key, so a hit on another thread's answer is exact. */
    static getter_memo memo[GETTER_MEMO_SLOTS];
    getter_memo *gm = NULL;
    if (getter_memo_on() && n <= 256 && nargs <= 8 && out_n <= 4) {
        /* a word at a time: the slot only picks where to compare, so any spread of the bytes will do */
        uint64_t h = (uint64_t)(uintptr_t)name * 0x9E3779B97F4A7C15ull ^ n;
        const uint8_t *bb = blob;
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            uint64_t w;
            memcpy(&w, bb + i, 8);
            h = (h ^ w) * 0x100000001b3ull;
            h ^= h >> 29;
        }
        if (i < n) {
            uint64_t w = 0;
            memcpy(&w, bb + i, n - i);
            h = (h ^ w) * 0x100000001b3ull;
            h ^= h >> 29;
        }
        for (unsigned j = 0; j < nargs; j++)
            h = (h ^ args[j]) * 0x100000001b3ull;
        h = (h ^ (h >> 33)) * 0xff51afd7ed558ccdull;
        gm = &memo[(h >> 32) & (GETTER_MEMO_SLOTS - 1)];
        if (__atomic_exchange_n(&gm->busy, 1u, __ATOMIC_ACQUIRE) == 0) {
            bool hit = gm->name == name && gm->n == n && gm->nargs == nargs && gm->out_n == out_n &&
                       !memcmp(gm->blob, blob, n) && (!nargs || !memcmp(gm->args, args, nargs * sizeof *args));
            if (hit) {
                if (out_n)
                    memcpy(out, gm->out, out_n == 1 ? 16u : 4u * out_n);
                if (ret)
                    *ret = gm->ret;
                memcpy(&r->fret, &gm->fret, sizeof r->fret);
            }
            __atomic_store_n(&gm->busy, 0u, __ATOMIC_RELEASE);
            if (hit)
                return RL_OK;
        }
    }
    uint64_t sp = c->sp, base = (sp - 512) & ~15ull;
    uint64_t b = base, o = base + 256;
    if (n > 256 || out_n > 4)
        return nvn_vk_stop(r, "%s: getter arguments too large", name);
    if (__builtin_expect(rc_cur != NULL, 0)) {
        /* A thread preparing a range runs the driver's getter on its own guest context and stack (nvn_par_ctx_init),
         * which no capture, mirror or watch tracks: the scratch bytes are its own, and nothing needs them later. A
         * getter whose address the driver's loader must give first, or scratch on a tracked page, is the replay
         * thread's: the range is replayed there. */
        if (rc_cur->no_guest)
            return nvn_vk_range_fail("a getter miss without a guest stack of the range's own");
        if (!nvn_driver_call_ready(name))
            return nvn_vk_range_fail("a getter's driver address is not known yet");
        if (nvn_track_any(b, o + 64 - b))
            return nvn_vk_range_fail("a getter's scratch is on a tracked page");
        nvn_copy(nvn_guest(r->mem), b, blob, n);
        nvn_fill(nvn_guest(r->mem), o, 0, 64);
    } else if (nvn_replay_writes_on()) {
        static const uint8_t zero[64];
        nvn_rw_seg segs[2] = { { b, n, blob }, { o, sizeof zero, zero } };
        nvn_replay_writev_at(NVN_RW_SCRATCH, nvn_capture_replay_take(), nvn_guest(r->mem), segs, 2);
    } else {
        nvn_copy(nvn_guest(r->mem), b, blob, n);
        nvn_fill(nvn_guest(r->mem), o, 0, 64);
        }
    uint64_t a[8] = { b };
    unsigned k = 1;
    for (unsigned i = 0; i < nargs && k < 8; i++)
        a[k++] = args[i];
    for (unsigned i = 0; i < out_n && k < 8; i++)
        a[k++] = o + 4u * i;
    c->sp = base;
    int rc = nvn_driver_call(c, r->mem, name, a, k, ret);
    c->sp = sp;
    if (rc != RL_OK && rc_cur) {
        /* the getter's guest code did not finish on the range's context: named by getter and pending kind */
        static struct {
            const char *name;
            int kind, rc;
            char why[112];
        } seen[64];
        static uint32_t nseen;
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
        const char *why = "a getter's guest call did not finish on the range's context";
        pthread_mutex_lock(&mu);
        uint32_t i = 0;
        while (i < nseen && (seen[i].name != name || seen[i].kind != (int)c->pend.kind || seen[i].rc != rc))
            i++;
        if (i == nseen && nseen < 64) {
            seen[i].name = name;
            seen[i].kind = (int)c->pend.kind;
            seen[i].rc = rc;
            snprintf(seen[i].why, sizeof seen[i].why, "getter %s returned %d (pending kind %d)", name, rc,
                     (int)c->pend.kind);
            nseen++;
        }
        if (i < nseen)
            why = seen[i].why;
        pthread_mutex_unlock(&mu);
        return nvn_vk_range_fail(why);
    }
    if (rc == RL_OK && out_n)
        memcpy(out, r->mem + o, out_n == 1 ? 16u : 4u * out_n);
    if (rc == RL_OK)
        memcpy(&r->fret, &c->v[0], sizeof r->fret);
    if (rc == RL_OK && gm && __atomic_exchange_n(&gm->busy, 1u, __ATOMIC_ACQUIRE) == 0) {
        gm->name = name;
        gm->n = (uint32_t)n;
        gm->nargs = nargs;
        gm->out_n = out_n;
        memcpy(gm->blob, blob, n);
        if (nargs)
            memcpy(gm->args, args, nargs * sizeof *args);
        if (out_n)
            memcpy(gm->out, out, out_n == 1 ? 16u : 4u * out_n);
        gm->ret = ret ? *ret : 0;
        memcpy(&gm->fret, &r->fret, sizeof r->fret);
        __atomic_store_n(&gm->busy, 0u, __ATOMIC_RELEASE);
    }
    return rc;
}

static int64_t now_ns(void);
static __thread bool core_left;
static __thread int64_t lock_since;

void nvn_core_leave(void)
{
    /* a thread preparing a replay range holds no guest core to give up (hos_sched_leave would release the core of
     * whatever guest thread the scheduler thinks it is) */
    if (core_left || nvn_async_on_worker() || rc_cur)
        return;
    core_left = true;
    hos_sched_leave();
}

bool nvn_core_left(void) { return core_left; }

void nvn_core_return(void)
{
    if (!core_left || nvn_async_on_worker() || rc_cur)
        return;
    core_left = false;
    int64_t t0 = nvn_gpuprof_active() ? now_ns() : 0;
    hos_sched_return();
    if (t0)
        nvn_gpuprof_span(SPAN_CORE, t0, now_ns());
}

/** @brief RELIFT_NVN_LOCK_LOG=1: who waits for the NVN lock (the calling function and whether it is the replay worker), summed and logged every 2000 waits. */
static struct {
    const char *where[48], *holder[48];
    bool worker[48], holder_worker[48];
    uint64_t n[48], ns[48];
    uint64_t total;
} lock_wait;

/** @brief Who holds the NVN lock now (the function that took it, whether on the replay worker), and what each site held it for. */
static const char *g_holder;
static bool g_holder_worker;
static struct {
    const char *where[24];
    bool worker[24];
    uint64_t n[24], ns[24], max[24];
} lock_hold;

static bool lock_log_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_LOCK_LOG");
        on = e && *e == '1';
    }
    return on != 0;
}

static void lock_wait_note(const char *where, const char *holder, bool holder_worker, int64_t ns)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_LOCK_LOG");
        on = e && *e == '1';
    }
    if (!on)
        return;
    bool w = nvn_async_on_worker();
    uint32_t i = 0;
    /* Called with the lock held by this thread afterwards, so the table needs no lock of its own. */
    while (i < 48 && lock_wait.where[i] &&
           (lock_wait.where[i] != where || lock_wait.worker[i] != w || lock_wait.holder[i] != holder ||
            lock_wait.holder_worker[i] != holder_worker))
        i++;
    if (i < 48) {
        lock_wait.where[i] = where;
        lock_wait.worker[i] = w;
        lock_wait.holder[i] = holder;
        lock_wait.holder_worker[i] = holder_worker;
        lock_wait.n[i]++;
        lock_wait.ns[i] += (uint64_t)ns;
    }
    if (++lock_wait.total % 1500 == 0) {
        for (uint32_t k = 0; k < 48 && lock_wait.where[k]; k++)
            rl_log(RL_LOG_INFO, "nvn", "lock waits: %s%s waited for %s%s: %llu waits, %.2f ms", lock_wait.where[k],
                   lock_wait.worker[k] ? " (worker)" : "", lock_wait.holder[k] ? lock_wait.holder[k] : "?",
                   lock_wait.holder_worker[k] ? " (worker)" : "", (unsigned long long)lock_wait.n[k],
                   (double)lock_wait.ns[k] / 1e6);
        for (uint32_t k = 0; k < 24 && lock_hold.where[k]; k++)
            rl_log(RL_LOG_INFO, "nvn", "lock held: %s%s %llu times, %.2f ms in all, longest %.2f ms", lock_hold.where[k],
                   lock_hold.worker[k] ? " (worker)" : "", (unsigned long long)lock_hold.n[k], (double)lock_hold.ns[k] / 1e6,
                   (double)lock_hold.max[k] / 1e6);
        memset(&lock_wait, 0, sizeof lock_wait);
        memset(&lock_hold, 0, sizeof lock_hold);
    }
}

static _Atomic uint64_t g_lock_ns;

/** @brief Whether this thread holds the NVN lock now (taken by nvn_lock_at, nvn_present_lock or a sync retire). */
static __thread bool t_lock_held;

static bool lock_held_here(void) { return t_lock_held; }

bool nvn_vk_lock_held(void) { return t_lock_held; }

/** @brief One host image as images_report groups them: its pool, storage address and device memory. */
typedef struct img_row {
    uint64_t pool, storage, bytes, size, made, used;
} img_row;

static int img_row_order(const void *a, const void *b)
{
    const img_row *x = a, *y = b;
    if (x->pool != y->pool)
        return x->pool < y->pool ? -1 : 1;
    if (x->storage != y->storage)
        return x->storage < y->storage ? -1 : 1;
    return x->bytes > y->bytes ? -1 : x->bytes < y->bytes ? 1 : 0;
}

/**
 * @brief Logs the device memory the host images hold, in all and for the three memory pools whose images hold the
 * most: images, storage addresses they cover, and the bytes of images that share a storage address with a larger one
 * (each such image has memory of its own, so a pool whose storage the game places many textures over costs the sum
 * of those textures, not its own size). Per pool also the guest bytes the images' storage covers (overlaps counted
 * once), the device memory of images whose storage a later-made image overlaps (the game reused the memory), and of
 * images no lookup took in the last REPORT_IDLE_PRESENTS presents.
 */
/** @brief An image no lookup took in this many presents counts as idle in images_report. */
#define REPORT_IDLE_PRESENTS 600u

static void images_report(void)
{
    bool take = !lock_held_here();
    if (take)
        nvn_lock();
    uint32_t n = g.nimages;
    img_row *rows = n ? malloc((size_t)n * sizeof *rows) : NULL;
    uint32_t k = 0;
    for (uint32_t i = 0; rows && i < n; i++)
        if (g.images[i])
            rows[k++] = (img_row){ g.images[i]->d.pool, g.images[i]->storage, g.images[i]->memory_size,
                                   g.images[i]->d.size, g.images[i]->made_present, g.images[i]->used_present };
    uint64_t now = g.presents;
    uint64_t live = image_bytes_live, sys = image_bytes_sysmem, cached = reusable_bytes;
    uint32_t retired = g.nretired, cached_images = nreusable;
    if (take)
        nvn_unlock();
    if (!rows && n)
        return;
    qsort(rows, k, sizeof *rows, img_row_order);
    struct {
        uint64_t pool, bytes, shared, covered, overlapped, idle, end;
        uint32_t images, addresses;
    } top[3] = { { 0 } }, cur = { 0 };
    for (uint32_t i = 0; i <= k; i++) {
        if (i == k || (i && rows[i].pool != rows[i - 1].pool)) {
            for (uint32_t t = 0; t < 3; t++)
                if (cur.bytes > top[t].bytes) {
                    for (uint32_t s = 2; s > t; s--)
                        top[s] = top[s - 1];
                    top[t] = cur;
                    break;
                }
            if (i == k)
                break;
            memset(&cur, 0, sizeof cur);
        }
        cur.pool = rows[i].pool;
        cur.images++;
        cur.bytes += rows[i].bytes;
        uint64_t lo = rows[i].storage, hi = rows[i].storage + rows[i].size;
        if (hi > cur.end) {
            cur.covered += hi - (lo > cur.end ? lo : cur.end);
            cur.end = hi;
        }
        if (now - rows[i].used >= REPORT_IDLE_PRESENTS)
            cur.idle += rows[i].bytes;
        /* Rows are by storage: an image overlapped by one made later is found among the rows that start inside it. */
        for (uint32_t j = i + 1; j < k && rows[j].pool == rows[i].pool && rows[j].storage < hi; j++)
            if (rows[j].made > rows[i].made) {
                cur.overlapped += rows[i].bytes;
                break;
            }
        for (uint32_t j = i; j-- > 0 && rows[j].pool == rows[i].pool;)
            if (rows[j].storage + rows[j].size > lo && rows[j].made > rows[i].made) {
                cur.overlapped += rows[i].bytes;
                break;
            } else if (rows[j].storage + (1ull << 31) < lo) {
                break;
            }
        if (i && rows[i].pool == rows[i - 1].pool && rows[i].storage == rows[i - 1].storage)
            cur.shared += rows[i].bytes;
        else
            cur.addresses++;
    }
    free(rows);
    char by_pool[900] = "";
    size_t used = 0;
    for (uint32_t t = 0; t < 3 && top[t].images && used < sizeof by_pool; t++)
        used += (size_t)snprintf(by_pool + used, sizeof by_pool - used,
                                 "%spool 0x%llx: %u images over %u addresses, %.1f MiB (%.1f MiB sharing an address) "
                                 "over %.1f MiB of storage, %.1f MiB overlapped by a newer image, %.1f MiB idle",
                                 t ? "; " : "", (unsigned long long)top[t].pool, top[t].images, top[t].addresses,
                                 (double)top[t].bytes / 1048576.0, (double)top[t].shared / 1048576.0,
                                 (double)top[t].covered / 1048576.0, (double)top[t].overlapped / 1048576.0,
                                 (double)top[t].idle / 1048576.0);
    rl_log(RL_LOG_INFO, "nvn",
           "host images: %u holding %.1f MiB of device memory, %.1f MiB of it in system memory (%llu moved to the device, "
           "%.1f MiB; %llu decoded ASTC moved back to system memory, %.1f MiB; %u retired, waiting to be freed; %llu "
           "superseded by a newer image over their storage so far, %.1f MiB; %llu ASTC images made by a copy of an identical "
           "decoded one, %.1f MiB); reuse cache: %u images, %.1f MiB; %s",
           k, (double)live / 1048576.0, (double)sys / 1048576.0, (unsigned long long)moved_images,
           (double)moved_bytes / 1048576.0, (unsigned long long)demoted_images, (double)demoted_bytes / 1048576.0, retired, (unsigned long long)superseded_images,
           (double)superseded_bytes / 1048576.0, (unsigned long long)astc_reused_images,
           (double)astc_reused_bytes / 1048576.0, cached_images, (double)cached / 1048576.0, by_pool);
}

static void lock_waited(int64_t ns);

/** @brief With g.lock just taken: waits while a fence wait let it go (RELIFT_NVN_LOCK_POLL), until its thread has it again. */
static void lp_wait_off(void)
{
    if (!lp.on)
        return;
    nvn_core_leave();
    while (lp.on)
        pthread_cond_wait(&lp.cv, &g.lock);
}

/**
 * @brief RELIFT_NVN_LOCK_POLL: takes g.lock for a run or pump. True when a fence wait let it go: the caller only
 * queues (in the waiter's replay context) and lets go with lp_release. False with the lock taken as nvn_lock_at takes
 * it, or not tried at all with the setting off.
 */
static bool lp_take(const char *where)
{
    if (!lock_poll_on())
        return false;
    if (pthread_mutex_trylock(&g.lock) != 0) {
        nvn_core_leave();
        int64_t t0 = now_ns();
        pthread_mutex_lock(&g.lock);
        atomic_fetch_add_explicit(&g_lock_ns, (uint64_t)(now_ns() - t0), memory_order_relaxed);
        lock_waited(now_ns() - t0);
    }
    if (lp.on) {
        t_lock_held = true;
        lp.deferred++;
        return true;
    }
    pthread_mutex_unlock(&g.lock);
    nvn_lock_at(where);
    return false;
}

static void lp_release(void)
{
    t_lock_held = false;
    pthread_mutex_unlock(&g.lock);
    nvn_core_return();
}

int nvn_vk_lock_poll_try(void)
{
    if (!lp_take("nvn_vk_lock_poll_try"))
        return (nvn_unlock(), 0);
    lp_release();
    return 1;
}

void nvn_vk_lock_poll_force(int on) { lock_poll_cache = on; }

void nvn_vk_lock_poll_counts(uint64_t *drops, uint64_t *deferred)
{
    *drops = lp.drops;
    *deferred = lp.deferred;
}

/** @brief NVN lock waits and device waits made holding it, by thread kind ([0] game, [1] replay worker / render thread). */
static struct {
    _Atomic uint64_t wait_n[2], wait_ns[2], dev_n[2], dev_ns[2];
    /** @brief Device waits game threads made holding the lock since the start: never cleared (the test hook). */
    _Atomic uint64_t game_dev_total;
} lks;

/** @brief Device waits game threads made holding the NVN lock, by where they took it (nvn_vk_game_dev_sites). */
#define GAME_DEV_SITES 24
static struct {
    const char *where[GAME_DEV_SITES];
    uint64_t n[GAME_DEV_SITES], ns[GAME_DEV_SITES];
} game_dev;

static void lock_waited(int64_t ns)
{
    int k = nvn_async_on_worker();
    if (NVN_ATTR_ON() && k)
        nvn_attr_span_ending_now(NVN_ATTR_LOCK, ns);
    atomic_fetch_add_explicit(&lks.wait_n[k], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&lks.wait_ns[k], (uint64_t)(ns > 0 ? ns : 0), memory_order_relaxed);
}

/** @brief Notes a device wait of ns made by this thread, counted when it holds the NVN lock. */
static void dev_waited(int64_t ns)
{
    if (!t_lock_held)
        return;
    int k = nvn_async_on_worker();
    atomic_fetch_add_explicit(&lks.dev_n[k], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&lks.dev_ns[k], (uint64_t)(ns > 0 ? ns : 0), memory_order_relaxed);
    if (!k) {
        atomic_fetch_add_explicit(&lks.game_dev_total, 1, memory_order_relaxed);
        /* This thread holds the lock, so g_holder names where it took it, and the table needs no lock of its own. */
        const char *at = __atomic_load_n(&g_holder, __ATOMIC_RELAXED);
        uint32_t i = 0;
        while (i < GAME_DEV_SITES && game_dev.where[i] && game_dev.where[i] != at)
            i++;
        if (i < GAME_DEV_SITES) {
            game_dev.where[i] = at;
            game_dev.n[i]++;
            game_dev.ns[i] += (uint64_t)(ns > 0 ? ns : 0);
        }
    }
}

void nvn_vk_game_dev_sites(char *out, size_t size, double frames)
{
    size_t o = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < GAME_DEV_SITES && game_dev.where[i] && o + 80 < size; i++) {
        if (!game_dev.n[i])
            continue;
        o += (size_t)snprintf(out + o, size - o, "%s%s %.1f (%.2f ms)", o ? ", " : "", game_dev.where[i],
                              (double)game_dev.n[i] / frames, (double)game_dev.ns[i] / 1e6 / frames);
        game_dev.n[i] = 0;
        game_dev.ns[i] = 0;
    }
    /* RELIFT_NVN_LOCK_POLL: the fence waits made with the lock let go, and the runs and pumps queued meanwhile. */
    static uint64_t drops_was, ns_was, deferred_was;
    if (lp.drops != drops_was && o + 120 < size)
        snprintf(out + o, size - o, "%swith the lock let go %.1f (%.2f ms), %.1f runs or pumps queued meanwhile",
                 o ? "; " : "", (double)(lp.drops - drops_was) / frames, (double)(lp.drop_ns - ns_was) / 1e6 / frames,
                 (double)(lp.deferred - deferred_was) / frames);
    drops_was = lp.drops;
    ns_was = lp.drop_ns;
    deferred_was = lp.deferred;
}

void nvn_vk_lock_stats_take(nvn_vk_lock_stats *out)
{
    for (int k = 0; k < 2; k++) {
        out->wait_n[k] = atomic_exchange_explicit(&lks.wait_n[k], 0, memory_order_relaxed);
        out->wait_ns[k] = atomic_exchange_explicit(&lks.wait_ns[k], 0, memory_order_relaxed);
        out->dev_n[k] = atomic_exchange_explicit(&lks.dev_n[k], 0, memory_order_relaxed);
        out->dev_ns[k] = atomic_exchange_explicit(&lks.dev_ns[k], 0, memory_order_relaxed);
    }
}

uint64_t nvn_vk_game_lock_device_waits(void) { return atomic_load_explicit(&lks.game_dev_total, memory_order_relaxed); }

/** @brief RELIFT_NVN_WORKER_LOCK=narrow (default off): nvnSyncWait waits on its batch's timeline value without the NVN lock, and the replay retires finished batches at command boundaries. */
bool nvn_vk_worker_lock_narrow(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_WORKER_LOCK");
        on = e && !strcmp(e, "narrow");
    }
    return on != 0;
}

/** @brief The highest sequence number a lock-free SyncWait wants retired, and the condition the worker wakes it with. */
static uint64_t g_want_retire;
static pthread_mutex_t retire_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t retire_cv = PTHREAD_COND_INITIALIZER;

static uint64_t reap_reached_now(void);
static int64_t reaped_at(uint64_t v);

void nvn_vk_retire_poll(void)
{
    uint64_t want = __atomic_load_n(&g_want_retire, __ATOMIC_ACQUIRE);
    if (!want || nvn_vk_seq_met(want))
        return;
    uint64_t sig = __atomic_load_n(&seq_signal[want % SEQ_RING], __ATOMIC_ACQUIRE);
    if (sig && reap_reached_now() < sig)
        return;
    /* The batch is done on the device: waiting for its fence does not block. Called with the lock RC()->held. */
    const char *site = nvn_wait_site;
    nvn_wait_site = "nvn_vk_retire_poll";
    wait_through(want);
    settle_chain(want);
    nvn_wait_site = site;
    pthread_mutex_lock(&retire_mu);
    pthread_cond_broadcast(&retire_cv);
    pthread_mutex_unlock(&retire_mu);
}

/**
 * @brief A replay parked for a present (nvn_vk_replay_yield): the replay keeps its place, the lock is the present's, and
 * any other taker waits on park_cv until the replay goes on. present_want counts presents waiting to take the lock.
 */
static struct {
    pthread_cond_t cv;
    bool parked, active;
    uint32_t want;
    uint64_t yields;
} park = { .cv = PTHREAD_COND_INITIALIZER };

bool nvn_vk_sync_retire(uint64_t seq)
{
    if (nvn_vk_seq_met(seq))
        return true;
    uint64_t sub = nvn_vk_submitted();
    if (seq > sub || sub - seq >= SEQ_RING - 8 || !g.timeline_ok)
        return false;
    uint64_t sig = __atomic_load_n(&seq_signal[seq % SEQ_RING], __ATOMIC_ACQUIRE);
    if (!sig)
        return false;
    /* The device finishing is waited for with no lock; then the batch is retired (its guest-memory effects applied) by whichever thread holds the lock first: this one when the replay is idle, else the replay at its next command boundary. */
    reaped_at(sig);
    for (;;) {
        if (nvn_vk_seq_met(seq))
            return true;
        uint64_t w = __atomic_load_n(&g_want_retire, __ATOMIC_RELAXED);
        while (w < seq && !__atomic_compare_exchange_n(&g_want_retire, &w, seq, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            ;
        bool got = pthread_mutex_trylock(&g.lock) == 0;
        if (got && (park.parked || lp.on)) {
            pthread_mutex_unlock(&g.lock);
        } else if (got) {
            t_lock_held = true;
            __atomic_store_n(&g_holder, "nvn_vk_sync_retire", __ATOMIC_RELAXED);
            __atomic_store_n(&g_holder_worker, nvn_async_on_worker(), __ATOMIC_RELAXED);
            lock_since = now_ns();
            wait_through(seq);
            settle_chain(seq);
            nvn_unlock();
            return true;
        }
        pthread_mutex_lock(&retire_mu);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 100000;
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000;
        }
        if (seq > nvn_vk_finished())
            pthread_cond_timedwait(&retire_cv, &retire_mu, &ts);
        pthread_mutex_unlock(&retire_mu);
    }
}


/** @brief RELIFT_NVN_PRESENT_YIELD=0: a present takes the lock like any caller (waits for the whole replay and settles). */
static bool present_yield_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_PRESENT_YIELD");
        on = !(e && *e == '0');
    }
    return on;
}

/** @brief With g.lock just taken by a caller that is not a present: waits while a replay is parked for one. */
static void wait_unparked(void)
{
    while (park.parked)
        pthread_cond_wait(&park.cv, &g.lock);
}

void nvn_vk_replay_yield(void)
{
    if (!__atomic_load_n(&park.want, __ATOMIC_ACQUIRE) || park.parked)
        return;
    /* Between two commands: what the replay recorded is in the open batch, and a present appends after it (closing an
     * open pass as an upload does), so the frame it shows has every command recorded before it. */
    cs_guest_handoff();
    nvn_core_leave();
    park.parked = true;
    park.yields++;
    while (__atomic_load_n(&park.want, __ATOMIC_ACQUIRE) || park.active)
        pthread_cond_wait(&park.cv, &g.lock);
    park.parked = false;
    pthread_cond_broadcast(&park.cv);
}

uint64_t nvn_vk_present_yields(void) { return park.yields; }

void nvn_present_lock(void)
{
    if (!present_yield_on()) {
        nvn_lock_at("nvn_present");
        return;
    }
    __atomic_fetch_add(&park.want, 1, __ATOMIC_ACQ_REL);
    if (pthread_mutex_trylock(&g.lock) != 0) {
        nvn_core_leave();
        int64_t t0 = now_ns();
        pthread_mutex_lock(&g.lock);
        nvn_gpuprof_span(SPAN_LOCK, t0, now_ns());
        atomic_fetch_add_explicit(&g_lock_ns, (uint64_t)(now_ns() - t0), memory_order_relaxed);
        lock_waited(now_ns() - t0);
    }
    t_lock_held = true;
    lp_wait_off();
    /* Another present may hold it parked-for: wait for that one, never for the replay. */
    if (park.active)
        nvn_core_leave();
    while (park.active)
        pthread_cond_wait(&park.cv, &g.lock);
    __atomic_fetch_sub(&park.want, 1, __ATOMIC_ACQ_REL);
    park.active = true;
    __atomic_store_n(&g_holder, "nvn_present", __ATOMIC_RELAXED);
    __atomic_store_n(&g_holder_worker, false, __ATOMIC_RELAXED);
    lock_since = now_ns();
    /* No settle of the writers: a present reads no guest memory on the CPU (a capture's readback waits for itself). */
}

void nvn_present_unlock(void)
{
    if (!present_yield_on()) {
        nvn_unlock();
        return;
    }
    park.active = false;
    pthread_cond_broadcast(&park.cv);
    nvn_unlock();
}

void nvn_lock_at(const char *where)
{
    if (pthread_mutex_trylock(&g.lock) != 0) {
        const char *holder = __atomic_load_n(&g_holder, __ATOMIC_RELAXED);
        bool holder_worker = __atomic_load_n(&g_holder_worker, __ATOMIC_RELAXED);
        nvn_core_leave();
        int64_t t0 = now_ns();
        pthread_mutex_lock(&g.lock);
        nvn_gpuprof_span(SPAN_LOCK, t0, now_ns());
        atomic_fetch_add_explicit(&g_lock_ns, (uint64_t)(now_ns() - t0), memory_order_relaxed);
        lock_wait_note(where, holder, holder_worker, now_ns() - t0);
        lock_waited(now_ns() - t0);
    }
    t_lock_held = true;
    lp_wait_off();
    if (park.parked) {
        nvn_core_leave();
        wait_unparked();
    }
    __atomic_store_n(&g_holder, where, __ATOMIC_RELAXED);
    __atomic_store_n(&g_holder_worker, nvn_async_on_worker(), __ATOMIC_RELAXED);
    lock_since = now_ns();
    nvn_watch_internal(true);
    nvn_wait_site = "nvn_lock: a batch in flight may write guest memory anywhere";
    /* With the render thread, a game thread under the lock reads no guest memory a batch writes without
     * nvn_vk_reading_guest, which waits for a write-anywhere batch itself (writes_into): only the replay settles here.
     * The game threads' settles held them 9 ms a frame behind batches they never read (bk-none: 40 -> 31 ms). */
    if (nvn_render_thread_on() && !nvn_async_on_worker())
        return;
    settle_writers();
}

void nvn_unlock(void)
{
    cs_guest_handoff();
    int64_t held = now_ns() - lock_since;
    const char *slow = !core_left && held > HOLD_WARN_NS ? g_holder : NULL;
    nvn_watch_internal(false);
    if (lock_log_on()) {
        const char *h = g_holder;
        bool hw = g_holder_worker;
        uint32_t i = 0;
        while (i < 24 && lock_hold.where[i] && (lock_hold.where[i] != h || lock_hold.worker[i] != hw))
            i++;
        if (i < 24) {
            lock_hold.where[i] = h;
            lock_hold.worker[i] = hw;
            lock_hold.n[i]++;
            lock_hold.ns[i] += (uint64_t)held;
            if ((uint64_t)held > lock_hold.max[i])
                lock_hold.max[i] = (uint64_t)held;
        }
    }
    t_lock_held = false;
    pthread_mutex_unlock(&g.lock);
    nvn_core_return();
    if (slow) {
        if (nvn_async_on_worker())
            rl_log(RL_LOG_WARN, "nvn", "the render worker held the NVN lock for %lld ms in %s",
                   (long long)(held / 1000000), slow);
        else
            rl_log(RL_LOG_WARN, "nvn", "a guest thread held its core for %lld ms inside the NVN layer in %s",
                   (long long)(held / 1000000), slow);
    }
}

/** @brief A submitted command set being replayed: its replay state and the syncs its fences signal when it finishes. */
typedef struct vk_run {
    replay r;
    nvn_deferred_snap deferred;
    /**
     * @brief The submitted set the run holds (NULL for a queue sync), released when the run finishes. r.s is not it:
     * the replay points r.s at the set of the command it runs, which is a called set's inside a CALL_COMMAND.
     */
    const nvn_cmdset *held;
    /** @brief The one command of a run nvn_vk_queue_sync makes (a queue's fence or wait sync). */
    nvn_cmd own;
    /** @brief The run's items (the scheduler's), for a replay range's look-ahead (par_try). */
    const nvn_sched_item *items;
    uint32_t nitems;
    /* A scheduler item can survive a failed pump. Conversely a new run can
     * reuse a finished run's address. Publication belongs to this run only. */
    uint32_t skip_to;
    bool join_failed;
} vk_run;

static nvn_sched sched;
static _Atomic bool queue_runs_parked;
static _Atomic uint64_t present_barriers;

uint64_t nvn_vk_present_barriers(void) { return atomic_load(&present_barriers); }

static const rl_ctx *g_exec_ctx;

const rl_ctx *nvn_vk_exec_ctx(void) { return g_exec_ctx; }

/**
 * @brief RELIFT_NVN_OP_TIMES=1: replay time of each command op, without the device waits inside it, and its count,
 * logged per present with the GPU profile (the replay split by kind of command).
 */
static struct {
    int on;
    uint64_t n[NVN_CMD_COUNT + 1], ns[NVN_CMD_COUNT + 1], wait[NVN_CMD_COUNT + 1];
} opt = { .on = -1 };

static bool op_times_on(void)
{
    if (opt.on < 0) {
        const char *e = getenv("RELIFT_NVN_OP_TIMES");
        opt.on = e && *e == '1';
    }
    return opt.on;
}

void nvn_vk_op_times_report(double frames)
{
    if (!op_times_on() || frames <= 0)
        return;
    double all = 0, allw = 0, alln = 0;
    for (uint32_t i = 0; i <= NVN_CMD_COUNT; i++) {
        all += (double)opt.ns[i];
        allw += (double)opt.wait[i];
        alln += (double)opt.n[i];
    }
    rl_log(RL_LOG_INFO, "nvn", "op times per present: %.0f commands, %.2f ms without the waits, %.2f ms waiting", alln / frames,
           all / 1e6 / frames, allw / 1e6 / frames);
    for (uint32_t k = 0; k < 24; k++) {
        uint32_t b = UINT32_MAX;
        for (uint32_t i = 0; i <= NVN_CMD_COUNT; i++)
            if (opt.n[i] && (b == UINT32_MAX || opt.ns[i] > opt.ns[b]))
                b = i;
        if (b == UINT32_MAX)
            break;
        rl_log(RL_LOG_INFO, "nvn", "op times per present: %-34s %7.1f x %6.2f us = %6.2f ms, %.2f ms waiting",
               b == NVN_CMD_COUNT ? "(driver procs)" : nvn_cmd_name(b), (double)opt.n[b] / frames,
               (double)opt.ns[b] / 1e3 / (double)opt.n[b], (double)opt.ns[b] / 1e6 / frames, (double)opt.wait[b] / 1e6 / frames);
        opt.n[b] = 0;
    }
    memset(opt.n, 0, sizeof opt.n);
    memset(opt.ns, 0, sizeof opt.ns);
    memset(opt.wait, 0, sizeof opt.wait);
}

static int sched_exec_body(void *user, const nvn_cmd *e, const nvn_cmdset *s);

static bool split_any_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_SPLIT_ANY");
        on = !(e && *e == '0');
    }
    return on;
}


/*
 * Replay ranges (parallel replay preparation, the canonical range policy). A range is a run of commands of one
 * queue's command set that holds only draws, binds and state stores, uniform buffer updates, barriers, buffer clears
 * and counter resets and reports; anything else (render targets, image clears and copies, buffer copies, dispatches,
 * events and syncs, labels, DLSS, an unknown command), a submit inside a command, a stop, or the scheduler moving to
 * another run or past an event item ends it. At a range's start the replay is put in a state that does not depend on
 * what came before it inside the batch: the dynamic-state and bind dedupe forget what they hold, the barrier dedupe
 * starts again, a barrier owed after uniform updates is paid, the open counter query pair is closed, and the memos
 * whose hit changes the recorded calls (g.memo_gen) start empty. So a range's calls depend only on the range and the
 * replay state the owner hands it, which is what lets another thread prepare it.
 */
static struct {
    bool in;
    const void *user;
    uint32_t pos;
    /** @brief Ranges started, and the commands and draws inside them, since the last per-present line. */
    uint64_t ranges, cmds, draws;
    /** @brief The arena offset and submit count at the range's start; arena bytes ranges used, and the most one used. */
    uint64_t arena_at, flushes_at, arena_bytes, arena_max;
    /** @brief Padding bytes range starts added to align the arena, and ranges a submit cut (an arena, set or slot
     * overflow inside a range). */
    uint64_t pad, cut;
    /** @brief Ranges whose counters would keep them off a worker, by why (NVN_CC_*), and their draws. */
    uint64_t cc[NVN_CC_FAIL_KINDS], cc_draws, draws_at;
    /** @brief The range's hazards so far (bits 1 << NVN_HZ_*); ranges and draws with each, and with none. */
    uint32_t hz;
    uint64_t hz_ranges[NVN_HZ_KINDS], hz_draws[NVN_HZ_KINDS], clean_ranges, clean_draws;
} rng;

uint64_t nvn_vk_range_arena_base(void) { return rc_cur ? 0 : rng.in ? rng.arena_at : 0; }

void nvn_vk_range_hazard(uint32_t kind)
{
    if (rng.in && !rc_cur && kind < NVN_HZ_KINDS)
        rng.hz |= 1u << kind;
}


/** @brief Whether op ends a replay range (it runs outside any range). */
static bool range_ender(uint32_t op)
{
    /* worked out once per op from its name and kind: 1 inside, 2 ender */
    static uint8_t memo[NVN_CMD_COUNT];
    if (op >= NVN_CMD_COUNT)
        return true;
    if (!memo[op]) {
        bool ends;
        switch (op) {
        case NVN_CMD_UPDATE_UNIFORM_BUFFER:
        case NVN_CMD_BARRIER:
        case NVN_CMD_CLEAR_BUFFER:
        case NVN_CMD_REPORT_COUNTER:
        case NVN_CMD_RESET_COUNTER:
            ends = false;
            break;
        case NVN_CMD_SET_RENDER_TARGETS:
        case NVN_CMD_DEBUG:
        case NVN_CMD_EVALUATE_DLSS:
        case NVN_CMD_CUDA_LAUNCH:
        case NVN_CMD_WAIT_EVENT:
        case NVN_CMD_SIGNAL_EVENT:
        case NVN_CMD_WAIT_SYNC:
        case NVN_CMD_FENCE_SYNC:
        case NVN_CMD_COPY_BUFFER_TO_BUFFER:
        case NVN_CMD_RESOLVE_DEPTH_BUFFER:
        case NVN_CMD_DRAW_TEXTURE:
        case NVN_CMD_RESTORE_ZCULL_DATA:
        case NVN_CMD_SAVE_ZCULL_DATA:
            ends = true;
            break;
        default: {
            uint32_t k = kind_of(op);
            const char *nm = nvn_cmd_name(op);
            ends = k == KIND_COPY || k == KIND_BARRIER || k == KIND_QUERY || (nm && strstr(nm, "Dispatch"));
            break;
        }
        }
        memo[op] = ends ? 2 : 1;
    }
    return memo[op] == 2;
}

/**
 * @brief A chunk split the pump asked for inside a replay range, made at the range's end instead (with the flush count
 * when it was asked: a submit since then made it moot). A range then holds its whole run of commands, so it can be
 * prepared elsewhere; the batch's commands are the same, only where one batch ends and the next begins moves.
 */
static struct {
    bool owed;
    uint64_t flushes;
    /** @brief Since the last report, and since the start. */
    uint64_t deferred, made, deferred_all, made_all;
} chunk_defer;

static void range_end(void)
{
    if (!rng.in)
        return;
    rng.in = false;
    g.memo_gen++;
    uint32_t why = nvn_counters_range_take();
    for (uint32_t i = 0; i < NVN_CC_FAIL_KINDS; i++)
        rng.cc[i] += why >> i & 1u;
    if (why) {
        rng.cc_draws += rng.draws - rng.draws_at;
        rng.hz |= 1u << NVN_HZ_COUNTERS;
    }
    if (g.flushes != rng.flushes_at)
        rng.hz |= 1u << NVN_HZ_CUT;
    uint64_t nd = rng.draws - rng.draws_at;
    for (uint32_t i = 0; i < NVN_HZ_KINDS; i++)
        if (rng.hz >> i & 1u) {
            rng.hz_ranges[i]++;
            rng.hz_draws[i] += nd;
        }
    if (!rng.hz) {
        rng.clean_ranges++;
        rng.clean_draws += nd;
    }
    rng.hz = 0;
    if (g.flushes == rng.flushes_at && g.arena_used >= rng.arena_at) {
        uint64_t used = g.arena_used - rng.arena_at;
        rng.arena_bytes += used;
        if (used > rng.arena_max)
            rng.arena_max = used;
    } else if (g.flushes != rng.flushes_at) {
        rng.cut++;
    }
}

/** @brief Aligns the arena's next upload for a range's start (no submit: only padding up to RANGE_ALIGN). */
static void range_align(void)
{
    uint64_t at = (g.arena_used + RANGE_ALIGN - 1) / RANGE_ALIGN * RANGE_ALIGN;
    rng.pad += at - g.arena_used;
    g.arena_used = at < g.arena.size ? at : g.arena.size;
}

bool nvn_vk_rctx_arena_fits(const nvn_rctx *c)
{
    uint64_t base = (g.arena_used + RANGE_ALIGN - 1) / RANGE_ALIGN * RANGE_ALIGN;
    return c->slot == g.slot && base + c->arena.used <= g.arena.size && arena_tracking() == c->arena.tracking;
}

static bool arena_prepare(nvn_rctx *c, nvn_rec_seg *seg, uint64_t *base)
{
    *base = (g.arena_used + RANGE_ALIGN - 1) / RANGE_ALIGN * RANGE_ALIGN;
    return nvn_vk_rctx_arena_fits(c) && nvn_rec_seg_rebase_buffer(seg, NVN_VK_VARENA, g.arena.buf, *base);
}

static void arena_publish(nvn_rctx *c, uint64_t base)
{
    __typeof__(c->arena) *a = &c->arena;
    rng.pad += base - g.arena_used;
    bool track = a->tracking;
    for (uint32_t i = 0; i < a->nspan; i++) {
        uint64_t at = base + a->span[i].off, n = a->span[i].n, total = a->span[i].total;
        memcpy(g.arena.map + at, a->buf + a->span[i].off, n);
        if (total > n) {
            if (track) {
                nvn_arena_mark(az.dirty, at, n);
                nvn_arena_zero(az.dirty, g.arena.map, at + n, at + total);
            } else {
                memset(g.arena.map + at + n, 0, total - n);
            }
        } else if (az.dirty) {
            nvn_arena_mark(az.dirty, at, n);
        }
    }
    g.arena_used = base + a->used;
}

bool nvn_vk_rctx_join_arena(nvn_rctx *c, nvn_rec_seg *seg)
{
    uint64_t base;
    if (!arena_prepare(c, seg, &base))
        return false;
    arena_publish(c, base);
    for (uint32_t i = 0; i < c->arena.nspan; i++)
        rl_gpumem_count(RL_GPUMEM_UPLOAD_BYTES, c->arena.span[i].n);
    return true;
}

static bool range_start(replay *r)
{
    (void)r;
    if (g_recording)
        range_align();
    rng.in = true;
    rng.hz = 0;
    rng.ranges++;
    rng.draws_at = rng.draws;
    (void)nvn_counters_range_take();
    rng.arena_at = g.arena_used;
    rng.flushes_at = g.flushes;
    g.memo_gen++;
    nvn_dyn_reset();
    RC()->bar_cb = NULL;
    if (g_recording) {
        ubo_pay();
        nvn_counters_close_query();
    }
    return true;
}

/**
 * @brief Before command e of run user at pos: ends the range it cannot belong to, and starts one it begins; false when
 * the device failed a submit the range's start made.
 */
static bool range_before(void *user, uint32_t pos, const nvn_cmd *e)
{
    if (rng.in && (user != rng.user || pos != rng.pos + 1))
        range_end();
    rng.user = user;
    rng.pos = pos;
    if (range_ender(e->op)) {
        range_end();
        return true;
    }
    if (!rng.in && !range_start(&((vk_run *)user)->r))
        return false;
    rng.cmds++;
    if (kind_of(e->op) == KIND_DRAW)
        rng.draws++;
    return true;
}

/** @brief After a command: a submit inside it or a stop ends its range; so does an ender (already out). */
static void range_after(int rc, uint64_t flushes_before)
{
    if (rc != RL_OK || g.flushes != flushes_before)
        range_end();
}

/** @brief Every 300 presents: ranges per present and their commands and draws. */
static void range_report(uint64_t presents)
{
    if (presents % 300 || !rng.ranges)
        return;
    rl_log(RL_LOG_INFO, "nvn",
           "replay ranges per present: %.1f, holding %.0f commands and %.0f draws; %.0f KiB of arena uploads, at most "
           "%.0f KiB in one range, %.1f KiB of alignment padding; %.2f ranges cut by a submit",
           (double)rng.ranges / 300, (double)rng.cmds / 300, (double)rng.draws / 300,
           (double)rng.arena_bytes / 300 / 1024, (double)rng.arena_max / 1024, (double)rng.pad / 300 / 1024,
           (double)rng.cut / 300);
    rl_log(RL_LOG_INFO, "nvn",
           "replay ranges per present whose counters keep them on the replay thread: %.1f wait for the device, %.1f "
           "write a report at once, %.1f need a pool made, %.1f find no room; %.0f draws in them",
           (double)rng.cc[NVN_CC_WAIT] / 300, (double)rng.cc[NVN_CC_REPORT] / 300, (double)rng.cc[NVN_CC_POOL] / 300,
           (double)rng.cc[NVN_CC_ROOM] / 300, (double)rng.cc_draws / 300);
    rl_log(RL_LOG_INFO, "nvn",
           "replay ranges per present a worker could prepare: %.1f with %.0f draws; kept on the replay thread (ranges, "
           "draws) by a submit inside %.1f %.0f, a guest read the device writes %.1f %.0f, texture slots taken %.1f "
           "%.0f, an image made or uploaded %.1f %.0f, a pipeline made %.1f %.0f, mirrors %.1f %.0f, counters %.1f %.0f",
           (double)rng.clean_ranges / 300, (double)rng.clean_draws / 300, (double)rng.hz_ranges[NVN_HZ_CUT] / 300,
           (double)rng.hz_draws[NVN_HZ_CUT] / 300, (double)rng.hz_ranges[NVN_HZ_READ] / 300,
           (double)rng.hz_draws[NVN_HZ_READ] / 300, (double)rng.hz_ranges[NVN_HZ_SLOT] / 300,
           (double)rng.hz_draws[NVN_HZ_SLOT] / 300, (double)rng.hz_ranges[NVN_HZ_IMAGE] / 300,
           (double)rng.hz_draws[NVN_HZ_IMAGE] / 300, (double)rng.hz_ranges[NVN_HZ_PIPELINE] / 300,
           (double)rng.hz_draws[NVN_HZ_PIPELINE] / 300, (double)rng.hz_ranges[NVN_HZ_MIRROR] / 300,
           (double)rng.hz_draws[NVN_HZ_MIRROR] / 300, (double)rng.hz_ranges[NVN_HZ_COUNTERS] / 300,
           (double)rng.hz_draws[NVN_HZ_COUNTERS] / 300);
    memset(rng.hz_ranges, 0, sizeof rng.hz_ranges);
    memset(rng.hz_draws, 0, sizeof rng.hz_draws);
    rng.clean_ranges = rng.clean_draws = 0;
    memset(rng.cc, 0, sizeof rng.cc);
    rng.cc_draws = 0;
    rl_log(RL_LOG_INFO, "nvn", "chunk splits per present moved to a replay range's end: %.1f asked inside a range, %.1f made at its end",
           (double)chunk_defer.deferred / 300, (double)chunk_defer.made / 300);
    chunk_defer.deferred = chunk_defer.made = 0;
    rng.ranges = rng.cmds = rng.draws = rng.arena_bytes = rng.arena_max = rng.pad = rng.cut = 0;
    rng.draws_at = 0;
}

static int sched_exec_ranged(void *user, const nvn_cmd *e, const nvn_cmdset *s);


/** @brief The pump's chunk split: made now outside a range, owed to the range's end inside one. */
static bool chunk_split_or_owe(replay *r)
{
    if (rng.in) {
        if (!chunk_defer.owed) {
            chunk_defer.owed = true;
            chunk_defer.flushes = g.flushes;
            chunk_defer.deferred++;
            chunk_defer.deferred_all++;
        }
        return true;
    }
    return nvn_vk_chunk_split(r);
}

/** @brief Before command e of run user at pos: an owed chunk split is made when e does not continue the range. */
static bool chunk_owed_before(void *user, uint32_t pos, const nvn_cmd *e)
{
    if (!chunk_defer.owed)
        return true;
    if (rng.in && user == rng.user && pos == rng.pos + 1 && !range_ender(e->op))
        return true;
    range_end();
    chunk_defer.owed = false;
    if (chunk_defer.flushes != g.flushes || !g_recording)
        return true;
    chunk_defer.made++;
    chunk_defer.made_all++;
    return nvn_vk_chunk_split(&((vk_run *)user)->r);
}


/*
 * Replay ranges prepared on another thread (S6, first stage: the replay thread hands a whole range to the worker and
 * waits for it, so nothing overlaps yet and the plumbing is exercised as it will be in the overlapped stage). At a
 * range's start the replay looks ahead in its run to the range's end; a range with at least par.min_draws draws is
 * prepared by the worker on copies of the queue state and recording context, into a segment, with its own counters,
 * upload window, set memo and texture log, then joined in order: counters, upload window, texture log, segment,
 * recording context, queue state. The commands of a joined range are skipped when the scheduler reaches them. A range
 * the worker could not prepare (it needed the replay thread, or its join was refused) is replayed in place as before.
 */
static bool op_is_work(uint32_t op);

static struct {
    /** @brief The worker thread, its job and the handshake. */
    pthread_t th;
    bool started, failed_start;
    pthread_mutex_t mu;
    pthread_cond_t go, done;
    bool posted, finished;
    /** @brief The job: the range [pos, end) of run u, prepared with these. */
    vk_run *u;
    uint32_t pos, end;
    replay wr;
    rl_ctx wctx;
    nvn_gfx wst;
    nvn_rctx *rc;
    nvn_counters_ctx *cc;
    nvn_texset_log *log;
    nvn_rec_seg *seg;
    int rc_job;
    /** @brief The command a refused range stopped at, and its return code, when nothing named a reason. */
    uint32_t stop_op;
    int stop_rc;
    /** @brief Draws a range needs to go to the worker; force: test hook (-1 the default, 0 off, 1 on). */
    uint32_t min_draws;
    int force;
    /** @brief Ranges handed out, joined, and refused by why (since the last report and since the start). */
    uint64_t tried, joined, draws_joined, all_tried, all_joined;
    /**
     * @brief Timing of joined ranges (since the last report): the worker's preparation (job), the replay thread's whole
     * hand-off from post to join end (hand), and the joins alone; and the draws prepared by histogram of a range's
     * draws (1, 2-3, 4-7, 8-15, 16-31, 32+), with the job time of each bucket, so the cutoff follows the measurement.
     */
    uint64_t job_ns, hand_ns, join_ns;
    uint64_t bucket_n[6], bucket_draws[6], bucket_job_ns[6];
    int64_t job_t0, job_t1;
    const char *why[8];
    uint64_t why_n[8];
} par = { .mu = PTHREAD_MUTEX_INITIALIZER, .go = PTHREAD_COND_INITIALIZER, .done = PTHREAD_COND_INITIALIZER,
          .min_draws = 1, .force = -1 };

#ifdef RL_CHECKS
static nvn_test_ranges *test_ranges;
void nvn_vk_test_ranges(nvn_test_ranges *ranges)
{
    test_ranges = ranges;
}

static uint32_t test_positions(uint32_t begin, uint32_t end)
{
    uint32_t bits = 0;
    for (uint32_t i = begin; i < end && i < 32; i++)
        bits |= 1u << i;
    return bits;
}
#endif

static void par_why(const char *why)
{
#ifdef RL_CHECKS
    if (test_ranges && !strcmp(why, "an image alias to sync"))
        test_ranges->alias_sync |= test_positions(par.pos, par.end);
#endif
    for (uint32_t i = 0; i < 8; i++)
        if (par.why[i] == why || !par.why[i]) {
            par.why[i] = why;
            par.why_n[i]++;
            return;
        }
}

#ifdef NVN_SPEC_CHECK
static uint64_t spec_images(void)
{
    uint64_t h = 0;
    SNAP(g.images);
    SNAP(g.nimages);
    SNAP(g.capimages);
    SNAP(g.retired);
    SNAP(g.nretired);
    SNAP(g.capretired);
    SNAP(g.pools_seen);
    SNAP(g.image_epoch);
    SNAP(g.alias_epoch);
    SNAP(g.write_stamp);
    SNAP(image_memo);
    SNAP(gpu_written);
    SNAP_ARRAY(gpu_written.v, gpu_written.n);
    SNAP_ARRAY(gpu_written.range, gpu_written.n);
    SNAP_ARRAY(gpu_written.by_lo, gpu_written.by_lo_cap);
    for (unsigned j = 0; j < 2; j++) {
        vimg **list = j ? g.retired : g.images;
        uint32_t n = j ? g.nretired : g.nimages;
        SNAP_ARRAY(list, n);
        for (uint32_t i = 0; i < n; i++) {
            vimg *v = list[i];
            SNAP(*v);
            SNAP_ARRAY(v->aliases, v->naliases);
            SNAP_ARRAY(v->sub, v->capsub);
        }
    }
    return h;
}

static uint64_t spec_counts(void)
{
    uint64_t h = 0;
    extern uint64_t nvn_span_stat[3];
    SNAP(bank_hash);
    SNAP(nvn_span_stat);
    SNAP(nvn_lookups);
    SNAP(passes_begun);
    SNAP(passes_ended);
    SNAP(passes_ended_rw);
    SNAP(pend_by_op);
    SNAP(pend_reading);
    SNAP(mesh_draws_kept);
    SNAP(pass_sites);
    SNAP(bar_sites);
    SNAP(nvn_s1);
    SNAP(ab);
    SNAP(ks);
    SNAP(nvn_vk_calls);
    SNAP(nvn_vk_count_draws);
    SNAP(nvn_vk_count_cmds);
    SNAP(nvn_ab_engaged);
    SNAP(nvn_ab_ctr);
    SNAP(set_key_counts);
    SNAP(adbg);
    SNAP(alias_lists_made);
    SNAP(alias_sync_steps);
    SNAP(nvn_recent_draws);
    return h;
}

static const struct {
    const char *name;
    uint64_t (*snapshot)(void);
} spec_checks[] = {
    { "pools and migration", nvn_spec_pools }, { "descriptors", nvn_spec_descriptors },
    { "texture busy lists", nvn_spec_texsets }, { "registry", nvn_spec_registry },
    { "images, aliases and views", spec_images }, { "histogram", nvn_spec_stats },
    { "counters statistics", nvn_spec_counters },
    { "recording statistics", nvn_spec_recording },
    { "programs statistics", nvn_spec_programs },
    { "motion statistics", nvn_spec_motion },
    { "mirror statistics", nvn_spec_mirror },
    { "draw statistics", nvn_spec_draw }, { "replay statistics", spec_counts },
};
#define SPEC_N (sizeof spec_checks / sizeof *spec_checks)
#endif

/** @brief The worker prepares the range: each command as the replay runs it, into the segment. */
static void par_job(void)
{
#ifdef NVN_SPEC_CHECK
    uint64_t before[SPEC_N];
    for (size_t i = 0; i < SPEC_N; i++)
        before[i] = spec_checks[i].snapshot();
#endif
    nvn_vk_rctx_use(par.rc);
    nvn_counters_ctx_use(par.cc);
    nvn_texset_log_use(par.log);
    nvn_rec_seg_begin(par.seg);
    par.job_t0 = now_ns();
    int rc = RL_OK;
    for (uint32_t k = par.pos; k < par.end && rc == RL_OK; k++) {
        const nvn_cmd *e = par.u->items[k].e;
        par.wr.s = par.u->items[k].s;
        par.wr.pos = k;
        /* Counters join before marks. A later report must not be masked by an earlier write. */
        if (e->op == NVN_CMD_REPORT_COUNTER && rc_cur->marks.used)
            rc = nvn_vk_range_fail("a report follows a range-local write");
        else
            rc = spec_command(&par.wr, e);
        RC()->batch_work += op_is_work(e->op);
        if (rc == RL_OK && RC()->failed)
            rc = RL_PENDING;
        if (rc != RL_OK) {
            par.stop_op = e->op;
            par.stop_rc = rc;
        }
    }
    par.job_t1 = now_ns();
    nvn_rec_seg_end();
    nvn_texset_log_use(NULL);
    nvn_counters_ctx_use(NULL);
    nvn_vk_rctx_use(NULL);
#ifdef NVN_SPEC_CHECK
    bool dirty = false;
    for (size_t i = 0; i < SPEC_N; i++) {
        uint64_t after = spec_checks[i].snapshot();
        if (before[i] != after) {
            fprintf(stderr, "speculative write: %s %llx -> %llx\n", spec_checks[i].name,
                    (unsigned long long)before[i], (unsigned long long)after);
            dirty = true;
        }
    }
    if (dirty)
        abort();
    fprintf(stderr, "speculative snapshot clean; forced refusal [%u,%u)\n", par.pos, par.end);
    if (!par.rc->failed)
        par.rc->failed = "forced speculative snapshot refusal";
    rc = RL_PENDING;
#endif
    par.rc_job = rc;
}

static void *par_main(void *arg)
{
    (void)arg;
    rl_thread_name("relift-range");
    pthread_mutex_lock(&par.mu);
    for (;;) {
        while (!par.posted)
            pthread_cond_wait(&par.go, &par.mu);
        par.posted = false;
        pthread_mutex_unlock(&par.mu);
        par_job();
        pthread_mutex_lock(&par.mu);
        par.finished = true;
        pthread_cond_signal(&par.done);
    }
    return NULL;
}

#ifdef RL_CHECKS
static bool prefix_only;
void nvn_vk_test_prefix_only(bool enable)
{
    prefix_only = enable;
}

static bool fail_published_join;
static unsigned serial_reentries;
unsigned nvn_vk_test_join_failure(bool enable)
{
    fail_published_join = enable;
    if (enable)
        serial_reentries = 0;
    return serial_reentries;
}
#endif

void nvn_vk_par_force(int on, uint32_t min_draws)
{
    par.force = on;
    par.min_draws = min_draws;
}

const char *nvn_vk_par_last_why(void)
{
    for (int i = 7; i >= 0; i--)
        if (par.why[i])
            return par.why[i];
    return NULL;
}

void nvn_vk_par_counts(uint64_t *tried, uint64_t *joined)
{
    *tried = par.all_tried;
    *joined = par.all_joined;
}

static bool par_on(void)
{
#if UINTPTR_MAX != UINT64_MAX
    return false;
#else
#ifdef RL_CHECKS
    /* An explicit fixture override exercises both choices itself (and tests
     * refusal counts); otherwise the differential driver selects the policy. */
    if (par.force < 0 && getenv("NVN_FIXTURE_WORKER"))
        return *getenv("NVN_FIXTURE_WORKER") == '1';
#endif
    /* Keep speculative dispatch opt-in pending real-game validation. */
    return par.force > 0;
#endif
}

/** @brief A range boundary is not a safety decision. Admit only reviewed operations:
 * stores into the copied queue state, guarded buffer clears, whole-channel clears
 * and draws recorded into the range's own context. New commands default to serial. */
static bool par_recordable(const nvn_cmd *e)
{
    switch (e->op) {
    case NVN_CMD_CLEAR_COLOR:
        return e->x[3] == 0xf;
    case NVN_CMD_SET_VIEWPORT:
    case NVN_CMD_SET_SCISSOR:
    case NVN_CMD_SET_RENDER_ENABLE:
    case NVN_CMD_SET_RENDER_ENABLE_CONDITIONAL:
    case NVN_CMD_CLEAR_BUFFER:
    case NVN_CMD_DRAW_ARRAYS:
    case NVN_CMD_DRAW_ARRAYS_INSTANCED:
    case NVN_CMD_DRAW_ELEMENTS:
    case NVN_CMD_DRAW_ELEMENTS_BASE_VERTEX:
    case NVN_CMD_DRAW_ELEMENTS_INSTANCED:
    case NVN_CMD_DRAW_ARRAYS_INDIRECT:
    case NVN_CMD_DRAW_ELEMENTS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT:
    case NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT:
    case NVN_CMD_DRAW_MESH_TASKS:
    case NVN_CMD_DRAW_MESH_TASKS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT:
        return true;
    default:
        return false;
    }
}

typedef enum { PAR_REFUSED, PAR_ACCEPTED } par_result;

/* One owner, one outstanding job. The mark staging arrays survive both outcomes;
 * discard newly allocated banks if the final descriptor preparation fails. */
typedef struct {
    uint64_t base;
    bool trim;
    mark_plan marks;
    bank_plan banks;
} range_merge;

static const char *par_prepare(range_merge *m, vk_run *u)
{
    if (nvn_pool_migrations_due())
        return "pool migration pending";
    for (uint32_t i = 0; i < par.rc->effects.used; i++) {
        nvn_effect *e = &par.rc->effects.v[i];
        switch (e->kind) {
        case NVN_STAT_CMD:
        case NVN_STAT_NOTE:
        case NVN_STAT_CALL: nvn_stats_prepare(e); break;
        case NVN_COUNT:
        case NVN_PROGRAM_RAN:
        case NVN_TEXTURES_RECORDED: break;
        case NVN_IMAGE_WRITE:
        case NVN_IMAGE_RECT: {
            vimg *v = e->image_write.image;
            bool live = false;
            for (uint32_t j = 0; j < g.nimages; j++)
                live |= g.images[j] == v;
            if (!live || v->sync_pending || v->alias_epoch != g.alias_epoch + 1 || v->naliases)
                return "written image is not a current alias-free resident";
            if (!v->written || !v->written_at || !v->alias_checked || v->armed_idle || v->alias_armed ||
                getenv("RELIFT_NVN_IMAGE_WATCH"))
                return "image write requires owner tracking";
            break;
        }
        case NVN_POOL_STORE: return "pool store may require migration";
        default: return "unknown range effect";
        }
    }
    if (!arena_prepare(par.rc, par.seg, &m->base))
        return "cannot place the upload window";
    if (!marks_prepare(&m->marks, par.rc))
        return "write marks require serial replay";
    if (!nvn_texset_log_prepare(par.log))
        return "texture log changed";
    m->trim = nvn_trim_mode() != 0;
    if (!nvn_counters_prepare_draws(par.cc, par.seg))
        return "the counters' join";
    if (par.rc->binds_pool && par.rc->pool_binding.binding.generation != nvn_pool_generation())
        return "pool generation changed before join";
    /* Reserve ring space before any cold pool slot can be initialized. */
    if (!nvn_rec_seg_prepare(par.seg))
        return "recorder unavailable";
    if (!gfx_prepare(&m->banks, u->r.st, &par.wst))
        return "graphics bank allocation";
    if (par.rc->binds_pool && !nvn_pools_prepare_set(par.rc->pool_binding.binding.slot,
                                                   par.rc->pool_binding.binding.generation, par.seg)) {
        gfx_discard(&m->banks, u->r.st);
        return "pool descriptor initialization";
    }
    nvn_rec_seg_seal(par.seg);
    return NULL;
}

/* Publication point. check_publish.py follows this entire call graph. The
 * scheduler notifies the consumer only after the transaction is complete. */
static void publish_resident_write(const nvn_effect *e)
{
    vimg *v = e->image_write.image;
    v->black_border = false;
    v->written = v->drawn = ++g.write_stamp;
    v->drawn_present = g.presents;
    v->cpu_newer = false;
    memset(&v->overwrite, 0, sizeof v->overwrite);
    if (e->kind == NVN_IMAGE_RECT) {
        v->overwrite.level = e->image_write.level;
        v->overwrite.layer = e->image_write.layer;
        v->overwrite.layers = e->image_write.layers;
        v->overwrite.rect = (VkRect2D){ { e->image_write.x, e->image_write.y },
                                        { e->image_write.width, e->image_write.height } };
    }
}

static void par_publish(range_merge *m, vk_run *u, uint32_t draws, int64_t h0, int64_t j0)
{
    int64_t j1 = now_ns();
    uint32_t bk = draws < 2 ? 0 : draws < 4 ? 1 : draws < 8 ? 2 : draws < 16 ? 3 : draws < 32 ? 4 : 5;
    par.job_ns += (uint64_t)(par.job_t1 - par.job_t0);
    par.hand_ns += (uint64_t)(j1 - h0);
    par.join_ns += (uint64_t)(j1 - j0);
    par.bucket_n[bk]++;
    par.bucket_draws[bk] += draws;
    par.bucket_job_ns[bk] += (uint64_t)(par.job_t1 - par.job_t0);
    par.joined++;
    par.all_joined++;
    par.draws_joined += draws;

    nvn_counters_publish_draws(par.cc, &par.wst, u->r.st);
    marks_publish(&m->marks);
    arena_publish(par.rc, m->base);
    nvn_texset_log_publish(par.log, m->trim);
    gfx_publish(&m->banks, u->r.st, &par.wst);
    rctx_publish_state(par.rc);
    for (uint32_t i = 0; i < par.rc->effects.used; i++) {
        const nvn_effect *e = &par.rc->effects.v[i];
        if (e->kind == NVN_COUNT && e->count.counter)
            __atomic_fetch_add(e->count.counter, e->count.delta, __ATOMIC_RELAXED);
        else if (e->kind == NVN_TEXTURES_RECORDED)
            nvn_texset_publish_uses();
        else if (e->kind == NVN_IMAGE_WRITE || e->kind == NVN_IMAGE_RECT)
            publish_resident_write(e);
        else if (e->kind == NVN_PROGRAM_RAN)
            rl_frame_program_ran(e->program);
    }
    u->skip_to = par.end;
    nvn_rec_seg_publish(par.seg);
}

static par_result par_try(vk_run *u, uint32_t pos)
{
#ifdef RL_CHECKS
    if (prefix_only && pos != 9)
        return PAR_REFUSED;
#endif
    if (!par_on() || sync_each_command() || !u->items || pos >= u->nitems || nvn_trace_active || nvn_trace_watching || nvn_texset_syncing() ||
        NVN_ATTR_ON())
        return PAR_REFUSED;
    uint32_t end = pos, draws = 0;
    while (end < u->nitems && !range_ender(u->items[end].e->op)) {
        if (!par_recordable(u->items[end].e)) {
#ifdef RL_CHECKS
            if (test_ranges)
                test_ranges->owner_only |= test_positions(end, end + 1);
#endif
            return PAR_REFUSED;
        }
        draws += kind_of(u->items[end].e->op) == KIND_DRAW;
        end++;
    }
    if (draws < par.min_draws || end == pos)
        return PAR_REFUSED;
    /* Resolve feature gates on the owner, before beginning a batch or posting any
     * prefix. Motion includes object capture, which always needs rl_motion_wanted. */
    if (rl_gpumem_on() || nvn_diff_on() || nvn_mirror_check_on() || nvn_gpucount_on() || nvn_pool_use_on() || nvn_rd_stats_flag > 0 || kind_on() || nvn_draw_owner_stats() || u->r.st->xfb.on || nvn_draw_tracing() || nvn_label_on() || nvn_flash_on() || nvn_gpuprof_on() ||
        nvn_crumb_active() || nvn_scene_asked() || nvn_motion_active() || rl_post_ssaa_scale() ||
        (RC()->open_pass.open && requested_ssaa))
        return PAR_REFUSED;
    /* A draw may be disabled or may stage descriptor writes before beginning
     * its batch. Never open a speculative batch for those commands: even a
     * refusal would move those writes onto the recorder or add an empty split. */
    if (!g_recording) {
        uint32_t first = pos;
        while (first < end && nvn_op_store_only(u->items[first].e->op))
            first++;
        if (first == end || (u->items[first].e->op != NVN_CMD_CLEAR_BUFFER &&
                             u->items[first].e->op != NVN_CMD_CLEAR_COLOR))
            return PAR_REFUSED;
        if (!nvn_vk_begin(&u->r))
            return PAR_REFUSED;
    }
    if (!nvn_rec_seg_ready())
        return PAR_REFUSED;
    if (!par.started && !par.failed_start) {
        par.rc = nvn_vk_rctx_new();
        par.cc = nvn_counters_ctx_new();
        par.log = nvn_texset_log_new();
        par.seg = nvn_rec_seg_new();
        par.started = par.rc && par.cc && par.log && par.seg && !pthread_create(&par.th, NULL, par_main, NULL);
        if (par.started)
            pthread_detach(par.th);
        par.failed_start = !par.started;
    }
    /* The ring holds a pointer, not a copy. Replay in place until the recorder has finished reading it. */
    if (!par.started || !nvn_rec_seg_done(par.seg))
        return PAR_REFUSED;
    if (!nvn_counters_ctx_start(par.cc) || !nvn_gfx_range_copy(&par.wst, u->r.st))
        return PAR_REFUSED;
#ifdef RL_CHECKS
    if (test_ranges && test_ranges->hold_completion) {
        test_ranges->hold_completion = false;
        test_ranges->completed_after_copy = nvn_counters_test_hold(false);
    }
#endif
    /* the worker's guest context, on a stack of its own; without one (no NVN hook started) it runs no guest code */
    bool stack = nvn_par_ctx_init(&par.wctx, u->r.c, 0);
    if (!stack)
        par.wctx = *u->r.c;
    par.tried++;
    par.all_tried++;
    nvn_vk_rctx_copy(par.rc, NULL);
    par.rc->no_guest = !stack;
    nvn_rec_seg_reset(par.seg, g.cb);
    par.wr = u->r;
    par.wr.c = &par.wctx;
    par.wr.st = &par.wst;
    par.u = u;
    par.pos = pos;
    par.end = end;
#ifdef RL_CHECKS
    if (test_ranges)
        test_ranges->attempted |= test_positions(pos, end);
#endif
    int64_t h0 = now_ns();
    nvn_texset_group_begin();
    pthread_mutex_lock(&par.mu);
    par.finished = false;
    par.posted = true;
    pthread_cond_signal(&par.go);
    while (!par.finished)
        pthread_cond_wait(&par.done, &par.mu);
    pthread_mutex_unlock(&par.mu);
    nvn_texset_group_end();
    /* every reason is read before any is tested: the first a range recorded names it (a test that stops at the
     * command's return code would leave the recorded reason unread) */
    const char *why = NULL, *why_log = NULL;
    bool rctx_bad = nvn_vk_rctx_failed(par.rc, &why), log_bad = nvn_texset_log_failed(par.log, &why_log);
    if (!why)
        why = why_log;
    if (par.rc_job != RL_OK || rctx_bad || nvn_counters_ctx_failed(par.cc) || log_bad || !nvn_rec_seg_ok(par.seg)) {
        if (!why && !nvn_counters_ctx_failed(par.cc) && par.rc_job != RL_OK) {
            /* nothing named a reason: the command that returned, by name and code (the names are static) */
            static char unnamed[64][96];
            static uint32_t nunnamed;
            char buf[96];
            snprintf(buf, sizeof buf, "%s returned %d with no reason (pending kind %d)", nvn_cmd_name(par.stop_op),
                     par.stop_rc, (int)par.wctx.pend.kind);
            for (uint32_t i = 0; i < nunnamed && !why; i++)
                if (!strcmp(unnamed[i], buf))
                    why = unnamed[i];
            if (!why && nunnamed < 64) {
                memcpy(unnamed[nunnamed], buf, sizeof buf);
                why = unnamed[nunnamed++];
            }
        }
        par_why(why ? why : nvn_counters_ctx_failed(par.cc) ? "counters" : "the range's commands");
        return PAR_REFUSED;
    }
    static range_merge merge;
    int64_t j0 = now_ns();
    const char *refusal = par_prepare(&merge, u);
    if (refusal) {
        par_why(refusal);
        return PAR_REFUSED;
    }
    par_publish(&merge, u, draws, h0, j0);
    return PAR_ACCEPTED;
}

/** @brief Every 300 presents: ranges handed to the worker, joined, and why the others were not. */
static void par_report(uint64_t presents)
{
    if (presents % 300 || !par.tried)
        return;
    char why[400];
    int n = 0;
    for (uint32_t i = 0; i < 8 && par.why[i] && n < (int)sizeof why - 80; i++) {
        n += snprintf(why + n, sizeof why - (size_t)n, "; %s %.1f", par.why[i], (double)par.why_n[i] / 300);
        par.why_n[i] = 0;
    }
    why[n] = 0;
    rl_log(RL_LOG_INFO, "nvn", "replay ranges per present prepared on another thread: %.1f handed out, %.1f joined with %.0f draws%s",
           (double)par.tried / 300, (double)par.joined / 300, (double)par.draws_joined / 300, why);
    if (par.joined) {
        /* the hand-off's own cost per range: what the replay thread spent beyond the worker's preparation */
        double per_range_us = ((double)par.hand_ns - (double)par.job_ns) / (double)par.joined / 1000;
        char hist[400];
        int hn = 0;
        static const char *const names[6] = { "1", "2-3", "4-7", "8-15", "16-31", "32+" };
        for (uint32_t i = 0; i < 6; i++)
            if (par.bucket_n[i])
                hn += snprintf(hist + hn, sizeof hist - (size_t)hn, " %s draws: %.1f ranges, %.1f us a draw;", names[i],
                               (double)par.bucket_n[i] / 300,
                               (double)par.bucket_job_ns[i] / 1000 / (double)(par.bucket_draws[i] ? par.bucket_draws[i] : 1));
        hist[hn] = 0;
        rl_log(RL_LOG_INFO, "nvn",
               "replay range hand-off per present: worker preparation %.2f ms, replay thread's hand-off %.2f ms (joins "
               "%.2f ms), %.1f us of hand-off cost a range;%s",
               (double)par.job_ns / 300 / 1e6, (double)par.hand_ns / 300 / 1e6, (double)par.join_ns / 300 / 1e6,
               per_range_us, hist);
    }
    par.job_ns = par.hand_ns = par.join_ns = 0;
    memset(par.bucket_n, 0, sizeof par.bucket_n);
    memset(par.bucket_draws, 0, sizeof par.bucket_draws);
    memset(par.bucket_job_ns, 0, sizeof par.bucket_job_ns);
    par.tried = par.joined = par.draws_joined = 0;
}

static bool chunk_due_now(int rc);

/* The worker has already charged the entire range to batch_work. Sample once
 * on the final scheduler item, while rng.in still defers the actual submit. */
static int range_complete(vk_run *u, uint32_t pos)
{
    if (pos + 1 == u->skip_to && chunk_due_now(RL_OK) && !chunk_split_or_owe(&u->r))
        return nvn_vk_stop(&u->r, "the host device failed a chunk submit after a worker range");
    return RL_OK;
}

static int sched_exec(void *user, const nvn_cmd *e, const nvn_cmdset *s)
{
    if (((vk_run *)user)->join_failed)
        return RL_PENDING;
    if (!chunk_owed_before(user, ((vk_run *)user)->r.pos, e))
        return nvn_vk_stop(&((vk_run *)user)->r, "the host device failed a chunk submit at a replay range's end");
    vk_run *u = user;
    uint32_t pos = u->r.pos;
    bool starting = !rng.in || user != rng.user || pos != rng.pos + 1;
    if (!range_before(user, pos, e))
        return nvn_vk_stop(&u->r, "the host device failed a submit at a replay range's start");
    /* the commands of a range a worker prepared and the replay joined: already in the batch */
    if (pos < u->skip_to)
        return range_complete(u, pos);
    if (starting && rng.in && u->items && pos < u->nitems && u->items[pos].e == e) {
        if (par_try(u, pos) == PAR_ACCEPTED) {
            nvn_rec_kick();
#ifdef RL_CHECKS
            if (test_ranges)
                test_ranges->joined |= test_positions(pos, u->skip_to);
            /* Exercise an unrelated scheduler stop after a complete transaction.
             * Neither this pump nor a subsequent pump may replay the item. */
            if (fail_published_join) {
                u->join_failed = true;
                return nvn_vk_stop(&u->r, "test stop after publishing a complete replay range");
            }
#endif
            return range_complete(u, pos);
        }
    }
    uint64_t f0 = g.flushes;
#ifdef RL_CHECKS
    if (fail_published_join && u->r.c->pend.kind)
        serial_reentries++;
#endif
    int rc = sched_exec_ranged(user, e, s);
    range_after(rc, f0);
    return rc;
}

int nvn_vk_test_scissor_range(const replay *r, uint32_t width, nvn_rec_seg **seg)
{
    nvn_cmd cmd = { .op = NVN_CMD_SET_SCISSOR, .x = { 0, 0, 0, width, 1 } };
    nvn_sched_item item = { .e = &cmd };
    vk_run u = { .r = *r, .items = &item, .nitems = 1 };
    /* A fake batch has no device to submit a deferred time-based split to. */
    bool owed = chunk_defer.owed;
    int rc = sched_exec(&u, &cmd, NULL);
    chunk_defer.owed = owed;
    range_end();
    *seg = par.seg;
    return rc;
}

static int sched_exec_ranged(void *user, const nvn_cmd *e, const nvn_cmdset *s)
{
    if (!op_times_on())
        return sched_exec_body(user, e, s);
    int64_t t0 = now_ns();
    uint64_t w0 = thr_wait_ns;
    int rc = sched_exec_body(user, e, s);
    uint64_t w = thr_wait_ns - w0, d = (uint64_t)(now_ns() - t0);
    uint32_t k = e->op < NVN_CMD_COUNT ? e->op : NVN_CMD_COUNT;
    opt.n[k]++;
    opt.ns[k] += d > w ? d - w : 0;
    opt.wait[k] += w;
    return rc;
}

/**
 * @brief After a command that asked for pools to move to mirrors (nvn_pool_stored): the batch recorded so far is
 * submitted and finished, then the pools move (nvn_pool_migrate_due), so no batch recorded with an import's buffer
 * runs after the import is gone, and the next command's work is recorded against the mirrors.
 */
static int migrate_between(replay *r)
{
    if (g_recording && !nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed a submit before moving pools to device memory");
    if (g_recording)
        return RL_OK;
    if (!nvn_pool_migrate_due())
        return nvn_vk_stop(r, "a memory pool lost its GPU address moving to device memory");
    return RL_OK;
}

/** @brief Chunk splits made since the start. */
static uint64_t chunk_splits;

bool nvn_vk_chunk_split(replay *r)
{
    if (!g_recording)
        return true;
    if (RC()->open_pass.open) {
        __atomic_fetch_add(&midpass_handoffs, 1, __ATOMIC_RELAXED);
        nvn_stat_add(&nvn_ab_engaged, 1);
    }
    /* its own exact phase in the frame attribution: a chunk submit (tens of us, with its slot wait on the GPU part
     * as 'gpu wait in submit: chunk') is never hidden inside a sampled pump piece */
    if (NVN_ATTR_ON())
        nvn_attr_begin("submit: chunk");
    g_chunk_submit = true;
    chunk_splits++;
    bool ok = nvn_vk_submit(r);
    g_chunk_submit = false;
    if (NVN_ATTR_ON())
        nvn_attr_end();
    return ok;
}

/**
 * @brief RELIFT_NVN_CHUNK_WORK (dev A/B, off by default; off in player builds): an early hand-off (chunk) also needs at least
 * RELIFT_NVN_CHUNK_WORK_MIN (120) draws and dispatches recorded in the batch, as Longshot's parts (maybe_split,
 * kPartMin 120), and the clock and the device's done word are read only then. Fewer, larger chunks.
 */
static bool chunk_work_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return false;
#else
    static int chunk_work_cache = -1;
    static int8_t chunk_work_ab = -1;
    return nvn_flag("RELIFT_NVN_CHUNK_WORK", &chunk_work_cache, &chunk_work_ab) == 1;
#endif
}

static uint32_t chunk_work_min(void)
{
    static int64_t v = -1;
    if (v < 0) {
        const char *e = getenv("RELIFT_NVN_CHUNK_WORK_MIN");
        v = e && *e ? atoll(e) : 120;
        if (v < 0)
            v = 0;
    }
    return (uint32_t)v;
}

/** @brief Whether op is a draw or a dispatch (what a chunk's work is counted in, RELIFT_NVN_CHUNK_WORK). */
static bool op_is_work(uint32_t op)
{
    switch (op) {
    case NVN_CMD_DISPATCH_COMPUTE:
    case NVN_CMD_DISPATCH_COMPUTE_INDIRECT:
    case NVN_CMD_DRAW_TEXTURE:
    case NVN_CMD_DRAW_ARRAYS:
    case NVN_CMD_DRAW_ARRAYS_INSTANCED:
    case NVN_CMD_DRAW_ELEMENTS_INSTANCED:
    case NVN_CMD_DRAW_ELEMENTS:
    case NVN_CMD_DRAW_ELEMENTS_BASE_VERTEX:
    case NVN_CMD_DRAW_ARRAYS_INDIRECT:
    case NVN_CMD_DRAW_ELEMENTS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT:
    case NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT:
    case NVN_CMD_DRAW_MESH_TASKS_3D:
    case NVN_CMD_DRAW_MESH_TASKS_3D_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT_COUNT:
    case NVN_CMD_DRAW_MESH_TASKS:
    case NVN_CMD_DRAW_MESH_TASKS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT:
    case NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT:
    case NVN_CMD_DRAW_TRANSFORM_FEEDBACK: return true;
    default: return false;
    }
}

/** @brief Whether a chunk is due after the command just replayed (nvn_vk_chunk_due on the live state). */
/** @brief Test hook: a chunk comes due after every recording command (1), never (-1), or as the clock says (0). */
static int chunk_force_due;

void nvn_vk_chunk_force_due(int on) { chunk_force_due = on; }

void nvn_vk_chunk_split_counts(uint64_t *splits, uint64_t *deferred, uint64_t *made)
{
    *splits = chunk_splits;
    *deferred = chunk_defer.deferred_all;
    *made = chunk_defer.made_all;
}

static bool chunk_due_now(int rc)
{
    if (chunk_force_due)
        return chunk_force_due > 0 && rc == RL_OK && g_recording;
    if (rc != RL_OK || !g_recording || chunk_ns() <= 0)
        return false;
    if (chunk_work_on() && RC()->batch_work < chunk_work_min())
        return false;
    if (RC()->open_pass.open && !RC()->open_cs.open &&
        nvn_vk_tile_chunk(tile_replay_limit, RC()->open_pass.ncolor, RC()->open_pass.has_depth, RC()->open_pass.draws) &&
        midpass_on())
        return true;
    return nvn_vk_chunk_due(now_ns() - g_batch_t0, RC()->open_pass.open && !midpass_on(), RC()->open_cs.open, chunk_ns(),
                            device_busy_now());
}

/**
 * @brief Times a piece of the pump on one command in 256 for the frame attribution (nvn_attr_sample): the pieces run
 * once per command, so clock reads around every one would cost more than the pieces. The sampled time is not in the
 * frame's split (it stays in 'replay: pump'); the report scales it by 256 as an estimate.
 */
static _Thread_local uint32_t pump_sample_n;
/** @brief The piece this command times (1..PUMP_PIECES), 0 for none: one piece per sampled command, in turn, so a
 * sample holds two clock reads and no other piece's (nvn_attr_sample subtracts one read's cost). */
static _Thread_local uint32_t pump_sampling;
enum { PP_YIELD = 1, PP_UBO, PP_RETIRE, PP_CHUNK, PP_SPLIT, PP_BEFORE, PP_AFTER, PUMP_PIECES = PP_AFTER };
#define PUMP_ATTR(piece, name, stmt)                                                                                   \
    do {                                                                                                               \
        if (__builtin_expect(pump_sampling == (piece), 0)) {                                                          \
            int64_t pa0_ = now_ns();                                                                                   \
            stmt;                                                                                                      \
            nvn_attr_sample(name, now_ns() - pa0_);                                                                    \
        } else {                                                                                                       \
            stmt;                                                                                                      \
        }                                                                                                              \
    } while (0)

/**
 * @brief RELIFT_NVN_PUMP_EXACT=1 (with RELIFT_NVN_FRAME_ATTR=1): every pump piece of every command is an exact mark
 * (nvn_attr_mark) instead of the 1-in-256 sample, and each command runs in a phase named by its op ('op: <name>')
 * instead of its kind. A mark costs about one clock read; 'pump: (one mark)' is a mark right after another, so its
 * ns per entry is what each mark adds to the segment it ends.
 */
static int pump_exact = -1;
static bool pump_exact_on(void)
{
    if (__builtin_expect(pump_exact < 0, 0)) {
        const char *v = getenv("RELIFT_NVN_PUMP_EXACT");
        pump_exact = v && *v && strcmp(v, "0");
    }
    return pump_exact > 0;
}
#define PX(name)                                                                                                       \
    do {                                                                                                               \
        if (__builtin_expect(px, 0))                                                                                   \
            nvn_attr_mark(name);                                                                                       \
    } while (0)

/**
 * @brief Whether op's handler only stores the command's values into the replay state (nvn_draw_cmd and run_one): it
 * records no Vulkan work, submits nothing, reads no guest or GPU memory and changes no batch flag. Such commands
 * (about 12k of Ocarina's 15.5k a present: plain binds and fixed-function sets) take the store-only fast path.
 */
static bool op_listed_store_only(uint32_t op)
{
    switch (op) {
    case NVN_CMD_BIND_UNIFORM_BUFFER:
    case NVN_CMD_BIND_UNIFORM_BUFFERS:
    case NVN_CMD_BIND_STORAGE_BUFFER:
    case NVN_CMD_BIND_STORAGE_BUFFERS:
    case NVN_CMD_BIND_TEXTURE:
    case NVN_CMD_BIND_TEXTURES:
    case NVN_CMD_BIND_IMAGE:
    case NVN_CMD_BIND_IMAGES:
    case NVN_CMD_BIND_VERTEX_BUFFER:
    case NVN_CMD_BIND_VERTEX_BUFFERS:
    case NVN_CMD_BIND_SEPARATE_TEXTURE:
    case NVN_CMD_BIND_SEPARATE_TEXTURES:
    case NVN_CMD_BIND_SEPARATE_SAMPLER:
    case NVN_CMD_BIND_SEPARATE_SAMPLERS:
    case NVN_CMD_BIND_VERTEX_ATTRIB_STATE:
    case NVN_CMD_BIND_VERTEX_STREAM_STATE:
    case NVN_CMD_BIND_DEPTH_STENCIL_STATE:
    case NVN_CMD_BIND_COLOR_STATE:
    case NVN_CMD_BIND_CHANNEL_MASK_STATE:
    case NVN_CMD_BIND_POLYGON_STATE:
    case NVN_CMD_BIND_MULTISAMPLE_STATE:
    case NVN_CMD_SET_SCISSOR:
    case NVN_CMD_SET_SCISSORS:
    case NVN_CMD_SET_VIEWPORT:
    case NVN_CMD_SET_VIEWPORTS:
    case NVN_CMD_SET_DEPTH_RANGE:
    case NVN_CMD_SET_DEPTH_RANGES:
    case NVN_CMD_SET_STENCIL_VALUE_MASK:
    case NVN_CMD_SET_STENCIL_MASK:
    case NVN_CMD_SET_STENCIL_REF:
    case NVN_CMD_SET_POLYGON_OFFSET_CLAMP:
    case NVN_CMD_SET_DEPTH_CLAMP:
    case NVN_CMD_SET_RASTERIZER_DISCARD:
    case NVN_CMD_SET_SAMPLE_MASK:
    case NVN_CMD_SET_ALPHA_REF:
    case NVN_CMD_SET_POINT_SIZE:
    case NVN_CMD_SET_LINE_WIDTH:
    case NVN_CMD_SET_SUBPIXEL_PRECISION_BIAS:
    case NVN_CMD_SET_BLEND_COLOR:
    case NVN_CMD_SET_RENDER_ENABLE:
    case NVN_CMD_SET_RENDER_ENABLE_CONDITIONAL:
    case NVN_CMD_SET_PRIMITIVE_RESTART:
    case NVN_CMD_SET_PROVOKING_VERTEX_MODE:
    case NVN_CMD_PUSH_GRAPHICS_CONSTANTS:
    case NVN_CMD_PUSH_COMPUTE_CONSTANTS:
        return true;
    default:
        return false;
    }
}

/**
 * @brief op_listed_store_only as a table, filled from the list on first use: the scheduler asks it 3 to 4 times per
 * command (gate, packet, run note), and the switch was a call each time (6% of battle replay samples with its
 * callers' tests). Only the replay thread asks, under the NVN lock; the flag is released after the table is full.
 */
static uint8_t store_tab[NVN_CMD_COUNT];
static bool store_tab_full;

static __attribute__((noinline, cold)) void store_tab_fill(void)
{
    for (uint32_t op = 0; op < NVN_CMD_COUNT; op++)
        store_tab[op] = op_listed_store_only(op);
    __atomic_store_n(&store_tab_full, true, __ATOMIC_RELEASE);
}

static inline __attribute__((always_inline)) bool op_store_only(uint32_t op)
{
    if (__builtin_expect(!__atomic_load_n(&store_tab_full, __ATOMIC_ACQUIRE), 0))
        store_tab_fill();
    return op < NVN_CMD_COUNT && store_tab[op];
}

bool nvn_op_store_only(uint32_t op) { return op_store_only(op); }

bool nvn_op_store_only_listed(uint32_t op) { return op_listed_store_only(op); }

/** @brief The offset travels with the immutable command, not the guest address that can be recycled underneath it.
 * An unencodable command keeps its original validation and failure position. */
uint32_t nvn_record_edit(const nvn_cmd *e)
{
    uint32_t stage = (uint32_t)e->x[1], slot = (uint32_t)e->x[2];
    if (e->op == NVN_CMD_SET_SCISSOR)
        return offsetof(nvn_gfx, scissor);
    if (e->op == NVN_CMD_BIND_VERTEX_BUFFER && stage < NVN_VERTEX_BUFFERS)
        return offsetof(nvn_gfx, vb[stage]);
    if (stage >= NVN_STAGES)
        return 0;
    if (e->op == NVN_CMD_BIND_UNIFORM_BUFFER && slot < NVN_UBO_SLOTS)
        return offsetof(nvn_gfx, ubo[stage][slot]);
    if (e->op == NVN_CMD_BIND_STORAGE_BUFFER && slot < NVN_STORAGE_SLOTS)
        return stage == NVN_STAGE_COMPUTE ? offsetof(nvn_gfx, storage[slot]) : offsetof(nvn_gfx, gstorage[stage][slot]);
    if (e->op == NVN_CMD_BIND_TEXTURE && NVN_BANK2_TEXTURES + 8ull * slot + 4 <= NVN_BANK2_BYTES)
        return offsetof(nvn_gfx, bank2[stage]) + NVN_BANK2_TEXTURES + 8u * slot;
    if (e->op == NVN_CMD_BIND_IMAGE && stage != NVN_STAGE_COMPUTE && slot < NVN_IMAGE_SLOTS)
        return offsetof(nvn_gfx, bank2[stage]) + NVN_BANK2_IMAGES + 8u * slot;
    return 0;
}

static void apply_edit(nvn_gfx *st, const nvn_cmd *e)
{
    uint8_t *dst = (uint8_t *)st + e->edit;
    if (e->op == NVN_CMD_BIND_TEXTURE || e->op == NVN_CMD_BIND_IMAGE) {
        uint32_t handle = (uint32_t)e->x[3];
        memcpy(dst, &handle, sizeof handle);
        st->bank2_dirty |= 1u << (uint32_t)e->x[1];
    } else if (e->op == NVN_CMD_SET_SCISSOR) {
        st->scissor = (VkRect2D){ { (int32_t)e->x[1], (int32_t)e->x[2] }, { (uint32_t)e->x[3], (uint32_t)e->x[4] } };
        st->scissor_set = true;
    } else {
        memcpy(dst, &e->x[e->op == NVN_CMD_BIND_VERTEX_BUFFER ? 2 : 3], 2 * sizeof(uint64_t));
    }
}

uint32_t nvn_state_packet(replay *r, const nvn_sched_item *items, uint32_t n, int *rc)
{
    *rc = RL_OK;
    uint32_t i = 0;
    for (; i < n && op_store_only(items[i].e->op); i++) {
        if (__atomic_load_n(&g_want_retire, __ATOMIC_ACQUIRE))
            break;
        r->s = items[i].s;
        r->pos++;
        if (items[i].e->edit) {
            apply_edit(r->st, items[i].e);
            continue;
        }
        *rc = run_one(r, items[i].e);
        if (*rc != RL_OK)
            return i + 1;
    }
    return i;
}

/**
 * @brief RELIFT_NVN_STORE_FAST (on; 0 off; always on in player packages): a store-only command (op_store_only) skips
 * the per-command present yield, the chunk check (a clock read) and the split-any check. Nothing is recorded between
 * two commands that do record, so a chunk that comes due during store-only commands is handed off before the next
 * recording command (before its ubo_pay, where the original order had it), with the same batch contents; a present
 * waiting to park does so before that command too.
 */
static bool store_fast_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_STORE_FAST", &on, &is_ab) == 1;
#endif
}

unsigned nvn_pump_gate_before(nvn_pump_gate *gate, bool store_only, bool fast_allowed)
{
    if (fast_allowed && store_only && gate->run < NVN_STORE_FAST_RUN_MAX) {
        gate->run++;
        gate->owed = true;
        return NVN_GATE_FAST;
    }
    unsigned f = gate->owed ? NVN_GATE_OWED_CHECK : 0u;
    gate->owed = false;
    gate->run = 0;
    return f;
}

/** @brief The replay's gate (render thread only, under the NVN lock). */
static nvn_pump_gate pump_gate;
/**
 * @brief Store-only runs, logged per report window (nvn_vk_store_run_report): runs ended by a full command, counted by
 * length bucket (1-7, 8-15, 16-31, 32-63, 64 = cut at the cap), and the longest run counted without the cap (store-only
 * commands in a row in the stream, whether or not the fast path took them).
 */
static struct {
    uint64_t hist[5], runs, presents;
    uint32_t cur, longest;
} srun;

static void store_run_note(bool store_only)
{
    if (store_only) {
        srun.cur++;
        return;
    }
    if (srun.cur) {
        uint32_t n = srun.cur;
        srun.hist[n >= 64 ? 4 : n >= 32 ? 3 : n >= 16 ? 2 : n >= 8 ? 1 : 0]++;
        srun.runs++;
        if (n > srun.longest)
            srun.longest = n;
    }
    srun.cur = 0;
}

void nvn_vk_store_run_report(double frames);
void nvn_vk_store_run_report(double frames)
{
    if (!srun.runs || frames <= 0)
        return;
    rl_log(RL_LOG_INFO, "nvn",
           "store-only runs per present: %.1f (1-7 %.1f, 8-15 %.1f, 16-31 %.1f, 32-63 %.1f, 64+ %.1f); longest %u "
           "(fast path cap %u)",
           (double)srun.runs / frames, (double)srun.hist[0] / frames, (double)srun.hist[1] / frames,
           (double)srun.hist[2] / frames, (double)srun.hist[3] / frames, (double)srun.hist[4] / frames, srun.longest,
           (unsigned)NVN_STORE_FAST_RUN_MAX);
    memset(&srun, 0, sizeof srun);
}
/** @brief Commands that took the store-only fast path since the last full one (added to nvn_ab_engaged there, one
 * atomic add per run of them). */
static uint64_t store_fast_n;

static int sched_exec_body(void *user, const nvn_cmd *e, const nvn_cmdset *s)
{
    bool px = NVN_ATTR_ON() && pump_exact_on();
    PX("pump: scheduler between commands");
    static int gpu_trace_env = -1;
    if (__builtin_expect(gpu_trace_env < 0, 0)) {
        const char *on = getenv("RELIFT_NVN_GPU_TRACE");
        gpu_trace_env = on && *on && strcmp(on, "0");
    }
    bool store_only = op_store_only(e->op);
    bool fast_allowed = store_only && !nvn_trace_active && !nvn_trace_watching && !gpu_trace_env &&
                        !sync_each_command() && store_fast_on();
    unsigned gate = nvn_pump_gate_before(&pump_gate, store_only, fast_allowed);
    store_run_note(store_only);
    if (gate & NVN_GATE_FAST) {
        replay *r = &((vk_run *)user)->r;
        r->s = s;
        tm.cmds++;
        watch_op = e->op;
        g_exec_ctx = r->c;
        if (s && e >= s->cmds && e < s->cmds + s->n)
            nvn_label_command(s, (uint32_t)(e - s->cmds), e->op);
        if (g_recording)
            ubo_pay();
        PX("pump: fast path before the command");
        int rc = run_cmd(r, e);
        PX("pump: run_cmd exit (stats, counters)");
        store_fast_n++;
        if (g_want_retire)
            nvn_vk_retire_poll();
        if (rc == RL_OK && nvn_pool_migrations_due())
            rc = migrate_between(r);
        PX("pump: fast path after the command");
        return rc;
    }
    if (store_fast_n) {
        nvn_stat_add(&nvn_ab_engaged, store_fast_n);
        store_fast_n = 0;
    }
    if (gate & NVN_GATE_OWED_CHECK) {
        /* the check the store-only commands since the last recording command skipped, at the same place in the
         * recording (nothing was recorded since), before this command's ubo_pay as in the original order */
        replay *r0 = &((vk_run *)user)->r;
        if (chunk_due_now(RL_OK) && !chunk_split_or_owe(r0))
            return nvn_vk_stop(r0, "the host device failed a chunk submit after a store-only command");
        PX("pump: owed chunk check");
    }
    pump_sampling = NVN_ATTR_ON() && !px && !(pump_sample_n++ & 255u) ? 1u + (pump_sample_n >> 8) % PUMP_PIECES : 0u;
    int64_t ps0 = pump_sampling == PP_BEFORE ? now_ns() : 0;
    PUMP_ATTR(PP_YIELD, "pump: yield", nvn_vk_replay_yield());
    PX("pump: yield");
    PX("pump: (one mark)");
    replay *r = &((vk_run *)user)->r;
    r->s = s;
    tm.cmds++;
    watch_op = e->op;
    g_exec_ctx = r->c;
    if (s && e >= s->cmds && e < s->cmds + s->n)
        nvn_label_command(s, (uint32_t)(e - s->cmds), e->op);
    if (nvn_trace_active || nvn_trace_watching)
        nvn_trace_command(r, e, false);
    static int gpu_trace = -1;
    if (gpu_trace < 0) {
        const char *on = getenv("RELIFT_NVN_GPU_TRACE");
        gpu_trace = on && *on && strcmp(on, "0");
    }
    if (gpu_trace)
        nvn_trace_ring_note(r, e);
    bool any_before = g_recording && g_writes.all;
    PX("pump: label and trace checks");
    if (e->op != NVN_CMD_UPDATE_UNIFORM_BUFFER && g_recording)
        PUMP_ATTR(PP_UBO, "pump: ubo_pay", ubo_pay());
    PX("pump: ubo_pay");
    if (pump_sampling == PP_BEFORE)
        nvn_attr_sample("pump: before the command (all)", now_ns() - ps0);
    uint32_t sampled = pump_sampling;
    pump_sampling = false;
    int rc = run_cmd(r, e);
    RC()->batch_work += op_is_work(e->op);
    PX("pump: run_cmd exit (stats, counters)");
    pump_sampling = sampled;
    int64_t ps1 = pump_sampling == PP_AFTER ? now_ns() : 0;
    /* A command that made the batch one that may write anywhere ends it: reads of guest memory then wait through this
     * batch only, which the device usually finished by then, not through the work recorded after it.
     * RELIFT_NVN_SPLIT_ANY=0 keeps recording into it. */
    if (rc == RL_OK && !any_before && g_recording && g_writes.all && !g_writes.overflow && split_any_on()) {
        /* a hand-off within the set, as the early one: its mirror readback goes with the set's end or a read */
        g_chunk_submit = true;
        if (NVN_ATTR_ON())
            nvn_attr_begin("submit: split any");
        bool ok = nvn_vk_submit(r);
        if (NVN_ATTR_ON())
            nvn_attr_end();
        g_chunk_submit = false;
        if (!ok)
            rc = nvn_vk_stop(r, "the host device failed a submit after %s", nvn_cmd_name(e->op));
    }
    PX("pump: split-any check");
    if (nvn_trace_active)
        nvn_trace_command(r, e, true);
    if (g_want_retire)
        PUMP_ATTR(PP_RETIRE, "pump: retire poll", nvn_vk_retire_poll());
    PX("pump: retire poll");
    /* the check is sampled; the split it asks for is its own exact phase (nvn_vk_chunk_split) */
    bool due = false;
    PUMP_ATTR(PP_CHUNK, "pump: chunk check", due = chunk_due_now(rc));
    PX("pump: chunk check");
    bool split_failed = due && !chunk_split_or_owe(r);
    if (split_failed)
        rc = nvn_vk_stop(r, "the host device failed a chunk submit after %s", nvn_cmd_name(e->op));
    PX("pump: after chunk split");
    if (rc == RL_OK && nvn_pool_migrations_due())
        rc = migrate_between(r);
    PX("pump: migrations check");
    if (pump_sampling == PP_AFTER)
        nvn_attr_sample("pump: after the command (all)", now_ns() - ps1);
    pump_sampling = 0;
    if (rc == RL_OK && sync_each_command() && !nvn_vk_flush(r)) {
        rl_log(RL_LOG_ERROR, "nvn", "the host device failed after %s; last %s", nvn_cmd_name(e->op), nvn_draw_last());
        if (gpu_trace)
            nvn_trace_ring_dump("the host device failed", 300);
        rc = nvn_vk_stop(r, "the host device failed after %s (last %s)", nvn_cmd_name(e->op), nvn_draw_last());
    }
    return rc;
}

static bool sched_flush(void *user) { return nvn_vk_flush(&((vk_run *)user)->r); }

/** @brief Notes the command the replay reaches in the frame trace's order file (nvn_trace_order). */
static void sched_note(void *user, const nvn_cmd *e, uint32_t pos, uint32_t value, bool met)
{
    replay *r = &((vk_run *)user)->r;
    r->pos = pos;
    r->seq = nvn_trace_order("command", nvn_cmd_name(e->op), r->queue, r->submit, pos, &e->x[1], 5, value, met);
}

static const uint32_t *sched_word(void *user, uint64_t addr) { return (const uint32_t *)(((vk_run *)user)->r.mem + addr); }

static bool sched_signaled(void *user, uint64_t sync)
{
    (void)user;
    return nvn_sync_is_signaled(sync);
}

/** @brief A run finished: its fence syncs are signaled with the batch being recorded, so later waits see them. */
static void sched_finished(void *user)
{
    replay *r = &((vk_run *)user)->r;
    nvn_label_finish(r);
    for (uint32_t i = 0; i < r->nsyncs; i++)
        nvn_sync_signal_at(r->syncs[i], nvn_vk_submitted() + 1);
}

/**
 * @brief Whether the event word at addr is settled: the device work that writes it is waited for (and nothing else), so
 * the flush before an event wait or signal is skipped. RELIFT_NVN_EVENT_FLUSH=1 keeps the flush before every event, for an A/B.
 */
static bool sched_settled(void *user, uint64_t addr, bool signal)
{
    (void)user;
    static int always = -1;
    if (always < 0) {
        const char *e = getenv("RELIFT_NVN_EVENT_FLUSH");
        always = e && *e == '1';
    }
    /* a wait reads the word after the signals queued for it (land) */
    if (!signal && !nvn_vk_land_word(sched_word(user, addr)))
        return false;
    /* waits for the device work that writes the word, and for nothing else */
    return !always && event_settled(addr, signal);
}

static bool sched_defer(void *user, const uint32_t *word, uint32_t value, bool add)
{
    (void)user;
    return land_defer(word, value, add);
}

static const nvn_sched_ops sched_ops = { sched_exec,     sched_flush,    sched_word,  sched_note,
                                         sched_signaled, sched_finished, sched_settled, sched_defer, NULL };

/**
 * @brief The observers of single commands that stay as they are for a run once read (kind and op times from the
 * environment, the stats, debug labels), answered from a cache instead of three calls into other files per packet.
 * Their writers call nvn_vk_packet_observers_changed, which bumps the generation the cache was made in; the
 * observers that switch at any time (attribution, call counts, trace, watch) are plain loads, read every packet.
 */
static uint64_t packet_gen = 1, packet_cache;

void nvn_vk_packet_observers_changed(void) { __atomic_add_fetch(&packet_gen, 1, __ATOMIC_ACQ_REL); }

static inline __attribute__((always_inline)) bool packet_observed(void)
{
    uint64_t gen = __atomic_load_n(&packet_gen, __ATOMIC_ACQUIRE), c = __atomic_load_n(&packet_cache, __ATOMIC_ACQUIRE);
    if (__builtin_expect(c >> 1 != gen, 0)) {
        c = gen << 1 | (uint64_t)(kind_on() || op_times_on() || nvn_stats_on() || nvn_label_on());
        __atomic_store_n(&packet_cache, c, __ATOMIC_RELEASE);
    }
    return (c & 1) || NVN_ATTR_ON() || nvn_vk_count_on || nvn_trace_active || nvn_trace_watching;
}

bool nvn_vk_packet_observed(void) { return packet_observed(); }

/** @brief A leading fast store paid the UBO barrier and established this queue's pools and replay context.
 * Batch the rest until the existing yield boundary. A full command still pays the owed chunk check. */
static int sched_packet(nvn_sched_run *run)
{
    /* Joined commands must traverse the scheduler skip, never the owner store packet. */
    if (run->pos < ((vk_run *)run->user)->skip_to)
        return RL_OK;
    if (!pump_gate.run || pump_gate.run >= NVN_STORE_FAST_RUN_MAX || !op_store_only(run->items[run->pos + 1].e->op))
        return RL_OK;
    if (packet_observed() || nvn_pool_migrations_due())
        return RL_OK;
    uint32_t left = run->n - run->pos - 1;
    uint32_t room = NVN_STORE_FAST_RUN_MAX - pump_gate.run;
    replay *r = &((vk_run *)run->user)->r;
    int rc;
    uint32_t count = nvn_state_packet(r, run->items + run->pos + 1, left < room ? left : room, &rc);
    /* Packet stores are consecutive state commands, not a range boundary.
     * Otherwise the next draw sees a false gap and closes the open query
     * only in serial replay (a joined range visits every scheduler item). */
    if (rng.in && rng.user == run->user && rng.pos == run->pos) {
        rng.pos += count;
        rng.cmds += count;
    }
    run->pos += count;
    pump_gate.run += count;
    srun.cur += count;
    store_fast_n += count;
    tm.cmds += count;
    ab.cmds += count;
    r->pos = run->pos;
    watch_op = run->items[run->pos].e->op;
    nvn_span_cmd(watch_op);
    return rc;
}

/**
 * @brief sched_note for the direct pump: the same r->pos and r->seq, with nvn_trace_order called only while a frame
 * trace is on (nvn_trace_order's own first step is the same acquire load, returning 0 when it is off).
 */
static inline __attribute__((always_inline)) void sched_note_direct(void *user, const nvn_cmd *e, uint32_t pos,
                                                                     uint32_t value, bool met)
{
    replay *r = &((vk_run *)user)->r;
    r->pos = pos;
    r->seq = __atomic_load_n(&nvn_trace_active, __ATOMIC_ACQUIRE)
                 ? nvn_trace_order("command", nvn_cmd_name(e->op), r->queue, r->submit, pos, &e->x[1], 5, value, met)
                 : 0;
}

static const nvn_sched_ops sched_ops_direct = { sched_exec,     sched_flush,    sched_word,    sched_note_direct,
                                                sched_signaled, sched_finished, sched_settled, sched_defer, sched_packet };

/** @brief Pumps passed to the direct loop (sched_pump_direct), counted for the A/B's engaged line. */
static uint64_t sched_direct_pumps;

/**
 * @brief RELIFT_NVN_SCHED_DIRECT (on; 0 off; always on in player packages): the replay pumps the scheduler through
 * an inline copy of its loop over the constant sched_ops_direct (nvn_sched_loop.h), so the step from one command to
 * the next makes no indirect call and calls nvn_trace_order only while a frame trace is on. Same items, same order,
 * same r->pos and r->seq, same notes while tracing.
 */
static bool sched_direct_on(void)
{
#if defined(RL_NO_DEBUG_STUB)
    return true;
#else
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_SCHED_DIRECT", &on, &is_ab) == 1;
#endif
}

static int sched_pump_direct(nvn_sched *s, nvn_sched_run **done)
{
    sched_direct_pumps++;
    nvn_stat_add(&nvn_ab_engaged, 1);
    return nvn_sched_pump_inline(s, &sched_ops_direct, done);
}

uint64_t nvn_vk_sched_direct_pumps(void) { return sched_direct_pumps; }

/** @brief Signals the fence syncs of the finished runs, frees them, and returns the first stop a pump found. */
static void finish_runs(nvn_sched_run *done)
{
    while (done) {
        nvn_sched_run *next = done->next;
        vk_run *u = done->user;
        for (uint32_t i = 0; i < u->r.nsyncs; i++)
            nvn_sync_signal(u->r.syncs[i]);
        if (u->deferred.n || u->deferred.producer)
            nvn_deferred_drop(&u->deferred);
        nvn_cmdset_release(u->held);
        free(u);
        nvn_sched_run_free(done);
        done = next;
    }
}


/** @brief This thread's page fault counts. */
typedef struct {
    uint64_t minor, major;
} thread_faults;

/** @brief Reads this thread's page faults; zeros where the host has no per-thread resource use (Windows, Apple). */
static void thread_rusage(thread_faults *f)
{
#ifdef RUSAGE_THREAD
    struct rusage u;
    getrusage(RUSAGE_THREAD, &u);
    f->minor = (uint64_t)u.ru_minflt;
    f->major = (uint64_t)u.ru_majflt;
#else
    f->minor = f->major = 0;
#endif
}

/**
 * @brief Gives every queued run the calling guest thread's context: a run replays on the thread that pumps it, and
 * replay calls driver code and writes scratch bytes below the context's stack pointer (view reads, getters), which
 * must not be another guest thread's, one that may be running guest code meanwhile. Under nvn_lock.
 */
static void bind_runs(rl_ctx *c, const uint8_t *mem)
{
    for (nvn_sched_run *r = sched.head; r; r = r->next) {
        if (!r->present_barrier) {
            vk_run *u = r->user;
            u->r.c = c;
            u->r.mem = mem;
        }
    }
}

/**
 * @brief Pumps the schedule on this thread until no run another thread queued meanwhile (lp_take) is left unpumped;
 * the finished runs, in order, in *done.
 */
static int pump_all(rl_ctx *c, const uint8_t *mem, nvn_sched_run **done)
{
    nvn_sched_run *tail = NULL;
    *done = NULL;
    rl_ctx *was_c = t_pump.c;
    const uint8_t *was_mem = t_pump.mem;
    t_pump.c = c;
    t_pump.mem = mem;
    t_pump.depth++;
    int rc;
    for (;;) {
        lp.repump = false;
        nvn_sched_run *d = NULL;
        rc = !sched.head ? RL_OK : sched_direct_on() ? sched_pump_direct(&sched, &d) : nvn_sched_pump(&sched, &sched_ops, &d);
        if (d) {
            if (tail)
                tail->next = d;
            else
                *done = d;
            for (tail = d; tail->next; tail = tail->next)
                ;
        }
        if (rc != RL_OK || !lp.repump)
            break;
        bind_runs(c, mem);
    }
    atomic_store(&queue_runs_parked, sched.head != NULL);
    t_pump.depth--;
    t_pump.c = was_c;
    t_pump.mem = was_mem;
    if (rc != RL_OK && c->pend.kind != RL_PEND_EXIT_PROCESS)
        rc = nvn_vk_fatal(c, "a queued replay failed without a guest stop");
    return rc;
}

/** @brief Lets go of the lock taken by nvn_lock or, queueing for a fence wait's thread, by lp_take. */
static void run_unlock(bool queued)
{
    if (queued)
        lp_release();
    else
        nvn_unlock();
}

static bool queue_replay_failed(uint64_t queue)
{
    for (const nvn_sched_run *r = sched.head; r; r = r->next)
        if (r->queue == queue)
            return r->failed;
    return false;
}

int nvn_vk_run(rl_ctx *c, const uint8_t *mem, uint64_t queue, const nvn_cmdset *s)
{
    return nvn_vk_run_items(c, mem, queue, s, NULL, 0, NULL);
}

int nvn_vk_run_items(rl_ctx *c, const uint8_t *mem, uint64_t queue, const nvn_cmdset *s,
                     struct nvn_sched_item **prepared, uint32_t n, nvn_deferred_snap *snap)
{
    nvn_warm_activity(false);
#if defined(RL_CHECKS) && !defined(_WIN32)
    /* Recorder-unit fixtures also install fake devices. Arm differential
     * recording only when a fixture enters the real NVN replay path. */
    if (getenv("NVN_FIXTURE_TRACE") && !getenv("NVN_DIFF_TRACE") &&
        setenv("NVN_DIFF_TRACE", getenv("NVN_FIXTURE_TRACE"), 1)) {
        static const char why[] = "cannot enable NVN fixture tracing";
        rl_check_fail("nvn", why);
    }
#endif
    nvn_sched_item *items = prepared ? *prepared : NULL;
    if (!up(c)) {
        nvn_sched_items_release(items, n);
        free(items);
        return NVN_PENDING();
    }
    nvn_pace_settle();
    uint64_t bad;
    bool adjacent = nvn_async_adjacent_submit(queue);
    bool queued = lp_take("nvn_vk_run");
    if (!queued && !lock_held_here())
        nvn_lock();
    if (queue_replay_failed(queue)) {
        nvn_sched_items_release(items, n);
        free(items);
        run_unlock(queued);
        return c->pend.kind ? RL_PENDING : rl_pend_exit_thread(c);
    }
    replay probe = { .c = c, .mem = mem, .s = s };
    if (!prepared && nvn_sched_flatten(s, &items, &n, &bad)) {
        char why[400] = "";
        nvn_cmdset_gone_note(bad, why, sizeof why);
        int rc = nvn_vk_stop(&probe, "a call of command handle 0x%llx, which is not a command set relift made%s%s",
                             (unsigned long long)bad, *why ? ": " : "", why);
        run_unlock(queued);
        return rc;
    }
    bool produces = false;
    for (uint32_t i = 0; i < n; i++) {
        if (items[i].e->op == NVN_CMD_REPORT_VALUE || items[i].e->op == NVN_CMD_REPORT_COUNTER)
            produces = true;
        if (items[i].e->op == NVN_CMD_FENCE_SYNC)
            nvn_sync_fenced(items[i].e->x[1]);
        if (items[i].e->op == NVN_CMD_SIGNAL_EVENT || items[i].e->op == NVN_CMD_WAIT_EVENT ||
            items[i].e->op == NVN_CMD_WAIT_SYNC || items[i].e->op == NVN_CMD_REPORT_VALUE ||
            items[i].e->op == NVN_CMD_REPORT_COUNTER)
            adjacent = false;
    }
    if (kind_on() && repeat_on())
        repeat_note(items, n, g.presents);
    vk_run *u = calloc(1, sizeof *u);
    nvn_gfx *st = state_of(queue);
    if (!u || !st || !nvn_sched_add(&sched, queue, items, n, u)) {
        free(u);
        nvn_sched_items_release(items, n);
        free(items);
        run_unlock(queued);
        return nvn_vk_fatal(c, st ? "out of memory queueing a submit" : "more than %u queues", MAX_QUEUES);
    }
    static uint64_t submits;
    u->r = (replay){ .c = c, .mem = mem, .s = s, .st = st, .queue = queue, .submit = ++submits };
    if (snap && (snap->n || snap->producer)) {
        u->deferred = *snap;
        u->deferred.indirect = NULL;
        u->r.deferred = &u->deferred;
        *snap = (nvn_deferred_snap){ .indirect = snap->indirect };
    }
    if (produces)
        nvn_deferred_producer(&u->deferred);
    u->items = items;
    u->nitems = n;
    u->held = s;
    nvn_cmdset_hold(s);
    uint64_t what[1] = { n };
    nvn_trace_order("submit", "nvnQueueSubmitCommands", queue, u->r.submit, 0, what, 1, 0, true);
    if (queued) {
        /* The thread waiting for the fence replays it with its own context (no scratch below this thread's stack
         * pointer) after the command it waits in, and submits it as this call would have. */
        u->r.c = lp.c;
        u->r.mem = lp.mem;
        lp.repump = true;
        lp.submit = true;
        lp_release();
        return RL_OK;
    }
    nvn_sched_run *done = NULL;
    bind_runs(c, mem);
    int64_t t0 = now_ns();
    uint64_t w0 = thr_wait_ns;
    struct timespec c0, c1;
    thread_faults u0, u1;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0);
    thread_rusage(&u0);
    uint64_t i0 = kind_on() ? nvn_vk_thread_insns() : 0;
    uint64_t m0[2] = { 0, 0 };
    if (kind_on())
        nvn_vk_thread_misses(m0);
    nvn_vkcalls_replay_thread();
    if (NVN_ATTR_ON())
        nvn_attr_begin("replay: pump");
    int rc = pump_all(c, mem, &done);
    if (NVN_ATTR_ON()) {
        nvn_attr_end();
        nvn_attr_begin("replay: submit");
    }
    adjacent = adjacent && !lp.submit && !sched.pending && done && !done->next && done->user == u;
    lp.submit = false;
    if (rc == RL_OK && !finish_queue_submit(&u->r, adjacent, n * sizeof(nvn_cmd)))
        rc = nvn_vk_fatal(c, "the host device failed a submit");
    if (NVN_ATTR_ON())
        nvn_attr_end();
    if (kind_on()) {
        ks.insns += nvn_vk_thread_insns() - i0;
        uint64_t m1[2];
        nvn_vk_thread_misses(m1);
        ks.l1d += m1[0] - m0[0];
        ks.llc += m1[1] - m0[1];
    }
    tm.run_ns += (uint64_t)(now_ns() - t0);
    tm.replay_ns += (uint64_t)(now_ns() - t0);
    tm.replay_wait_ns += thr_wait_ns - w0;
    if (tline_on())
        tline_put("R %lld %lld %ld\n", (long long)t0, (long long)now_ns(), tline_tid());
    ab.run_ns += (uint64_t)(now_ns() - t0);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);
    thread_rusage(&u1);
    tm.run_cpu_ns += (uint64_t)((c1.tv_sec - c0.tv_sec) * 1000000000ll + (c1.tv_nsec - c0.tv_nsec));
    ab.cpu_ns += (uint64_t)((c1.tv_sec - c0.tv_sec) * 1000000000ll + (c1.tv_nsec - c0.tv_nsec));
    tm.run_minflt += (uint64_t)(u1.minor - u0.minor);
    tm.run_majflt += (uint64_t)(u1.major - u0.major);
    nvn_gpuprof_span(SPAN_REPLAY, t0, now_ns());
    tm.runs++;
    nvn_trace('U', (uint64_t)(now_ns() - t0), n, 0);
    nvn_unlock();
    if (rc == RL_OK)
        finish_runs(done);
    return rc;
}

int nvn_vk_queue_sync(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t sync, bool wait)
{
    if (!up(c))
        return NVN_PENDING();
    nvn_lock();
    if (queue_replay_failed(queue)) {
        nvn_unlock();
        return c->pend.kind ? RL_PENDING : rl_pend_exit_thread(c);
    }
    bool behind = wait ? !nvn_sync_is_signaled(sync) : nvn_sched_queue_busy(&sched, queue);
    if (!behind) {
        if (!wait)
            nvn_sync_signal_at(sync, nvn_vk_fence_seq());
        nvn_unlock();
        return RL_OK;
    }
    vk_run *u = calloc(1, sizeof *u);
    nvn_sched_item *items = calloc(1, sizeof *items);
    nvn_gfx *st = state_of(queue);
    if (!u || !items || !st) {
        free(u);
        free(items);
        nvn_unlock();
        return nvn_vk_fatal(c, "out of memory queueing a queue's %s", wait ? "wait sync" : "fence sync");
    }
    u->own.op = wait ? NVN_CMD_WAIT_SYNC : NVN_CMD_FENCE_SYNC;
    u->own.x[1] = sync;
    items[0].e = &u->own;
    u->r = (replay){ .c = c, .mem = mem, .st = st, .queue = queue };
    if (!wait)
        nvn_sync_fenced(sync);
    if (!nvn_sched_add(&sched, queue, items, 1, u)) {
        free(u);
        free(items);
        nvn_unlock();
        return nvn_vk_fatal(c, "out of memory queueing a queue's sync");
    }
    nvn_sched_run *done = NULL;
    bind_runs(c, mem);
    int64_t t0 = now_ns();
    uint64_t w0 = thr_wait_ns;
    uint64_t i0 = kind_on() ? nvn_vk_thread_insns() : 0;
    int rc = pump_all(c, mem, &done);
    if (kind_on())
        ks.insns += nvn_vk_thread_insns() - i0;
    if (rc == RL_OK && lp.submit) {
        lp.submit = false;
        if (!nvn_vk_submit(&u->r))
            rc = nvn_vk_fatal(c, "the host device failed a submit");
    }
    tm.replay_ns += (uint64_t)(now_ns() - t0);
    tm.replay_wait_ns += thr_wait_ns - w0;
    if (tline_on())
        tline_put("R %lld %lld %ld\n", (long long)t0, (long long)now_ns(), tline_tid());
    nvn_unlock();
    if (rc == RL_OK)
        finish_runs(done);
    return rc;
}

static int pump_parked(rl_ctx *c, const uint8_t *mem, bool submit)
{
    if (!__atomic_load_n(&sched.pending, __ATOMIC_ACQUIRE))
        return RL_OK;
    /* the guest's writes before this call may be read by the replay it moves */
    nvn_watch_guest_sync();
    if (lp_take("nvn_vk_pump")) {
        /* The thread waiting for the fence is pumping: it pumps again for what this one would have moved. */
        lp.repump = true;
        lp.submit |= submit;
        lp_release();
        return RL_OK;
    }
    if (!lock_held_here())
        nvn_lock();
    nvn_sched_run *done = NULL;
    bind_runs(c, mem);
    int64_t t0 = now_ns();
    uint64_t w0 = thr_wait_ns;
    uint64_t i0 = kind_on() ? nvn_vk_thread_insns() : 0;
    int rc = pump_all(c, mem, &done);
    if (kind_on())
        ks.insns += nvn_vk_thread_insns() - i0;
    if (rc == RL_OK && (lp.submit || (submit && g_recording))) {
        lp.submit = false;
        replay probe = { .c = c, .mem = mem };
        if (!nvn_vk_submit(&probe))
            rc = nvn_vk_fatal(c, "the host device failed a submit");
    }
    tm.replay_ns += (uint64_t)(now_ns() - t0);
    tm.replay_wait_ns += thr_wait_ns - w0;
    if (tline_on())
        tline_put("R %lld %lld %ld\n", (long long)t0, (long long)now_ns(), tline_tid());
    nvn_unlock();
    if (rc == RL_OK)
        finish_runs(done);
    return rc;
}

void nvn_vk_pump(rl_ctx *c, const uint8_t *mem) { (void)pump_parked(c, mem, false); }
void nvn_vk_submit_parked(rl_ctx *c, const uint8_t *mem) { (void)pump_parked(c, mem, true); }

uint64_t nvn_vk_queue_watermark(uint64_t queue)
{
    if (nvn_vk_lost_text())
        return 0;
    for (const nvn_sched_run *r = sched.head; r; r = r->next)
        if (r->queue == queue)
            return (r->waiting || r->present_barrier) && !r->failed ? sched.posted : 0;
    return 0;
}

static _Atomic uint64_t replay_exits, replay_waits, replay_warn_ns = 5000000000ull;

uint64_t nvn_vk_replay_exit_epoch(void) { return atomic_load(&replay_exits); }
static void replay_exit(void) { atomic_fetch_add(&replay_exits, 1); }

uint64_t nvn_vk_replay_waits(void) { return atomic_load(&replay_waits); }
#ifdef RL_CHECKS
static pthread_mutex_t replay_test_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t replay_test_cv = PTHREAD_COND_INITIALIZER;

void nvn_vk_replay_warn_ns_for_test(uint64_t ns) { atomic_store(&replay_warn_ns, ns); }

bool nvn_vk_await_replay_waits_for_test(uint64_t count, unsigned ms)
{
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_nsec += (long)(ms % 1000) * 1000000;
    end.tv_sec += ms / 1000 + end.tv_nsec / 1000000000;
    end.tv_nsec %= 1000000000;
    pthread_mutex_lock(&replay_test_mu);
    while (nvn_vk_replay_waits() < count && !pthread_cond_timedwait(&replay_test_cv, &replay_test_mu, &end)) {
    }
    bool ready = nvn_vk_replay_waits() >= count;
    pthread_mutex_unlock(&replay_test_mu);
    return ready;
}
#endif

static void count_replay_wait(void)
{
    atomic_fetch_add(&replay_waits, 1);
#ifdef RL_CHECKS
    pthread_mutex_lock(&replay_test_mu);
    pthread_cond_broadcast(&replay_test_cv);
    pthread_mutex_unlock(&replay_test_mu);
#endif
}

typedef struct queue_replay_wait {
    rl_ctx *c;
    const uint8_t *mem;
    uint64_t queue, point, progress;
    bool parked;
    int rc;
} queue_replay_wait;

static bool queue_parked_through(uint64_t queue, uint64_t point)
{
    for (const nvn_sched_run *r = sched.head; r && r->ticket <= point; r = r->next)
        if (r->queue == queue)
            return !r->failed;
    return false;
}

int nvn_vk_present_barrier(rl_ctx *c, uint64_t queue, nvn_sched_run **out)
{
    *out = NULL;
    if (!atomic_load(&queue_runs_parked))
        return RL_OK;
    nvn_lock();
    bool busy = nvn_vk_queue_watermark(queue) != 0, added = false;
    if (busy && (added = nvn_sched_add(&sched, queue, NULL, 0, NULL))) {
        *out = sched.tail;
        (*out)->present_barrier = true;
        atomic_fetch_add(&present_barriers, 1);
        (*out)->present_exit_epoch = nvn_vk_replay_exit_epoch();
    }
    nvn_unlock();
    if (added && !rl_at_process_exit(replay_exit))
        return nvn_vk_fatal(c, "nvnQueuePresentTexture: could not register the replay wait's process-exit callback");
    return !busy || added ? RL_OK : nvn_vk_fatal(c, "nvnQueuePresentTexture: could not allocate a replay barrier");
}

static int present_barrier_check(const nvn_sched_run *barrier, bool *ready)
{
    int rc = RL_OK;
    *ready = true;
    nvn_lock();
    for (const nvn_sched_run *r = sched.head; r && r != barrier; r = r->next)
        if (r->queue == barrier->queue) {
            *ready = false;
            if (r->failed)
                rc = RL_PENDING;
            break;
        }
    nvn_unlock();
    return rc;
}

int nvn_vk_present_ready(rl_ctx *c, const uint8_t *mem, const nvn_sched_run *barrier, bool *ready)
{
    if (nvn_vk_replay_exit_epoch() != barrier->present_exit_epoch)
        return rl_pend_exit_thread(c);
    if (nvn_vk_lost_text())
        return nvn_vk_fatal(c, "nvnQueuePresentTexture: the host device was lost before presenting");
    int rc = present_barrier_check(barrier, ready);
    if (rc != RL_OK || *ready)
        return rc;
    rc = pump_parked(c, mem, true);
    return rc == RL_OK ? present_barrier_check(barrier, ready) : rc;
}

static void present_barrier_drop(nvn_sched_run *barrier)
{
    nvn_lock();
    nvn_sched_run *prev = NULL;
    for (nvn_sched_run *r = sched.head; r && r != barrier; r = r->next)
        prev = r;
    nvn_sched_unlink(&sched, prev, barrier);
    nvn_sched_run_free(barrier);
    atomic_store(&queue_runs_parked, sched.head != NULL);
    nvn_unlock();
}

static void queue_replay_poll(void *arg)
{
    queue_replay_wait *w = arg;
    nvn_lock();
    bool parked = queue_parked_through(w->queue, w->point);
    nvn_unlock();
    w->rc = parked ? pump_parked(w->c, w->mem, true) : RL_OK;
    nvn_lock();
    w->parked = queue_parked_through(w->queue, w->point);
    w->progress = sched.progress;
    nvn_unlock();
}

static void queue_replay_settle(void *arg)
{
    queue_replay_wait *w = arg;
    replay r = { .c = w->c, .mem = w->mem };
    nvn_lock();
    nvn_bound_guest_sync = true;
    bool complete = nvn_vk_flush(&r) && nvn_vk_settle();
    nvn_bound_guest_sync = false;
    nvn_unlock();
    if (complete)
        nvn_mirror_land_synced();
}

static int queue_replay_job(rl_ctx *c, queue_replay_wait *w, nvn_async_fn fn, bool post)
{
    if (post && !nvn_async_post_wait("nvnQueueFinish", fn, w))
        return rl_guest_fatal(c, "nvn", "nvnQueueFinish: could not post a replay wait to the render worker");
    if (!post)
        fn(w);
    if (w->rc == RL_PENDING && post && !c->pend.kind && w->c->pend.kind)
        c->pend = w->c->pend;
    return w->rc;
}

int nvn_vk_wait_queue_replay(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t point, const char *entry)
{
    if (!point)
        return RL_OK;
    uint64_t exits = atomic_load(&replay_exits);
    if (!rl_at_process_exit(replay_exit))
        return rl_guest_fatal(c, "nvn", "%s: could not register the replay wait's process-exit callback", entry);
    bool post = nvn_render_thread_on() && !nvn_async_on_worker();
    rl_ctx *snap = post ? nvn_async_snapshot(c) : c;
    if (!snap)
        return rl_guest_fatal(c, "nvn", "%s: could not allocate a render worker context", entry);
    queue_replay_wait w = { .c = snap, .mem = mem, .queue = queue, .point = point };
    uint64_t since = (uint64_t)now_ns(), runs = 0, jobs = 0, signals = 0, submitted = 0;
    bool warned = false, counted = false;
    int rc;
    for (;;) {
        if (c->pend.kind) {
            rc = RL_PENDING;
            break;
        }
        if (atomic_load(&replay_exits) != exits) {
            rc = rl_pend_exit_thread(c);
            break;
        }
        rc = queue_replay_job(c, &w, queue_replay_poll, post);
        if (rc != RL_OK || !w.parked)
            break;
        uint64_t now = (uint64_t)now_ns(), async = nvn_async_guest_progress();
        uint64_t cpu = nvn_event_cpu_signals(), vk = nvn_vk_submitted();
        if (!counted || w.progress != runs || async != jobs || cpu != signals || vk != submitted) {
            since = now;
            runs = w.progress;
            jobs = async;
            signals = cpu;
            submitted = vk;
        } else if (!warned && now - since >= atomic_load(&replay_warn_ns)) {
            rl_log(RL_LOG_WARN, "nvn", "%s: queue 0x%llx replay stalled behind an event or sync; still waiting", entry,
                   (unsigned long long)queue);
            warned = true;
        }
        if (!counted) {
            count_replay_wait();
            counted = true;
        }
        nvn_core_leave();
        nanosleep(&(const struct timespec){ .tv_nsec = 1000000 }, NULL);
        nvn_core_return();
    }
    if (post)
        free(snap);
    return rc;
}

int nvn_vk_finish_replayed(rl_ctx *c, const uint8_t *mem)
{
    bool post = nvn_render_thread_on() && !nvn_async_on_worker();
    rl_ctx *snap = post ? nvn_async_snapshot(c) : c;
    if (!snap)
        return rl_guest_fatal(c, "nvn", "nvnQueueFinish: could not allocate a render worker context");
    queue_replay_wait w = { .c = snap, .mem = mem };
    int rc = queue_replay_job(c, &w, queue_replay_settle, post);
    if (post)
        free(snap);
    return rc;
}

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/** @brief Bytes per texel of an integer color format (which a blit cannot convert), 0 for every other format. */
static uint32_t integer_texel_bytes(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_UINT:
    case VK_FORMAT_R8_SINT: return 1;
    case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R16_UINT:
    case VK_FORMAT_R16_SINT: return 2;
    case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32_SINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: return 4;
    case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32_SINT: return 8;
    case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_R32G32B32A32_SINT: return 16;
    default: return 0;
    }
}

/**
 * @brief A color image of v's size in RGBA8 holding v's level 0: blitted for other float and normalized formats, and
 * copied bit for bit for 4-byte integer formats (a blit cannot convert integers). False for integer formats of
 * other sizes.
 */
static bool blit_rgba8(replay *r, vimg *v, VkImage *img, VkDeviceMemory *memory, const char *tool)
{
    uint32_t int_bytes = integer_texel_bytes(v->format);
    if (int_bytes && int_bytes != 4)
        return false;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = VK_FORMAT_R8G8B8A8_UNORM,
                             .extent = { v->d.width, v->d.height, 1 },
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements req;
    *img = NULL;
    *memory = NULL;
    if (VK(vkCreateImage)(g.dev, &ci, NULL, img) != VK_SUCCESS)
        return false;
    VK(vkGetImageMemoryRequirements)(g.dev, *img, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, memory) != VK_SUCCESS ||
        VK(vkBindImageMemory)(g.dev, *img, *memory, 0) != VK_SUCCESS)
        return false;
    if (!nvn_vk_begin_report(r, tool))
        return false;
    VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = *img,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
    if (int_bytes) {
        VkImageCopy ic = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                           .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                           .extent = { v->d.width, v->d.height, 1 } };
        VK(vkCmdCopyImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, *img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    } else {
        VkImageBlit b = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .srcOffsets = { { 0, 0, 0 }, { (int32_t)v->d.width, (int32_t)v->d.height, 1 } },
                          .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)v->d.width, (int32_t)v->d.height, 1 } } };
        VK(vkCmdBlitImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, *img, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                           VK_FILTER_NEAREST);
    }
    nvn_vk_barrier(g.cb);
    return true;
}

/** @brief See nvn_vk.h. */
uint8_t *nvn_vk_read_rgba8(replay *r, vimg *v)
{
    if (v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return NULL;
    bool direct = v->format == VK_FORMAT_R8G8B8A8_UNORM || v->format == VK_FORMAT_R8G8B8A8_SRGB;
    uint64_t bytes = (uint64_t)v->d.width * v->d.height * 4;
    staging s;
    VkImage tmp = NULL;
    VkDeviceMemory tmp_mem = NULL;
    uint8_t *px = malloc(bytes);
    if (!px || !nvn_vk_readback_new(&s, bytes)) {
        free(px);
        return NULL;
    }
    bool ok = direct ? nvn_vk_begin_report(r, "diagnostic RGBA readback")
                     : blit_rgba8(r, v, &tmp, &tmp_mem, "diagnostic RGBA conversion");
    if (ok) {
        VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                  .imageExtent = { v->d.width, v->d.height, 1 } };
        VK(vkCmdCopyImageToBuffer)(g.cb, direct ? v->image : tmp, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &bic);
        nvn_vk_barrier(g.cb);
        ok = nvn_vk_flush(r);
    }
    if (ok)
        ok = nvn_vk_read_bytes(px, s.map, bytes);
    nvn_vk_staging_free(&s);
    if (tmp)
        VK(vkDestroyImage)(g.dev, tmp, NULL);
    if (tmp_mem)
        VK(vkFreeMemory)(g.dev, tmp_mem, NULL);
    if (!ok) {
        free(px);
        return NULL;
    }
    return px;
}

/**
 * @brief The readback of the presented image, kept between presents: a host buffer in cached memory when the host
 * has it (CPU reads of uncached write-combined memory run at a fraction of the speed of cached ones), the image
 * copied into it, and the RGB frame converted from it. One of each exists; nvn_present uses them under g.lock.
 */
static struct {
    staging s;
    bool coherent;
    uint8_t *rgb;
    size_t rgb_cap;
} pres_buf;

/** @brief Makes the present readback buffer at least bytes big, in cached host memory when there is some. */
static bool present_buffer(uint64_t bytes)
{
    if (pres_buf.s.buf && pres_buf.s.size >= bytes)
        return true;
    if (pres_buf.s.buf)
        nvn_vk_staging_free(&pres_buf.s);
    memset(&pres_buf.s, 0, sizeof pres_buf.s);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = bytes,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &pres_buf.s.buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, pres_buf.s.buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    pres_buf.coherent = false;
    if (t >= 0)
        pres_buf.coherent = (g.memprops.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    else
        pres_buf.coherent = (t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) >= 0;
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    void *p = NULL;
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &pres_buf.s.memory) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, pres_buf.s.buf, pres_buf.s.memory, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, pres_buf.s.memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        nvn_vk_staging_free(&pres_buf.s);
        memset(&pres_buf.s, 0, sizeof pres_buf.s);
        return false;
    }
    pres_buf.s.map = p;
    pres_buf.s.size = bytes;
    return true;
}

/**
 * @brief Copies v's level 0 into the present buffer as RGBA8 (RGBA8 images straight, other color formats through a
 * blit) and makes it visible to the CPU. NULL when it cannot (a depth image or a failed submit).
 */
static uint8_t *present_readback(replay *r, vimg *v)
{
    if (v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return NULL;
    bool direct = v->format == VK_FORMAT_R8G8B8A8_UNORM || v->format == VK_FORMAT_R8G8B8A8_SRGB;
    uint64_t bytes = (uint64_t)v->d.width * v->d.height * 4;
    if (!present_buffer(bytes))
        return NULL;
    VkImage tmp = NULL;
    VkDeviceMemory tmp_mem = NULL;
    bool ok = direct ? nvn_vk_begin_report(r, NULL) : blit_rgba8(r, v, &tmp, &tmp_mem, NULL);
    if (ok) {
        VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                  .imageExtent = { v->d.width, v->d.height, 1 } };
        VK(vkCmdCopyImageToBuffer)(g.cb, direct ? v->image : tmp, VK_IMAGE_LAYOUT_GENERAL, pres_buf.s.buf, 1, &bic);
        nvn_vk_barrier(g.cb);
        ok = nvn_vk_flush(r);
    }
    if (tmp)
        VK(vkDestroyImage)(g.dev, tmp, NULL);
    if (tmp_mem)
        VK(vkFreeMemory)(g.dev, tmp_mem, NULL);
    if (!ok)
        return NULL;
    rlvk_buf view = { .memory = (rlvk_handle)(uintptr_t)pres_buf.s.memory, .coherent = pres_buf.coherent };
    uint8_t *copy = malloc(bytes);
    if (!copy || rl_vkdev_read_begin(rl_vkdev(), &view) != RLVK_SUCCESS) {
        free(copy);
        return NULL;
    }
    memcpy(copy, pres_buf.s.map, bytes);
    rl_vkdev_read_end();
    return copy;
}

/**
 * @brief Whether a present hands its copy over unfinished (present_to_slot). RELIFT_NVN_PRESENT_WAIT=1 waits for it,
 * as before, for an A/B.
 */
static bool present_queued(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_PRESENT_WAIT");
        on = !(e && *e == '1');
    }
    return on;
}

/**
 * @brief Copies the crop rectangle of v's level 0 into a presenter slot's image on the GPU (RGBA8 images straight,
 * other color formats through a blit). The slot ends in TRANSFER_SRC_OPTIMAL. With the timeline semaphore the copy is
 * submitted and *after is the value it signals, for the presenter's GPU work to wait on: the console's present queues
 * the frame and returns, so the game's thread does not wait for its frame here. Without it (*after 0) the copy is
 * waited for. *host says the host signals that value, so the presenter waits for it on the CPU.
 */
static bool present_to_slot(replay *r, vimg *v, const uint32_t rect[4], const rl_present_slot *s, uint64_t *after,
                             uint64_t frame, bool *host)
{
    *after = 0;
    *host = false;
    if (v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return false;
    VkImage native = NULL;
    uint32_t nrect[4];
    if (nvn_motion_native_shown(&native, nrect))
        rect = nrect;
    bool direct = native || v->format == VK_FORMAT_R8G8B8A8_UNORM || v->format == VK_FORMAT_R8G8B8A8_SRGB;
    VkImage tmp = NULL;
    VkDeviceMemory tmp_mem = NULL;
    bool ok = direct ? nvn_vk_begin_report(r, NULL) : blit_rgba8(r, v, &tmp, &tmp_mem, NULL);
    VkImage from = native ? native : direct ? v->image : tmp;
    VkImage slot = (VkImage)(uintptr_t)s->image;
    if (ok) {
        VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = slot,
                                    .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &ib);
        VkImageCopy ic = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                           .srcOffset = { (int32_t)rect[0], (int32_t)rect[1], 0 },
                           .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                           .extent = { rect[2], rect[3], 1 } };
        VK(vkCmdCopyImage)(g.cb, from, VK_IMAGE_LAYOUT_GENERAL, slot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
        if (nvn_flash_on() && !native)
            nvn_flash_present_record(r, from, rect, frame);
        if (nvn_diff_on() && !native)
            nvn_diff_present_record(r, from, rect, frame);
        ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &ib);
        nvn_gpuprof_mark("present copy");
        if (g.timeline_ok && !tmp && present_queued()) {
            ok = nvn_vk_submit(r) && submit_handed_to(g.timeline_value);
            if (ok) {
                *after = g.timeline_value;
                *host = g.timeline_host;
            }
        } else {
            ok = nvn_vk_flush(r);
        }
    }
    if (tmp)
        VK(vkDestroyImage)(g.dev, tmp, NULL);
    if (tmp_mem)
        VK(vkFreeMemory)(g.dev, tmp_mem, NULL);
    return ok;
}

#ifdef RL_NVN_BEGIN_TEST
#include "nvn_begin_check.h"

bool nvn_vk_test_present_slot(replay *r, vimg *v, VkImage image, uint64_t *after, bool *host)
{
    rl_present_slot slot = {.image = (uint64_t)(uintptr_t)image};
    return present_to_slot(r, v, (const uint32_t[]){0, 0, v->d.width, v->d.height}, &slot, after, 0, host);
}

void nvn_vk_test_begin_case(replay *r, vimg *v, nvn_begin_vk_case which)
{
    const VkImageSubresourceRange rr = range_of(v);
    switch (which) {
    case BEGIN_ASTC_GPU:
        (void)upload_astc_gpu(r, v, rr, 16, 4, 4);
        break;
    case BEGIN_ASTC_BC:
        (void)upload_astc_bc(r, v, rr, 16, 4, 4);
        break;
    case BEGIN_CLEAR_MSAA:
        (void)upload_multisample(r, v);
        break;
    case BEGIN_ALIAS_COPY: {
        vimg src = *v;
        uint64_t stamp = g.write_stamp;
        g.write_stamp = src.drawn = src.written = v->written + 1;
        vimg *aliases[] = { &src };
        v->aliases = aliases;
        v->naliases = 1;
        v->alias_epoch = g.alias_epoch + 1;
        (void)sync_from(r, v);
        g.write_stamp = stamp;
        v->aliases = NULL;
        v->naliases = 0;
        v->alias_epoch = 0;
        break;
    }
    case BEGIN_PRESENT_READBACK:
        free(present_readback(r, v));
        break;
    case BEGIN_PRESENT_SLOT: {
        uint64_t after;
        bool host;
        rl_present_slot slot = { 0 };
        (void)present_to_slot(r, v, (uint32_t[]){ 0, 0, v->d.width, v->d.height }, &slot, &after, 0, &host);
        break;
    }
    }
}

int nvn_vk_test_begin_command(replay *r, const nvn_cmd *cmd) { return run_cmd(r, cmd); }
#endif

/** @brief Capture the same RGBA source as present_to_slot when there is no presenter. */
static void present_watch_only(replay *r, vimg *v, const uint32_t rect[4], uint64_t frame)
{
    if (!nvn_flash_on() || v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return;
    bool direct = v->format == VK_FORMAT_R8G8B8A8_UNORM || v->format == VK_FORMAT_R8G8B8A8_SRGB;
    VkImage tmp = NULL;
    VkDeviceMemory tmp_mem = NULL;
    if (direct || blit_rgba8(r, v, &tmp, &tmp_mem, "flash present conversion")) {
        nvn_flash_present_record(r, direct ? v->image : tmp, rect, frame);
        /* Even if signature allocation failed, the conversion must finish before tmp is freed. */
        if (!tmp || nvn_vk_flush(r))
            nvn_flash_presented(r, frame);
    }
    if (tmp)
        VK(vkDestroyImage)(g.dev, tmp, NULL);
    if (tmp_mem)
        VK(vkFreeMemory)(g.dev, tmp_mem, NULL);
}

#define PRESENT_RATE_NS 5000000000ull

/**
 * @brief The display timeline of the presents, as the console's window queue keeps it. A present is shown at the
 * first vsync after it was made, after its GPU work finished (the console's display latches a buffer only once its
 * fence signaled) and after the one before it was shown, its interval apart. Presents return at once; the game waits
 * only when it asks for a window texture and none is free (nvn_pace_acquire), as dequeueing a buffer from the
 * console's NvSwapchain does: with n textures one is on screen and the game may hold at most n - 2 queued presents
 * not yet shown. The GPU end of a present's work is the time the reaper thread saw the guest timeline reach the
 * present's value. RELIFT_NVN_PACE=present waits at each present for its vsync instead (the older model, for A/B
 * runs); RELIFT_UNPACED=1 never waits.
 */
#define PACE_RING 16u
static struct {
    int mode; /* 0 unread, 1 queue, 2 present, 3 off */
    /** @brief Per present (k % PACE_RING): its earliest vsync by the present call, its interval, the guest timeline
     * value its GPU work signals (0: none to wait for) and when it is shown (0 until known). */
    int64_t call_at[PACE_RING], shown[PACE_RING];
    uint64_t value[PACE_RING], source[PACE_RING];
    uint32_t interval[PACE_RING];
    int64_t last;
    uint64_t n;
    /** @brief A lazy acquire's wait not yet taken (nvn_pace_settle), and the present it waits for. */
    bool deferred, display_only;
    uint64_t deferred_k;
} pace;

/** @brief The reaper: a thread that waits for each guest timeline value in turn and notes when it was reached. */
#define REAP_RING 1024u
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool started;
    uint64_t want, reached;
    int64_t at[REAP_RING];
} reap = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, false, 0, 0, { 0 } };

static void *reap_main(void *arg)
{
    rl_thread_name("relift-reap");
    (void)arg;
    pthread_mutex_lock(&reap.mu);
    for (;;) {
        while (reap.reached >= reap.want)
            pthread_cond_wait(&reap.cv, &reap.mu);
        uint64_t v = reap.reached + 1;
        pthread_mutex_unlock(&reap.mu);
        VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                   .semaphoreCount = 1,
                                   .pSemaphores = &g.timeline,
                                   .pValues = &v };
        if (submit_handed_to(v))
            (void)rl_vkdev_result(VK(vkWaitSemaphores)(g.dev, &wi, UINT64_MAX));
        int64_t t = now_ns();
        pthread_mutex_lock(&reap.mu);
        reap.at[v % REAP_RING] = t;
        reap.reached = v;
        pthread_cond_broadcast(&reap.cv);
    }
    return NULL;
}

static uint64_t reap_reached_now(void) { return __atomic_load_n(&reap.reached, __ATOMIC_ACQUIRE); }

/** @brief Starts the reaper on the way to value v without waiting, so it stamps v when the GPU gets there. */
static void reap_ask(uint64_t v)
{
    if (!v || !g.timeline_ok)
        return;
    pthread_mutex_lock(&reap.mu);
    if (!reap.started) {
        pthread_t th;
        reap.started = pthread_create(&th, NULL, reap_main, NULL) == 0;
        if (reap.started)
            pthread_detach(th);
    }
    if (v > reap.want) {
        reap.want = v;
        pthread_cond_broadcast(&reap.cv);
    }
    pthread_mutex_unlock(&reap.mu);
}

static int reap_early_on = -1;

/** @brief See pace_present. */
static int pace_reap_early(void) { return reap_early_on != 0; }

/** @brief The host time the guest timeline reached value v (waits for it); 0 without a timeline. */
static int64_t reaped_at(uint64_t v)
{
    if (!v || !g.timeline_ok)
        return 0;
    pthread_mutex_lock(&reap.mu);
    if (!reap.started) {
        pthread_t th;
        reap.started = pthread_create(&th, NULL, reap_main, NULL) == 0;
        if (reap.started)
            pthread_detach(th);
    }
    if (!reap.started || v + REAP_RING <= reap.reached) {
        pthread_mutex_unlock(&reap.mu);
        return 0;
    }
    if (v > reap.want) {
        reap.want = v;
        pthread_cond_broadcast(&reap.cv);
    }
    while (reap.reached < v)
        pthread_cond_wait(&reap.cv, &reap.mu);
    int64_t t = reap.at[v % REAP_RING];
    pthread_mutex_unlock(&reap.mu);
    return t;
}

static int pace_mode(void)
{
    if (!pace.mode) {
        const char *m = getenv("RELIFT_NVN_PACE");
        pace.mode = nvn_unpaced() ? 3 : m && !strcmp(m, "present") ? 2 : 1;
    }
    return pace.mode;
}

/** @brief When present k is shown: after its call's vsync, its GPU work and the present before it (waits for the GPU). */
static int64_t pace_shown(uint64_t k)
{
    uint32_t i = k % PACE_RING;
    if (pace.shown[i])
        return pace.shown[i];
    int64_t earliest = pace.call_at[i], done = reaped_at(pace.value[i]);
    /* GPU completion still gates reuse, but its host timestamp is not a guest clock deadline. */
    if (!hos_fixed() && done > earliest)
        earliest = nvn_vsync_after(done);
    if (k && k + PACE_RING > pace.n) {
        int64_t prev = pace_shown(k - 1);
        int64_t after = vi_vsync_interval(prev, pace.interval[i]);
        if (after > earliest)
            earliest = after;
    }
    pace.shown[i] = earliest;
    return pace.shown[i];
}

static void pace_present(uint32_t interval, uint64_t source)
{
    int mode = pace_mode();
    if (mode == 3 || interval == 0)
        return;
    int64_t now = hos_fixed() ? (int64_t)hos_clock_ns() : now_ns();
    int64_t at = nvn_vsync_after(now);
    if (pace.last) {
        int64_t earliest = vi_vsync_interval(pace.last, interval);
        if (at < earliest)
            at = earliest;
    }
    pace.last = at;
    if (mode == 2) {
        nvn_vsync_wait(at);
        return;
    }
    uint32_t i = pace.n % PACE_RING;
    pace.source[i] = source;
    pace.call_at[i] = at;
    pace.shown[i] = 0;
    pace.interval[i] = interval;
    pace.value[i] = g.timeline_ok ? g.timeline_value : 0;
    pace.n++;
    /* The reaper is asked for the present's value now. Otherwise it only starts toward a
     * value when an acquire asks for it, a frame or more after the GPU reached it, and stamps it with the time it
     * caught up: the texture then looks freed just now and the acquire sleeps to the next vsync for nothing. */
    if (pace_reap_early())
        reap_ask(pace.value[i]);
}

/** @brief RELIFT_NVN_ACQUIRE_LAZY=1: the window acquire does not block the game's thread; the wait is taken at the first submit or present after it. */
static bool pace_lazy_acquire(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_ACQUIRE_LAZY");
        on = e && *e == '1';
    }
    return on != 0;
}

/** @brief RELIFT_NVN_PACE_WAIT=present: a window acquire's wait is taken at the next present instead of the next submit, so the frame's command sets replay while the earlier present waits for its vsync (the picture is copied at the present, so replay does not need the image free). */
static bool pace_wait_at_present(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_PACE_WAIT");
        on = e && !strcmp(e, "present");
    }
    return on != 0;
}

static _Atomic uint64_t g_pace_ns;

bool nvn_pace_copy(uint32_t textures, uint64_t texture)
{
    static int on = -1;
    static int8_t is_ab = -1;
    if (!texture || pace_mode() != 1 || !pace.n || !pace.source[(pace.n - 1) % PACE_RING] ||
        !nvn_flag_on("RELIFT_NVN_ACQUIRE_COPY", &on, &is_ab))
        return false;
    /* The presenter displays a private image. Only a copy reading this texture can still own it; the
     * following present, rather than a submit using the released texture, owes the VI wait. */
    uint64_t keep = textures > 2 ? textures - 2 : 0;
    for (uint64_t k = pace.n; k && pace.n - k < PACE_RING; --k) {
        uint32_t i = (k - 1) % PACE_RING;
        if (pace.source[i] != texture)
            continue;
        if (pace.value[i] && !reaped_at(pace.value[i]))
            return false;
        break;
    }
    if (keep < pace.n) {
        pace.deferred = pace.display_only = true;
        pace.deferred_k = pace.n - 1 - keep;
    }
    return true;
}

void nvn_pace_acquire(uint32_t textures)
{
    if (pace_mode() != 1 || !pace.n)
        return;
    /* One texture is on screen and the game may keep textures - 2 presents queued: the next texture is free once the
     * present keep presents back from the newest is shown. */
    uint64_t keep = textures > 2 ? textures - 2 : 0;
    if (keep >= pace.n)
        return;
    if (pace_lazy_acquire() || pace_wait_at_present()) {
        /* The console's acquire hands the game a texture and a sync it waits on with the queue (the game does exactly
         * that, QueueWaitSync right after), so the game goes on recording its frame; the wait for the texture is taken
         * where the frame's work first reaches the replay (nvn_pace_settle). */
        pace.deferred = true;
        pace.deferred_k = pace.n - 1 - keep;
        return;
    }
    int64_t t0 = now_ns();
    nvn_core_leave();
    int64_t at = pace_shown(pace.n - 1 - keep);
    nvn_vsync_wait(at);
    nvn_core_return();
    atomic_fetch_add_explicit(&g_pace_ns, (uint64_t)(now_ns() - t0), memory_order_relaxed);
    nvn_vk_tline_span('V', t0, now_ns(), "acquire");
    nvn_gpuprof_span(SPAN_PACE, t0, now_ns());
}

void nvn_pace_settle(void)
{
    if (!pace.deferred || pace.display_only || pace_wait_at_present())
        return;
    nvn_pace_settle_now();
}

void nvn_pace_settle_now(void)
{
    if (!pace.deferred)
        return;
    pace.deferred = pace.display_only = false;
    int64_t t0 = now_ns();
    nvn_core_leave();
    int64_t at = pace_shown(pace.deferred_k);
    nvn_vsync_wait(at);
    nvn_core_return();
    atomic_fetch_add_explicit(&g_pace_ns, (uint64_t)(now_ns() - t0), memory_order_relaxed);
    nvn_vk_tline_span('V', t0, now_ns(), "deferred");
    nvn_gpuprof_span(SPAN_PACE, t0, now_ns());
}

static int pace_check(rl_ctx *c, uint64_t sync, bool copied)
{
    pthread_once(&g.once, bring_up);
    int saved = pace.mode;
    memset(&pace, 0, sizeof pace);
    pace.mode = 1;
    int rc = 0;
    /* The present's GPU work is held by a host-set event (held_batch), so it is unfinished until the check lets it go:
     * every step is decided by that event, never by a timing margin. Without a timeline the GPU part is skipped. */
    bool gpu = g.ok && g.timeline_ok;
    held_run h = { 0 };
    VkFence f = NULL;
    if (gpu) {
        nvn_lock();
        replay r = { 0 };
        f = held_batch(&r, 0, &h);
        nvn_unlock();
        if (!f)
            rc = 6;
    }
    pace_present(1, copied ? 0x1000 : 0);
    if (!rc && gpu && held_out())
        rc = 1; /* a present returns without waiting for its GPU work */
    nvn_pace_acquire(3);
    if (!rc && gpu && held_out())
        rc = 2; /* three textures: one present may stay queued, so the next texture is handed out at once */
    if (gpu && copied) {
        /* The first texture is still being copied. The second is free even with two active textures. */
        held_release_in(1000);
        nvn_window_acquire_sync(2, sync, 0x2000);
        nvn_async_drain();
        if (!rc && (held_out() || !nvn_sync_is_signaled(sync) || nvn_sync_has_queued(sync) || pace.shown[0]))
            rc = 11;
    }
    /* Reacquiring the first texture must still wait for its copy. */
    if (gpu) {
        /* The caller receives the index before release, but a poll must not see the old signal. */
        nvn_sync_signal_at(sync, 0);
        held_release_in(5000); /* guard against a blocking acquire; held_out below must still be false */
        nvn_window_acquire_sync(2, sync, copied ? 0x1000 : 0);
        c->x[0] = sync;
        c->x[1] = 0;
        nvnh_nvnSyncWait(c, NULL);
        if (!rc && (held_out() || c->x[0] != 2 || !nvn_sync_has_queued(sync)))
            rc = 7;
        c->x[0] = sync;
        c->x[1] = 1000000;
        nvnh_nvnSyncWait(c, NULL);
        if (!rc && (held_out() || c->x[0] != 2))
            rc = 9; /* a finite CPU wait must not drain the worker past its timeout */
        held_release_in(20);
        c->x[0] = sync;
        c->x[1] = UINT64_MAX;
        nvnh_nvnSyncWait(c, NULL);
        if (!rc && (c->x[0] > 1 || !held_out()))
            rc = 10; /* the blocking CPU wait observes the release */
        nvn_async_drain();
        if (!rc && (nvn_sync_has_queued(sync) || !nvn_sync_is_signaled(sync)))
            rc = 8;
    } else {
        nvn_pace_acquire(2);
    }
    if (gpu && copied) {
        /* No display deadline has run, including on the sync-backed path. The next present still owes it. */
        nvn_pace_settle();
        if (!rc && (pace.shown[0] || !pace.deferred))
            rc = 12;
        nvn_pace_settle_now();
    }
    int64_t back = now_ns();
    if (!rc && gpu && (!held_out() || VK(vkGetFenceStatus)(g.dev, f) != VK_SUCCESS))
        rc = 4; /* the acquire returned before the batch ended */
    else if (!rc && (back < pace.shown[0] || (gpu && pace.shown[0] < reaped_at(pace.value[0]))))
        rc = 5; /* nor before the vsync after it */
    if (gpu) {
        held_end(&h);
        nvn_lock();
        nvn_vk_settle();
        held_free();
        nvn_unlock();
    }
    memset(&pace, 0, sizeof pace);
    pace.mode = saved;
    return rc;
}

int nvn_pace_check(rl_ctx *c, uint64_t sync) { return pace_check(c, sync, false); }

int nvn_pace_copy_check(rl_ctx *c, uint64_t sync) { return pace_check(c, sync, true); }

void nvn_pace_test_frames(uint32_t frames, uint32_t interval, bool wait_at_present)
{
    int saved = pace.mode;
    memset(&pace, 0, sizeof pace);
    pace.mode = wait_at_present ? 2 : 1;
    for (uint32_t i = 0; i < frames; i++) {
        pace_present(interval, 0);
        if (!wait_at_present) {
            nvn_pace_acquire(2);
            nvn_pace_settle_now();
        }
    }
    memset(&pace, 0, sizeof pace);
    pace.mode = saved;
}

int64_t nvn_pace_reap_check(int early)
{
    pthread_once(&g.once, bring_up);
    if (!g.ok || !g.timeline_ok)
        return INT64_MIN;
    int saved = pace.mode, saved_on = reap_early_on;
    memset(&pace, 0, sizeof pace);
    pace.mode = 1;
    reap_early_on = early;
    held_run h = { 0 };
    nvn_lock();
    replay r = { 0 };
    VkFence f = held_batch(&r, 0, &h);
    nvn_unlock();
    int64_t out = INT64_MIN;
    if (f) {
        pace_present(1, 0);
        held_end(&h);
        rl_vkdev_result(VK(vkWaitForFences)(g.dev, 1, &f, VK_TRUE, UINT64_MAX));
        /* An acquire comes a while after the GPU finished the present (a frame later in a slow game). */
        struct timespec d = { 0, 30000000l };
        nanosleep(&d, NULL);
        int64_t ask = now_ns();
        out = reaped_at(pace.value[0]) - ask;
        nvn_lock();
        nvn_vk_settle();
        held_free();
        nvn_unlock();
    }
    memset(&pace, 0, sizeof pace);
    pace.mode = saved;
    reap_early_on = saved_on;
    return out;
}

static int64_t g_last_present_ns;

/**
 * @brief Writes the frame trace's per-present cost lines (stats.trace): T with the presenting thread's wall time since
 * its last present returned, its CPU time and the NVN replay time; X with the upload, write-back and pipeline creation times;
 * Y with the counts (uploads, write-backs, alias copies on the GPU, pipelines made in 16 bits each) and uploaded bytes.
 */
static void trace_present_costs(void)
{
    static int64_t last_wall, last_cpu;
    static uint64_t last_run, last_pm, last_pn, last_pl;
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    int64_t cpu = (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec, wall = now_ns();
    uint64_t pm, pn, pl, pln;
    nvn_pipe_stats(&pm, &pn, &pl, &pln);
    uint64_t run = tm.run_ns >= last_run ? tm.run_ns - last_run : tm.run_ns;
    if (last_wall) {
        nvn_trace('T', (uint64_t)(wall - g_last_present_ns), (uint64_t)(cpu - last_cpu), run);
        nvn_trace('X', ppc.upload_ns, ppc.wb_ns, pn - last_pn);
        nvn_trace('Y',
                  (uint64_t)(ppc.uploads & 0xffff) | (uint64_t)(ppc.wbs & 0xffff) << 16 |
                      (uint64_t)(ppc.gpu_alias & 0xffff) << 32 | (uint64_t)((pm - last_pm) & 0xffff) << 48,
                  ppc.upload_bytes, pl - last_pl);
    }
    memset(&ppc, 0, sizeof ppc);
    last_wall = wall;
    last_cpu = cpu;
    last_run = tm.run_ns;
    last_pm = pm;
    last_pn = pn;
    last_pl = pl;
}

/**
 * @brief The window frames go to, opened with the first one; NULL in a headless run. The warm-up thread opens it early
 * for the compile screen while the game's first present asks for it too: the open is under a lock, or both open one and
 * the compile screen draws into the window the game never shows.
 */
static rl_window *present_window(uint32_t w, uint32_t h)
{
    static pthread_mutex_t open_lock = PTHREAD_MUTEX_INITIALIZER;
    static rl_window *win;
    const rl_window_backend *b = rl_window_backend_current();
    pthread_mutex_lock(&open_lock);
    if (!win && b && b->open) {
        win = b->open("relift", w, h);
        if (win) {
            rl_present_set_shown_hook(vi_host_flip);
#ifdef __ANDROID__
            rl_present_set_panel_hook(vi_host_panel);
#endif
        }
    }
    rl_window *got = win;
    pthread_mutex_unlock(&open_lock);
    return got;
}

/** @brief The size an early window opens at: the game's own picture size is not known before its first present. */
#define EARLY_WINDOW_W 1280u
#define EARLY_WINDOW_H 720u

bool nvn_vk_window_early(void)
{
    uint32_t w = EARLY_WINDOW_W, h = EARLY_WINDOW_H;
    const char *size = getenv("RELIFT_EARLY_WINDOW_SIZE");
    unsigned sw, sh;
    if (size && sscanf(size, "%ux%u", &sw, &sh) == 2 && sw >= 160 && sh >= 160 && sw <= 8192 && sh <= 8192) {
        w = sw;
        h = sh;
    }
    rl_window *win = present_window(w, h);
    return win && rl_window_presenter(win) != NULL;
}

/** @brief Logs the guest's present rate every few seconds (info), so a run's speed shows without a profiler. */
uint32_t nvn_vk_count_on;

bool nvn_dyn_changed(nvn_dyn state, const void *val, size_t n)
{
    if (RC()->dyn.valid[state] && !memcmp(RC()->dyn.v[state], val, n))
        return false;
    memcpy(RC()->dyn.v[state], val, n);
    RC()->dyn.valid[state] = true;
    return true;
}

void nvn_dyn_reset(void)
{
    memset(RC()->dyn.valid, 0, sizeof RC()->dyn.valid);
    memset(&RC()->held, 0, sizeof RC()->held);
}

VkPipeline nvn_cmd_held_pipeline(VkPipelineBindPoint at) { return at <= VK_PIPELINE_BIND_POINT_COMPUTE ? RC()->held.pipe[at] : NULL; }

void nvn_cmd_forget_pipeline(VkPipelineBindPoint at)
{
    if (at <= VK_PIPELINE_BIND_POINT_COMPUTE)
        RC()->held.pipe[at] = NULL;
}

void nvn_cmd_bind_pipeline(VkPipelineBindPoint at, VkPipeline p)
{
    if (at <= VK_PIPELINE_BIND_POINT_COMPUTE && RC()->held.pipe[at] == p)
        return;
    if (at <= VK_PIPELINE_BIND_POINT_COMPUTE)
        RC()->held.pipe[at] = p;
    VK(vkCmdBindPipeline)(g.cb, at, p);
}

void nvn_cmd_bind_sets(VkPipelineBindPoint at, VkPipelineLayout layout, uint32_t first, uint32_t n, const VkDescriptorSet *sets)
{
    if (at > VK_PIPELINE_BIND_POINT_COMPUTE || first + n > 8) {
        VK(vkCmdBindDescriptorSets)(g.cb, at, layout, first, n, sets, 0, NULL);
        return;
    }
    uint32_t lo = n, hi = 0;
    for (uint32_t i = 0; i < n; i++)
        if (RC()->held.sets[at][first + i].layout != layout || RC()->held.sets[at][first + i].set != sets[i]) {
            lo = lo < i ? lo : i;
            hi = i + 1;
        }
    if (lo >= hi)
        return;
    /** An incompatible bind can disturb cached descriptor sets outside the bound range. */
    for (uint32_t k = 0; k < 8; k++)
        if ((k < first || k >= first + n) && RC()->held.sets[at][k].layout != layout)
            memset(&RC()->held.sets[at][k], 0, sizeof RC()->held.sets[at][k]);
    for (uint32_t i = lo; i < hi; i++) {
        RC()->held.sets[at][first + i].layout = layout;
        RC()->held.sets[at][first + i].set = sets[i];
    }
    if (RC()->held.push.layout != layout)
        memset(&RC()->held.push, 0, sizeof RC()->held.push);
    VK(vkCmdBindDescriptorSets)(g.cb, at, layout, first + lo, hi - lo, sets + lo, 0, NULL);
}

void nvn_cmd_push(VkPipelineLayout layout, VkShaderStageFlags flags, uint32_t nbytes, const void *bytes)
{
    if (nbytes <= sizeof RC()->held.push.data) {
        if (RC()->held.push.layout == layout && RC()->held.push.stages == flags && RC()->held.push.nbytes == nbytes &&
            !memcmp(RC()->held.push.data, bytes, nbytes))
            return;
        RC()->held.push.layout = layout;
        RC()->held.push.stages = flags;
        RC()->held.push.nbytes = nbytes;
        memcpy(RC()->held.push.data, bytes, nbytes);
    }
    VK(vkCmdPushConstants)(g.cb, layout, flags, 0, nbytes, bytes);
}

void nvn_cmd_bind_vertex(uint32_t binding, VkBuffer buf, VkDeviceSize off)
{
    if (binding < NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS) {
        if (RC()->held.vertex[binding].buf == buf && RC()->held.vertex[binding].off == off)
            return;
        RC()->held.vertex[binding].buf = buf;
        RC()->held.vertex[binding].off = off;
    }
    VK(vkCmdBindVertexBuffers)(g.cb, binding, 1, &buf, &off);
}

void nvn_cmd_bind_index(VkBuffer buf, VkDeviceSize off, VkIndexType type)
{
    if (RC()->held.index.buf == buf && RC()->held.index.off == off && RC()->held.index.type == type)
        return;
    RC()->held.index.buf = buf;
    RC()->held.index.off = off;
    RC()->held.index.type = type;
    VK(vkCmdBindIndexBuffer)(g.cb, buf, off, type);
}
uint64_t nvn_vk_calls[VKG_COUNT], nvn_vk_count_cmds, nvn_vk_count_draws;

/** @brief Logs the host Vulkan calls, NVN commands and draws made per present since the last line, most called first. */
static void log_call_counts(double frames)
{
    static uint64_t last[VKG_COUNT], last_cmds, last_draws;
    uint64_t d[VKG_COUNT], sum = 0;
    for (unsigned i = 0; i < VKG_COUNT; i++) {
        uint64_t n = __atomic_load_n(&nvn_vk_calls[i], __ATOMIC_RELAXED);
        d[i] = n - last[i];
        last[i] = n;
        sum += d[i];
    }
    uint64_t cmds = nvn_vk_count_cmds - last_cmds, draws = nvn_vk_count_draws - last_draws;
    last_cmds = nvn_vk_count_cmds;
    last_draws = nvn_vk_count_draws;
    {
        static uint64_t last_g[64];
        char gl[400];
        int gn = 0;
        uint64_t total = 0;
        const char *gname;
        for (uint32_t i = 0; i < 64 && (gname = __atomic_load_n(&gc.name[i], __ATOMIC_ACQUIRE)); i++) {
            uint64_t v = atomic_load_explicit(&gc.n[i], memory_order_relaxed);
            total += v - last_g[i];
            if (v - last_g[i] && gn < (int)sizeof gl - 60)
                gn += snprintf(gl + gn, sizeof gl - (size_t)gn, " %s %.1f", gname + 4, (double)(v - last_g[i]) / frames);
            last_g[i] = v;
        }
        gl[gn] = 0;
        if (total)
            rl_log(RL_LOG_INFO, "nvn", "per present: %.1f guest getter calls in replay:%s", (double)total / frames, gl);
    }
    rl_log(RL_LOG_INFO, "nvn", "per present: %.1f NVN commands replayed, %.1f draws, %.1f host Vulkan calls (%.2f per draw)",
           (double)cmds / frames, (double)draws / frames, (double)sum / frames, draws ? (double)sum / (double)draws : 0.0);
    static uint64_t last_reports[NVN_COUNTERS];
    uint64_t reports[NVN_COUNTERS];
    char line[160];
    int len = 0;
    nvn_counters_report_counts(reports);
    for (unsigned t = 0; t < NVN_COUNTERS && len < (int)sizeof line - 24; t++) {
        if (reports[t] != last_reports[t])
            len += snprintf(line + len, sizeof line - (size_t)len, " %u:%.1f", t, (double)(reports[t] - last_reports[t]) / frames);
        last_reports[t] = reports[t];
    }
    rl_log(RL_LOG_INFO, "nvn", "counter reports per present by type:%s", len ? line : " none");
    for (int shown = 0; shown < 16; shown++) {
        unsigned best = 0;
        for (unsigned i = 1; i < VKG_COUNT; i++)
            if (d[i] > d[best])
                best = i;
        if (!d[best])
            break;
        rl_log(RL_LOG_INFO, "nvn", "host Vulkan calls %8.1f per present  %5.2f per draw  %s", (double)d[best] / frames,
               draws ? (double)d[best] / (double)draws : 0.0, vkg_cmds[best].name);
        d[best] = 0;
    }
}

/** @brief Set by nvn_vk_report_now: the next present_rate reports at once, whatever the time since the last. */
static bool rate_forced;

void nvn_vk_frame_end_reports(double frames, double replay_ms)
{
    if (kind_on())
        kind_report(frames, replay_ms);
    else
        nvn_draw_phase_report(frames);
    nvn_vk_store_run_report(frames);
    {
        /* RELIFT_NVN_SCHED_DIRECT and DEFER_FAST: what each path took this window */
        static uint64_t last[4];
        uint64_t now[4];
        now[0] = sched_direct_pumps;
        nvn_draw_defer_counts(&now[1], &now[2], &now[3]);
        if (frames > 0)
            rl_log(RL_LOG_INFO, "nvn",
                   "decode paths per present: direct pumps %.1f; deferred binds at the cursor %.1f, searched %.1f, "
                   "slots stored directly %.1f",
                   (double)(now[0] - last[0]) / frames, (double)(now[1] - last[1]) / frames,
                   (double)(now[2] - last[2]) / frames, (double)(now[3] - last[3]) / frames);
        memcpy(last, now, sizeof last);
    }
}

bool nvn_vk_report_due(uint64_t elapsed, bool forced, int64_t stats_every, bool profiling)
{
    return forced || (elapsed >= PRESENT_RATE_NS && (stats_every > 0 || profiling));
}

static void present_rate(uint64_t total)
{
    static uint64_t last_ns, last_total;
    uint64_t now = (uint64_t)now_ns();
    if (!last_ns) {
        last_ns = now;
        return;
    }
    if (now - last_ns < PRESENT_RATE_NS && !rate_forced)
        return;
    if (!nvn_vk_report_due(now - last_ns, rate_forced, rl_setting_int("stats.every"), nvn_gpuprof_on())) {
        last_ns = now;
        return;
    }
    rate_forced = false;
    static struct timespec cpu_prev;
    struct timespec cpu;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
    double cpu_ms = (double)(cpu.tv_sec - cpu_prev.tv_sec) * 1e3 + (double)(cpu.tv_nsec - cpu_prev.tv_nsec) / 1e6;
    cpu_prev = cpu;
    double frames = (double)(total - last_total);
    {
        static nvn_s1_counts last;
        nvn_s1_counts s1n;
        s1_snap(&s1n);
        double draws = (double)(s1n.draws - last.draws);
        if (draws > 0)
            rl_log(RL_LOG_INFO, "nvn",
                   "state per draw: %.2f getter calls, %.2f fixed-state builds, %.2f getter decodes (%.1f draws per "
                   "present); shadow-state check mismatches: %llu answers, %llu keys (run totals)",
                   (double)(s1n.getters - last.getters) / draws, (double)(s1n.fixed - last.fixed) / draws,
                   (double)(s1n.decodes - last.decodes) / draws, draws / frames, (unsigned long long)s1n.mismatches,
                   (unsigned long long)s1n.key_mismatches);
        uint64_t clamped = s1n.dilation_clamped - last.dilation_clamped;
        if (clamped && frames > 0)
            rl_log(RL_LOG_INFO, "nvn", "clamped conservative dilation: %.2f draws per present (%llu draws)",
                   (double)clamped / frames, (unsigned long long)clamped);
        uint64_t fallback = s1n.conservative_fallback - last.conservative_fallback;
        if (fallback && frames > 0)
            rl_log(RL_LOG_INFO, "nvn", "host conservative triangle fallback: %.2f draws per present (%llu draws)",
                   (double)fallback / frames, (unsigned long long)fallback);
        last = s1n;
    }
    if (!nvn_vk_count_on && nvn_gpuprof_active())
        nvn_vk_count_on = 1;
    else if (nvn_vk_count_on)
        log_call_counts(frames);
    static uint64_t pm0, pn0, pl0, pln0;
    uint64_t pm, pn, pl, pln;
    nvn_pipe_stats(&pm, &pn, &pl, &pln);
    {
        uint64_t ev[3];
        nvn_sched_event_counts(ev);
        rl_log(RL_LOG_INFO, "nvn", "event commands per present: %.1f waits, %.1f signals that set, %.1f signals that add",
               (double)ev[0] / frames, (double)ev[1] / frames, (double)ev[2] / frames);
        event_wait_report(frames);
        land_report(frames);
        nvn_draw_indirect_report(frames);
        nvn_xfb_report(frames);
    }
    rl_log(RL_LOG_INFO, "nvn",
           "per present: wall %.2f ms, thread cpu %.2f ms, replay %.2f ms in %.1f submits (%.1f batches), submit call %.2f ms "
           "(host imports live %llu, %.1f MiB), wait for the device %.2f ms, device busy %.2f ms, %.2f pipelines made taking %.2f ms (%.2f of them late, %.2f ms)",
           (double)(now - last_ns) / 1e6 / frames, cpu_ms / frames, (double)tm.run_ns / 1e6 / frames,
           (double)tm.runs / frames, (double)tm.flushes / frames, (double)tm.submit_ns / 1e6 / frames,
           (unsigned long long)__atomic_load_n(&g_imports_live, __ATOMIC_ACQUIRE),
           (double)__atomic_load_n(&g_imports_live_bytes, __ATOMIC_ACQUIRE) / 1048576.0,
           (double)tm.wait_ns / 1e6 / frames, (double)tm.gpu_ns / 1e6 / frames, (double)(pm - pm0) / frames, (double)(pn - pn0) / 1e6 / frames,
           (double)(pl - pl0) / frames, (double)(pln - pln0) / 1e6 / frames);
    if (nvn_draws_unobservable)
        rl_log(RL_LOG_INFO, "nvn", "draws skipped as unobservable (no target, no viewport, nothing reads them): %llu in all",
               (unsigned long long)nvn_draws_unobservable);
    double rcmds = (double)tm.cmds / frames;
    rl_log(RL_LOG_INFO, "nvn",
           "per present: replay %.2f ms (%.2f ms of it waiting for the device), %.0f commands, %.2f ms per 1000 commands "
           "without the waits",
           (double)tm.replay_ns / 1e6 / frames, (double)tm.replay_wait_ns / 1e6 / frames, rcmds,
           nvn_vk_replay_per_1000(tm.replay_ns, tm.replay_wait_ns, tm.cmds));
    rl_log(RL_LOG_INFO, "nvn", "per present: replay thread cpu %.2f ms, %.1f minor and %.1f major page faults in replay",
           (double)tm.run_cpu_ns / 1e6 / frames, (double)tm.run_minflt / frames, (double)tm.run_majflt / frames);
    rl_log(RL_LOG_INFO, "nvn",
           "per present: batches that may write guest memory anywhere: %.1f by a storing program, %.1f by too many "
           "ranges, %.1f by a device that cannot update unused descriptors; %.1f with storing programs kept to the "
           "mirrors by their page marks; CPU reads: %.1f waited for a marking batch's page bitmap, %.1f skipped a "
           "mirror readback by its pages",
           (double)tm.all_store / frames, (double)tm.all_ranges / frames, (double)tm.all_device / frames,
           (double)tm.marked_store / frames, (double)tm.mark_waited / frames, (double)tm.mark_skipped / frames);
    nvn_draw_texrep_report(frames);
    nvn_texset_bind_set_report(frames);
    pm0 = pm;
    pn0 = pn;
    pl0 = pl;
    pln0 = pln;
    nvn_vk_frame_end_reports(frames, (double)tm.run_ns / 1e6 / frames);
    ab_report();
    memset(&tm, 0, sizeof tm);
    nvn_gpuprof_report(frames);
    nvn_vkcalls_report(frames);
    uint64_t faults, starts;
    nvn_watch_stats(&faults, &starts);
    {
        static uint32_t last_pieces;
        uint32_t pieces, spans, dropped;
        nvn_pools_counts(&pieces, &spans, &dropped);
        if (pieces != last_pieces || dropped) {
            last_pieces = pieces;
            if (dropped)
                rl_log(RL_LOG_WARN, "nvn", "pool table: %u pieces of %u pools, %u left out", pieces, spans, dropped);
            else
                rl_log(RL_LOG_INFO, "nvn", "pool table: %u pieces of %u pools", pieces, spans);
        }
        static uint64_t last_words, last_writes;
        uint64_t words, writes;
        nvn_pools_page_stats(&words, &writes);
        if (writes != last_writes)
            rl_log(RL_LOG_INFO, "nvn", "pool page table: %.1f writes, %.0f words written per present",
                   (double)(writes - last_writes) / frames, (double)(words - last_words) / frames);
        last_words = words;
        last_writes = writes;
    }
    uint64_t exact, exact_armed;
    nvn_watch_exact_pages(&exact, &exact_armed);
    rl_log(RL_LOG_INFO, "nvn",
           "%llu presents, %.1f per second over the last %.1f s; texture watches %llu started, %llu written; "
           "exact pages %llu (%llu armed); host input %llu events",
           (unsigned long long)total, (double)(total - last_total) * 1e9 / (double)(now - last_ns),
           (double)(now - last_ns) / 1e9, (unsigned long long)starts, (unsigned long long)faults,
           (unsigned long long)exact, (unsigned long long)exact_armed,
           (unsigned long long)rl_input_host_events(RL_INPUT_HOST_KINDS));
    {
        static uint64_t vc0[8], pg1;
        uint64_t pgn = nvn_pool_generation();
        double f = frames > 0 ? frames : 1;
#define D(i) (double)(nvn_valid_causes[i] >= vc0[i] ? nvn_valid_causes[i] - vc0[i] : nvn_valid_causes[i])
        rl_log(RL_LOG_INFO, "nvn",
               "per present: alias_epoch bumps %.2f (retire_images %.2f for %.1f images, retire_superseded "
               "%.2f for %.1f images); alias lists made %.1f (first %.1f, after a bump %.1f), images walked %.0f, aliases "
               "found %.1f; new images appended to lists %.1f; syncs %.1f (deferred %.1f), aliases scanned %.1f, written "
               "after since %.1f, syncs finding a source %.1f, steps %.1f: copies %.1f, guest moves %.1f, skipped other "
               "format %.1f, dead %.1f; registered sync calls %.1f (%.1f past the stamp check); images %u; valid gen "
               "causes tex reg %.1f, sampler reg %.1f, made %.1f, freed %.1f, host image freed %.1f; pool generation %.1f",
               adbg.bump_retire / f + adbg.bump_super / f, adbg.bump_retire / f, adbg.img_retire / f, adbg.bump_super / f,
               adbg.img_super / f, adbg.lists / f, adbg.lists_new / f, adbg.lists_epoch / f, adbg.list_walked / f,
               adbg.list_found / f, adbg.new_added / f, adbg.syncs / f, adbg.syncs_deferred / f,
               adbg.sync_aliases_sum / f, adbg.written_newer / f, adbg.sync_found / f, adbg.steps / f, adbg.copies / f,
               adbg.guest_moves / f, adbg.skip_fmt / f, adbg.skip_dead / f, adbg.sa_calls / f, adbg.sa_listed / f,
               g.nimages, D(0) / f, D(1) / f, D(2) / f, D(3) / f, D(4) / f, (double)(pgn - pg1) / f);
#undef D
        pg1 = pgn;
        memcpy(vc0, nvn_valid_causes, sizeof vc0);
        memset(&adbg, 0, sizeof adbg);
    }
    tx_report(frames);
#if defined(__GLIBC__)
    {
        struct mallinfo2 mi = mallinfo2();
        uint32_t libs, gfx, comp;
        nvn_pipe_held(&libs, &gfx, &comp);
        uint64_t rb_flushed, rb_free;
        nvn_texset_rebinds(&rb_flushed, &rb_free);
        rl_log(RL_LOG_INFO, "nvn", "texture slot rewrites: %llu waited for the device, %llu did not (no unfinished work used the slot)",
               (unsigned long long)rb_flushed, (unsigned long long)rb_free);
        uint64_t ring_taken, ring_exh;
        uint32_t ring_high, ring_size;
        nvn_texset_ring_stats(&ring_taken, &ring_exh, &ring_high, &ring_size);
        rl_log(RL_LOG_INFO, "nvn",
               "texture slot ring: %llu bank rewrites so far, %llu times all %u slots were in use by unfinished batches, "
               "at most %u held at once since the last line",
               (unsigned long long)ring_taken, (unsigned long long)ring_exh, ring_size, ring_high);
        uint64_t why_t, why_v, why_i, distinct;
        nvn_texset_rewrite_report(&why_t, &why_v, &why_i, &distinct);
        rl_log(RL_LOG_INFO, "nvn", "texture slot rewrites by cause: %llu other texture, %llu other view, %llu other host image; %llu distinct slots since the last line",
               (unsigned long long)why_t, (unsigned long long)why_v, (unsigned long long)why_i, (unsigned long long)distinct);
        uint64_t sets_live, sets_bytes, sets_made, sets_reused;
        nvn_cmdset_stats(&sets_live, &sets_bytes, &sets_made, &sets_reused);
        rl_log(RL_LOG_INFO, "nvn", "command sets: %llu alive (%.1f MiB), %llu made, %llu ended as a later recording wrote over their bytes",
               (unsigned long long)sets_live, (double)sets_bytes / 1048576.0, (unsigned long long)sets_made,
               (unsigned long long)sets_reused);
        {
            char where[900];
            nvn_cmdset_where(where, sizeof where);
            if (*where)
                rl_log(RL_LOG_INFO, "nvn", "command sets held by: %s", where);
        }
        rl_log(RL_LOG_INFO, "nvn",
               "host heap: %.1f MiB in arenas, %.1f MiB in use, %.1f MiB free but kept, %.1f MiB mapped; pipelines held: "
               "%u libraries, %u graphics, %u compute",
               (double)mi.arena / 1048576.0, (double)mi.uordblks / 1048576.0, (double)mi.fordblks / 1048576.0,
               (double)mi.hblkhd / 1048576.0, libs, gfx, comp);
    }
#endif
    uint64_t up, down, syncs, read, marked;
    static uint64_t up0, down0, syncs0, read0, marked0;
    nvn_mirror_stats(&up, &down, &syncs, &read, &marked);
    static uint64_t takes0, harvest0[2];
    uint64_t takes = nvn_mirror_takes(), harvest[2];
    nvn_track_mark_stats(harvest);
    char watch_report[512];
    nvn_watch_report(watch_report, sizeof watch_report, frames);
    rl_log(RL_LOG_INFO, "nvn", "%s", watch_report);
    if (up || down || read)
        rl_log(RL_LOG_INFO, "nvn",
               "per present: mirror uploads %.1f KiB in %.2f syncs, read back %.1f KiB (%.1f pages marked), changed %.1f KiB; "
               "%.1f takes by write marks, %.1f pages found written",
               (double)(up - up0) / 1024 / frames, (double)(syncs - syncs0) / frames, (double)(read - read0) / 1024 / frames,
               (double)(marked - marked0) / frames, (double)(down - down0) / 1024 / frames,
               (double)(takes - takes0) / frames, (double)(harvest[1] - harvest0[1]) / frames);
    takes0 = takes;
    if (up || down || read) {
        char sites[900];
        nvn_mirror_wrote_sites(sites, sizeof sites, frames);
        if (*sites)
            rl_log(RL_LOG_INFO, "nvn", "per present: mirror pages the layer's own writes dirtied, by code: %s", sites);
        static uint64_t dc0[6];
        uint64_t dc[6];
        for (int i = 0; i < 6; i++)
            dc[i] = nvn_track_dirty_cause(i);
        rl_log(RL_LOG_INFO, "nvn",
               "per present: mirror pages made dirty by mark take %.1f, fault %.1f, watch release %.1f, stack %.1f, "
               "layer write %.1f, replay write %.1f",
               (double)(dc[0] - dc0[0]) / frames, (double)(dc[1] - dc0[1]) / frames, (double)(dc[2] - dc0[2]) / frames,
               (double)(dc[3] - dc0[3]) / frames, (double)(dc[4] - dc0[4]) / frames, (double)(dc[5] - dc0[5]) / frames);
        memcpy(dc0, dc, sizeof dc0);
    }
    harvest0[0] = harvest[0];
    harvest0[1] = harvest[1];
    {
        /* the same bytes by cause: what the readback copies and why, what the uploads carry and what dirtied it */
        nvn_mirror_why w;
        static nvn_mirror_why w0;
        nvn_mirror_why_take(&w);
        if (up || down || read) {
            double k = 1024.0 * frames;
            char rb[400];
            int at = 0;
            static const char *const name[NVN_MW_CAUSES] = { "slot",    "storage", "base",   "copy",
                                                             "texture", "fill",    "uniform", "xfb",
                                                             "marked",  "all",     "other" };
            for (int i = 0; i < NVN_MW_CAUSES && at < (int)sizeof rb; i++)
                at += snprintf(rb + at, sizeof rb - at, "%s%s %.1f/%.1f", i ? ", " : "", name[i],
                               (double)(w.read[i] - w0.read[i]) / k, (double)(w.noted[i] - w0.noted[i]) / k);
            rl_log(RL_LOG_INFO, "nvn",
                   "per present: mirror read back by cause (KiB read/noted): %s; storing bindings %.1f marked by the "
                   "program, %.1f fallback whole binding (%.1f KiB); uploads %.1f KiB of new mirrors, "
                   "%.1f KiB written pages; map changes made %.1f KiB dirty in %.1f ranges; %.1f faults landing "
                   "readbacks",
                   rb, (double)(w.bind_marked - w0.bind_marked) / frames,
                   (double)(w.bind_fallback - w0.bind_fallback) / frames,
                   (double)(w.fallback_bytes - w0.fallback_bytes) / k, (double)(w.up_fresh - w0.up_fresh) / k,
                   (double)(w.up_written - w0.up_written) / k,
                   (double)(w.map_dirtied - w0.map_dirtied) / k, (double)(w.map_mirrors - w0.map_mirrors) / frames,
                   (double)(w.land_faults - w0.land_faults) / frames);
        }
        w0 = w;
    }
    {
        uint64_t calls, batches, bytes;
        static uint64_t calls0, batches0, bytes0;
        nvn_mirror_all_stats(&calls, &batches, &bytes);
        if (calls != calls0)
            rl_log(RL_LOG_INFO, "nvn",
                   "per present: %.1f draws and dispatches stored through built addresses without page marks: %.1f "
                   "batches read every mirror back, %.1f KiB",
                   (double)(calls - calls0) / frames, (double)(batches - batches0) / frames,
                   (double)(bytes - bytes0) / 1024 / frames);
        calls0 = calls;
        batches0 = batches;
        bytes0 = bytes;
    }
    {
        uint64_t merged, both, kept, shadow;
        static uint64_t merged0, both0, kept0;
        nvn_mirror_merge_stats(&merged, &both, &kept, &shadow);
        if (merged != merged0 || kept != kept0)
            rl_log(RL_LOG_INFO, "nvn",
                   "per present: mirror readbacks met guest CPU writes: %.1f pieces merged by byte (%.1f bytes both "
                   "wrote, the guest's kept), %.1f pieces kept whole without a base (inexact: the device's bytes "
                   "dropped); shadow %.1f KiB",
                   (double)(merged - merged0) / frames, (double)(both - both0) / frames, (double)(kept - kept0) / frames,
                   (double)shadow / 1024);
        merged0 = merged;
        both0 = both;
        kept0 = kept;
    }
    nvn_mirror_check_report(frames);
    nvn_pool_use_report(frames);
    nvn_capture_stats_report(frames);
    nvn_capture_report(frames);
    nvn_drain_stats_report(frames);
    nvn_render_thread_report(frames);
    images_report();
    nvn_memsites_report();
    up0 = up;
    down0 = down;
    syncs0 = syncs;
    read0 = read;
    marked0 = marked;
    last_ns = now;
    last_total = total;
}

void nvn_vk_report_now(uint64_t total)
{
    rate_forced = true;
    present_rate(total);
    rate_forced = false;
}

/**
 * @brief RELIFT_NVN_STUTTER_LOG=<ms> (default off; 1 means 50): a present that came more than that many ms after the
 * one before logs where the time went since then: replay, device waits, device busy time, pipelines made late,
 * drains of the replay worker, NVN lock waits and the pacing wait. Called once per present.
 */
static void stutter_note(void)
{
    static double limit = -1;
    if (limit < 0) {
        const char *e = getenv("RELIFT_NVN_STUTTER_LOG");
        limit = e && *e && strcmp(e, "0") ? (atof(e) > 1 ? atof(e) : 50) : 0;
    }
    if (limit <= 0)
        return;
    static int64_t last;
    static uint64_t p_run, p_wait, p_gpu, p_late_n, p_late_ns, p_drain, p_lock, p_pace, npres;
    int64_t t = now_ns();
    uint64_t made, made_ns, late, late_ns;
    nvn_pipe_stats(&made, &made_ns, &late, &late_ns);
    uint64_t run = tm.run_ns, wait = tm.wait_ns, gpu = tm.gpu_ns, drain = nvn_async_drain_ns(),
             lock = atomic_load_explicit(&g_lock_ns, memory_order_relaxed),
             pacew = atomic_load_explicit(&g_pace_ns, memory_order_relaxed);
    npres++;
    if (last && (double)(t - last) / 1e6 > limit)
        rl_log(RL_LOG_INFO, "nvn", "stutter: present %llu from %lld to %lld ns after %.1f ms: replay %.1f, device wait %.1f, gpu busy %.1f, late pipelines %llu (%.1f ms), drain %.1f, lock %.1f, pace %.1f",
               (unsigned long long)npres, (long long)last, (long long)t, (double)(t - last) / 1e6, (double)(run - p_run) / 1e6, (double)(wait - p_wait) / 1e6,
               (double)(gpu - p_gpu) / 1e6, (unsigned long long)(late - p_late_n), (double)(late_ns - p_late_ns) / 1e6,
               (double)(drain - p_drain) / 1e6, (double)(lock - p_lock) / 1e6, (double)(pacew - p_pace) / 1e6);
    last = t;
    p_run = run, p_wait = wait, p_gpu = gpu, p_late_n = late, p_late_ns = late_ns, p_drain = drain, p_lock = lock, p_pace = pacew;
}

/** @brief A capture in flight: the copy of the presented image in its own staging buffer, written as a PNG by the capture thread once the device finished the copy. */
typedef struct cap_job {
    vkf_capture_job pending;
    uint64_t idle_epoch;
    staging st;
    uint64_t value;
} cap_job;

/* The pacing reaper advances even on error. It is not completion evidence. */
static bool cap_wait(void *arg, uint64_t timeout)
{
    cap_job *j = arg;
    VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                               .semaphoreCount = 1, .pSemaphores = &g.timeline, .pValues = &j->value };
    return !rl_vkdev_lost() && VK(vkWaitSemaphores)(g.dev, &wi, timeout) == VK_SUCCESS;
}

static bool cap_ready(void *arg)
{
    /* This runs after submit. A later all-queue idle permits retirement
     * (not pixel access) even when loss prevents further timeline polls. */
    cap_job *j = arg;
    j->idle_epoch = rl_vkdev_idle_epoch();
    return cap_wait(j, UINT64_MAX);
}

static bool cap_poll(void *arg)
{
    cap_job *j = arg;
    return j->idle_epoch != rl_vkdev_idle_epoch() || cap_wait(j, 0);
}

static void cap_done(void *arg)
{
    cap_job *j = arg;
    nvn_vk_staging_free(&j->st);
    free(j);
}

/**
 * @brief RELIFT_VK_CAPTURE without a stall: the presented image is copied into a staging buffer of its own in a batch
 * submitted at once (no flush, no wait), and the capture thread waits for that batch's timeline value (no lock),
 * reads the pixels and writes the PNG. Only for images the copy can take as they are (RGBA8) on a device with a
 * timeline; false (the caller captures the old way, waiting for the device) otherwise. Under the lock.
 */
static bool capture_async(replay *r, vimg *v, const uint32_t rect[4], uint32_t w, uint64_t frame)
{
    if (!g.timeline_ok || g.timeline_host || v->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        !(v->format == VK_FORMAT_R8G8B8A8_UNORM || v->format == VK_FORMAT_R8G8B8A8_SRGB))
        return false;
    cap_job *j = calloc(1, sizeof *j);
    if (!j)
        return false;
    uint64_t bytes = (uint64_t)v->d.width * v->d.height * 4;
    if (!nvn_vk_readback_new(&j->st, bytes) || !nvn_vk_begin(r)) {
        nvn_vk_staging_free(&j->st);
        free(j);
        return false;
    }
    VkBufferImageCopy bic = { .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1 },
                              .imageExtent = { v->d.width, v->d.height, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, j->st.buf, 1, &bic);
    nvn_vk_barrier(g.cb);
    if (!nvn_vk_submit(r) || !submit_handed_to(g.timeline_value)) {
        nvn_vk_staging_free(&j->st);
        free(j);
        return false;
    }
    j->value = g.timeline_value;
    vkf_capture_job job = { .frame = frame,
                            .guest_ns = (uint64_t)now_ns(),
                            .w = rect[2],
                            .h = rect[3],
                            .stride = (size_t)w * 4,
                            .px = j->st.map + ((size_t)rect[1] * w + rect[0]) * 4,
                            .ready = cap_ready,
                            .deferred = &j->pending,
                            .poll = cap_poll,
                            .shared = true,
                            .done = cap_done,
                            .arg = j };
    vkf_capture_queue(&job);
    return true;
}

/**
 * @brief RELIFT_NVN_PRESENT_LOG=1: per window present, the texture index presented, the index the last acquire gave,
 * and whether the texture's host image was written since that texture was last presented. A texture presented with
 * no write since its last present shows an older frame. Logs the first 64 odd presents and a count every 600.
 */
void nvn_vk_present_note(uint64_t n, uint32_t idx, int32_t acquired, uint64_t texture)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_PRESENT_LOG");
        on = e && *e && strcmp(e, "0") != 0;
    }
    if (!on)
        return;
    static uint64_t last_written[16], odd, stale, mismatch;
    /* the newest GPU write to any host image over the texture's storage, and how many images share it (read only) */
    uint64_t wr = 0;
    uint32_t over = 0;
    nvn_tex_desc d;
    nvn_lock();
    uint64_t storage = nvn_texture_desc(texture, &d) ? nvn_tex_storage(&d) : 0;
    for (uint32_t i = 0; storage && i < g.nimages; i++)
        if (g.images[i]->storage == storage) {
            over++;
            if (g.images[i]->written > wr)
                wr = g.images[i]->written;
        }
    nvn_unlock();
    bool was_stale = idx < 16 && last_written[idx] && wr == last_written[idx];
    bool off = acquired >= 0 && (uint32_t)acquired != idx;
    if (idx < 16)
        last_written[idx] = wr;
    stale += was_stale;
    mismatch += off;
    if ((was_stale || off) && odd++ < 64)
        rl_log(RL_LOG_WARN, "nvn", "present log: window present %llu shows texture %u (last acquired %d), written %llu over %u images%s%s",
               (unsigned long long)n, idx, acquired, (unsigned long long)wr, over, was_stale ? ", NOT written since its last present" : "",
               off ? ", not the texture last acquired" : "");
    if (n % 600 == 0)
        rl_log(RL_LOG_INFO, "nvn", "present log: %llu presents, %llu of a texture not written since its last present, %llu not the last acquired",
               (unsigned long long)n, (unsigned long long)stale, (unsigned long long)mismatch);
}

static int present_frame(rl_ctx *c, const uint8_t *mem, uint64_t texture, const int32_t crop[4], uint32_t interval)
{
    int64_t pres_t0 = now_ns();
    if (!up(c))
        return NVN_PENDING();
    nvn_pace_settle_now();
    stutter_note();
    nvn_present_lock();
    nvn_gfx none = { 0 };
    replay r = { .c = c, .mem = mem, .st = &none };
    vimg *v = image_of(&r, texture);
    uint32_t w = v ? v->d.width : 0, h = v ? v->d.height : 0;
    uint32_t format = v ? v->d.format : 0;
    uint64_t n = g.presents++;
    bound_tick();
    nvn_vk_arm_idle();
    /* Every SUPERSEDE_EVERY presents: host images whose storage a newer image took over, idle a while, go. */
    if (n % SUPERSEDE_EVERY == 0)
        (void)nvn_vk_retire_superseded(&r, SUPERSEDE_IDLE);
    /* Every DEMOTE_EVERY presents: decoded ASTC images no draw, copy or target used for DEMOTE_IDLE presents go back to
     * system memory (at most DEMOTE_BYTES a time), where the registered sync's handles still read the same texels. */
    if (n % DEMOTE_EVERY == DEMOTE_EVERY / 2)
        (void)nvn_vk_demote_idle(&r, DEMOTE_IDLE, DEMOTE_BYTES);
    if (tline_on()) {
        tline.cal = nvn_vk_calibrate(&tline.cal_gpu, &tline.cal_ns);
        tline_put("P %llu %lld %ld\n", (unsigned long long)n, (long long)pres_t0, tline_tid());
        pthread_mutex_lock(&tline.mu);
        if (tline.f)
            fflush(tline.f);
        pthread_mutex_unlock(&tline.mu);
    }
    nvn_trace_present(NULL);
    uint32_t rect[4] = { 0, 0, w, h };
    bool cropped = v && nvn_crop_rect(crop, w, h, rect);
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = NULL;
    rl_present *pres = NULL;
    bool shown = true;
    uint8_t *px = NULL;
    uint64_t frame;
    bool capture = cropped && vkf_capture_due(&frame);
    bool counted = false, busy = false, acquired = false;
    rl_present_slot slot;
    uint64_t hud_field = 0;
    bool hud_refused = false;
    if (cropped)
        rl_frame_set_picture(rect[2], rect[3]);
    if (cropped && b && b->open) {
        nvn_core_leave();
        pthread_mutex_unlock(&g.lock);
        if (rl_warmup_active())
            rl_warmup_game_started();
        win = present_window(rect[2], rect[3]);
        pres = win ? rl_window_presenter(win) : NULL;
        pthread_mutex_lock(&g.lock);
        lp_wait_off();
        v = image_of(&r, texture);
        shown = v != NULL;
    }
    uint32_t nrect[4] = { 0, 0, rect[2], rect[3] };
    if (shown && pres) {
        nvn_motion_present(&r, v, rect, interval);
        hud_refused = nvn_motion_hud_refused(&hud_field);
        VkImage native;
        (void)nvn_motion_native_shown(&native, nrect);
        /* Finish the native resolve before sizing the slot, but never acquire
         * it with the replay lock RC()->held. A busy mailbox keeps its picture. */
        pthread_mutex_unlock(&g.lock);
#ifdef __ANDROID__
        rl_present_source_rate(pres, interval && interval <= 4 ? 60 / interval : 0);
#endif
        acquired = rl_present_slot_try_begin(pres, nrect[2], nrect[3], &slot, &busy);
        pthread_mutex_lock(&g.lock);
        lp_wait_off();
        v = image_of(&r, texture);
        shown = v && (acquired || busy);
        if (!v && acquired)
            rl_present_slot_abort(pres, &slot);
    }
    if (shown && acquired) {
        slot.fg_hud_refused = hud_refused;
        slot.fg_hud_field = hud_field;
        uint64_t after = 0;
        bool host = false;
        if (!present_to_slot(&r, v, rect, &slot, &after, n, &host)) {
            rl_present_slot_abort(pres, &slot);
            shown = false;
        } else {
            rl_present_slot_end_after(pres, &slot, nrect[2], nrect[3], after ? (uint64_t)(uintptr_t)g.timeline : 0,
                                      after, host);
            counted = true;
            nvn_flash_presented(&r, n);
        }
    }
    if (shown && cropped && v && !pres)
        present_watch_only(&r, v, rect, n);
    /* Scheduled and file triggers also apply to headless frames, which have no presenter slot. */
    if (shown && cropped)
        nvn_diff_presented(&r, n);
    if (shown && capture && pres && capture_async(&r, v, rect, w, frame))
        capture = false;
    bool shot = cropped && !pres && rl_menu_window_shot_wanted();
    bool pixels = capture || shot || (cropped && win && !pres && b->present_rgb);
    if (shown && pixels)
        px = present_readback(&r, v);
    if (shown && px && capture)
        vkf_capture_write(frame, (uint64_t)now_ns(), rect[2], rect[3], px + ((size_t)rect[1] * w + rect[0]) * 4,
                          (size_t)w * 4, false);
    if (shown && px && shot)
        rl_menu_window_shot_frame(px + ((size_t)rect[1] * w + rect[0]) * 4, rect[2], rect[3], (size_t)w * 4, false);
    uint8_t *rgb = NULL;
    if (px && win && !pres && b->present_rgb) {
        size_t need = (size_t)rect[2] * rect[3] * 3;
        if (need > pres_buf.rgb_cap) {
            free(pres_buf.rgb);
            pres_buf.rgb = malloc(need);
            pres_buf.rgb_cap = pres_buf.rgb ? need : 0;
        }
        uint8_t *dst = pres_buf.rgb;
        for (uint32_t y = 0; dst && y < rect[3]; y++) {
            const uint8_t *src = px + ((size_t)(rect[1] + y) * w + rect[0]) * 4;
            for (uint32_t x = 0; x < rect[2]; x++, src += 4, dst += 3) {
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
            }
        }
        rgb = pres_buf.rgb;
    }
    free(px);
    nvn_present_unlock();
    if (!v || r.begin_failed)
        return NVN_PENDING();
    if (!shown)
        return nvn_vk_fatal(c, "cannot present texture 0x%llx (format %u): its copy to the window failed",
                              (unsigned long long)texture, format);
    if (!cropped)
        return nvn_vk_fatal(c, "the window crop %d,%d %dx%d leaves nothing of the %ux%u texture 0x%llx",
                              crop[0], crop[1], crop[2], crop[3], w, h, (unsigned long long)texture);
    nvn_core_leave();
    if (nvn_trace_on())
        trace_present_costs();
    int64_t paced_at = now_ns();
    nvn_gpuprof_span(SPAN_PRESENT, pres_t0, paced_at);
    pace_present(interval, counted ? texture : 0);
    g_last_present_ns = now_ns();
    nvn_gpuprof_span(SPAN_PACE, paced_at, g_last_present_ns);
    nvn_trace('N', n, (uint64_t)(g_last_present_ns - paced_at), 0);
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "present %llu: texture 0x%llx, %ux%u", (unsigned long long)n, (unsigned long long)texture,
               rect[2], rect[3]);
    nvn_frame_presented(interval);
    nvn_ab_present(n + 1);
    nvn_pool_use_present();
    present_rate(n + 1);
    nvn_snapshot_step(n + 1);
    if (rgb) {
        rl_window_present_rgb(win, rgb, rect[2], rect[3]);
        counted = true;
    }
    if (!counted) {
        rl_capture_present_begin();
        rl_capture_present_end();
    }
    nvn_core_return();
    if (n == 0) {
        rl_log(RL_LOG_INFO, "nvn", "first frame on the host device: %ux%u, %s", rect[2], rect[3],
               pres ? "presented from the GPU" : px ? "presented through host memory" : "not shown");
        nvn_xlate_presented();
    }
    return RL_OK;
}

int nvn_vk_present_frame(rl_ctx *c, const uint8_t *mem, uint64_t texture, const int32_t crop[4], uint32_t interval,
                         nvn_sched_run *barrier, int status)
{
    if (status == RL_OK)
        status = present_frame(c, mem, texture, crop, interval);
    if (barrier) {
        present_barrier_drop(barrier);
        if (status == RL_OK)
            status = pump_parked(c, mem, true);
    }
    return status;
}

int nvn_present(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t texture, const int32_t crop[4], uint32_t interval)
{
    nvn_sched_run *barrier;
    int rc = nvn_vk_present_barrier(c, queue, &barrier);
    if (rc == RL_OK && barrier) {
        rc = nvn_vk_wait_queue_replay(c, mem, queue, barrier->ticket - 1, "nvnQueuePresentTexture");
        if (rc == RL_OK) {
            bool ready;
            rc = present_barrier_check(barrier, &ready);
            if (!ready)
                rc = RL_PENDING;
        }
    }
    return nvn_vk_present_frame(c, mem, texture, crop, interval, barrier, rc);
}
