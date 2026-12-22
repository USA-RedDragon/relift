#include "nvn_memory.h"
/**
 * @file nvn_rec.c
 * @brief The recorder: a thread that makes the layer's command buffer calls (vkCmd*) for the thread that replays.
 *
 * The replay thread spends a fifth of its time inside the host driver recording commands. With the recorder on
 * (the default; RELIFT_NVN_RECORDER=0 turns it off in dev, lane and debug-key builds, player packages built with
 * RL_NO_DEBUG_STUB always have it), VK() hands every vkCmd* the layer makes on the batch's command buffer to an
 * encoder (the thunk below of that command) that copies the call, its by-value arguments and every array or struct
 * they point to, into a byte ring; the recorder thread takes the records out in the order they were put in and makes
 * the same calls on the same command buffer. The device gets the same calls in the same order, so what it runs is
 * the same by construction.
 *
 * Descriptor set updates (vkUpdateDescriptorSets) go to the recorder too, in order with the commands: an update runs
 * before the bind encoded after it, as before. Only the updated set is used by both threads at once; the spec asks
 * one thread at a time of the set, not of its pool, so the replay may allocate from the pool meanwhile.
 *
 * What must see the command buffer complete, or touches it or its pool besides a vkCmd*, waits until the recorder
 * has made every call before it (it drains the ring): vkBeginCommandBuffer, vkEndCommandBuffer,
 * vkResetCommandBuffer, the pool's calls, a vkCmd* or descriptor update with no encoder here, a call on another
 * command buffer (all come from one pool, which one thread at a time may use), queue submits, destroying or freeing
 * what a call may name (images, views, buffers, memory, pipelines, layouts, descriptor pools and sets, query pools,
 * events, samplers), and the recorders the layer does not own (debug labels, upscaling and frame generation).
 * So the driver sees each destroy after the calls that name the object, as before. Every other call (creating
 * objects, allocating descriptor sets, fences, queries read on the host, maps) stays on the calling thread as
 * before: none of them is recorded into a command buffer.
 *
 * Only the threads that record the batch (the one that began it, and those holding the layer's lock) encode or
 * wait; any other thread's calls are made at once, as they were.
 *
 * It was off by default once: an early measurement found it cost 0.3 ms a present, before a texture slot's
 * replaced views stopped draining it at each rebind. Measured since on the same binary in one run (in-run A/B r1/r2,
 * one indoor scene on an RTX 3070, 240 s, frame attribution off): frame -1.48 ms [-1.70, -1.25] a present over
 * 37 pairs, mean 21.70 -> 20.31 ms, p95 30.7 -> 29.0 ms; on the RTX 3090 (tlrec1, 82 pairs) -0.30 ms [-0.51, -0.07].
 *
 * The switch is read when a batch begins, so an A/B (RELIFT_NVN_AB=RELIFT_NVN_RECORDER:30) flips it between
 * batches. RELIFT_NVN_RECORDER=check runs the recorder and hashes every call twice, as encoded and as the recorder
 * decoded it again for the driver; a batch whose two hashes differ is logged as an error.
 *
 * Barrier dedupe follows commands at the producer's encoder, not VK() lookups or host-side records.
 * Neither decoding nor the timing of background Vulkan calls can separate two producer barriers.
 */
#include "nvn_rec.h"
#include <relift/finish.h>
#include <relift/thread_name.h>
#include "nvn_vk.h"
#include "nvn_pipe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief Bytes of the ring, small enough to stay in the cache the two cores share, and the largest record put into it
 * (a larger call drains and is made at once).
 */
#define RING (2u << 20)
#define RECORD_MAX (RING / 4)
/** @brief Bytes put in before the recorder is shown them (it is shown sooner by any wait). */
#define PUBLISH 1024u
#define A8(n) (((size_t)(n) + 7u) & ~(size_t)7u)
/** @brief Bytes a record of n payload bytes takes in the ring (16-aligned, so a skip record always fits). */
#define REC_SIZE(n) ((sizeof(rec_hdr) + A8(n) + 15u) & ~(size_t)15u)

/** @brief A record in the ring: its run function (NULL to skip to the ring's start), its bytes with this header. */
typedef struct rec_hdr {
    void (*run)(const void *payload);
    uint32_t size;
    uint32_t id;
} rec_hdr;

static struct {
    /* Each group on its own cache lines, so the two threads do not take a line from each other per call. */
    /** @brief Bytes put in since the start (they never wrap; the offset is the count mod RING); the replay writes it. */
    _Alignas(64) uint64_t head;
    /** @brief Bytes taken out since the start; the recorder writes it. */
    _Alignas(64) uint64_t tail;
    /** @brief The recorder sleeps for records; a thread waits for the ring to empty or to make room. */
    _Alignas(64) int sleeping, waiting;
    /** @brief The recorder's own: the batch's hash and count of calls as run, and the scratch for a re-encoding. */
    _Alignas(64) uint64_t h_run, n_run;
    uint8_t *chk;
    /** @brief The replay's own: the hash and count of calls as encoded, the tail it last read, counts. */
    _Alignas(64) uint64_t h_enc, n_enc;
    uint64_t tail_seen;
    /** @brief The bytes put in, and of them the ones published in head (every PUBLISH bytes, and at each wait). */
    uint64_t put, published;
    nvn_rec_stats st;
    /** @brief Scratch for an encoding made to be hashed only (check mode without the ring). */
    uint8_t *scratch;
    /** @brief Set when a batch starts and read by both. */
    _Alignas(64) bool started, thread_ok;
    uint8_t *ring;
    pthread_mutex_t mu;
    pthread_cond_t wake, drained;
    /** @brief The command buffer of the batch being recorded with the recorder, NULL when none. */
    VkCommandBuffer cb;
    /** @brief The batch puts its records into the ring (else, in check mode, it encodes and runs them at once). */
    bool ring_on;
    bool check;
    /** @brief The extension commands' host functions (the layer's g.<name> point at the encoders t_<name>). */
    NVN_EXT_CMDS(NVN_EXT_CMD_FIELD)
    /** @brief Test override of the switch: -1 reads it, else the mode (0 off, 1 on, 2 check). */
    int force;
    bool force_ring;
    /** @brief The last batches' hashes, for tests. */
    uint64_t hist[64];
    uint32_t nhist;
} R = { .force = -1, .force_ring = true };

uint32_t nvn_rec_busy;

/**
 * @brief Per-draw descriptor sets made on the recorder (the render split's first stage, on 64-bit hosts, see
 * .work/design/render-split.md). The replay keeps deciding which sets a draw needs (constant_sets' memo); on a miss it
 * hands the recorder one record with the two layouts and the writes, and binds two virtual sets: VSET_TAG with the
 * set's number in the batch. The recorder allocates the real sets from its own pools for the batch's slot, writes
 * them, and notes them in map; each vkCmdBindDescriptorSets it makes swaps a virtual set for its real one. The device
 * sees the same allocations, writes and binds in the same order as before; only the pool that holds the sets differs.
 * A virtual set is valid for its batch only, as the memo's sets are (it is keyed by g.flushes).
 */
#define VSET_TAG 0xfff5000000000000ull
#define VSET_CAP (1u << 15)
/** @brief Marks a virtual set made in a segment: its id indexes that segment's own map (nvn_rec_seg.map). */
#define VSET_LOCAL (1ull << 40)
#define VSET_POOLS 64u
static struct {
    /** @brief The real set of each virtual set of the batch: the recorder writes it, the replay reads it drained. */
    VkDescriptorSet map[VSET_CAP];
    /** @brief The replay's: virtual sets handed out in the batch. */
    uint32_t next, joined;
    /** @brief The recorder records this batch: its sets are made there (else at once, from the same pools). */
    bool on;
    /** @brief The recorder could not allocate sets (it logged why); the replay stops at its next set. */
    int failed;
    /** @brief Each slot's pools, used in turn as one fills; reset when the slot is next used. */
    struct {
        VkDescriptorPool p[VSET_POOLS];
        uint32_t n, cur;
    } pools[NVN_SLOTS];
    /** @brief Records handed on (the replay's) and pools made (the recorder's). */
    uint64_t made, pools_made;
} V;

/** @brief A virtual set's handle for its bits, and back (VkDescriptorSet is a pointer on 64-bit hosts, a uint64_t on
 * 32-bit ones, so the bits never pass through a 32-bit uintptr_t). */
static inline VkDescriptorSet vset_handle(uint64_t v)
{
#if VK_USE_64_BIT_PTR_DEFINES
    return (VkDescriptorSet)(uintptr_t)v;
#else
    return (VkDescriptorSet)v;
#endif
}

static inline uint64_t vset_bits(VkDescriptorSet s)
{
#if VK_USE_64_BIT_PTR_DEFINES
    return (uint64_t)(uintptr_t)s;
#else
    return (uint64_t)s;
#endif
}


/** @brief The recorder's: the graphics pipeline its batch has bound (RELIFT_NVN_SPLIT_PIPE dedupe), NULL when unknown. */
static VkPipeline rec_gfx;

/* Direct recordings can bypass nvn_rec_start. Remember their buffer on the
 * producer, without granting that thread ownership of a future recorder ring. */
static __thread struct {
    bool ring, direct;
    VkCommandBuffer cb;
} t_owner;

void nvn_rec_direct_producer(VkCommandBuffer cb)
{
    t_owner.direct = true;
    t_owner.cb = cb;
}

/**
 * @brief A segment's buffer holds records of this header then their payload (8-aligned): the run function, the
 * command id and the payload's bytes as the encoder gave them (what check mode hashes).
 */
typedef struct seg_hdr {
    void (*run)(const void *payload);
    uint32_t id;
    uint32_t n;
} seg_hdr;

struct nvn_rec_seg {
    VkCommandBuffer cb;
    uint8_t *buf;
    size_t len, cap;
    uint32_t calls;
    bool failed;
    /** @brief Set by the recorder (release) once it made the segment's calls; cleared when the owner joins it. */
    int done;
    /** @brief Virtual descriptor sets the segment made, and their real sets (the recorder fills map as it makes the
     * segment's calls); grown as needed, so a segment holds any number. */
    uint32_t nsets, map_cap;
    uint64_t encoded;
    size_t pool_at;
    VkDescriptorSet *map;
    /** @brief Scratch an encoder writes a call that the segment cannot hold into (failed is set; nothing is kept). */
    uint8_t *spill;
};

/** @brief The segment the calling thread records into, NULL when none. */
static __thread nvn_rec_seg *t_seg;
/** @brief The recorder's: the segment whose calls it is making, NULL outside one. */
static nvn_rec_seg *rec_seg;
static void *seg_take(nvn_rec_seg *s, VkCommandBuffer cb, size_t n, bool encodable);
static void seg_give(nvn_rec_seg *s, uint32_t id, void (*run)(const void *), void *p, size_t n);

/**
 * @brief Whether the calling thread records the batch: the one that started it, or one holding the layer's lock (a
 * present appends its copy so). Another thread's calls name nothing the batch's calls do and never wait for them.
 */
static inline bool producer(void) { return t_owner.ring || nvn_vk_lock_held(); }

static inline void relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield");
#endif
}

static uint64_t hash_bytes(uint64_t h, uint32_t id, const void *p, size_t n)
{
    h ^= id;
    h *= 0x100000001b3ull;
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

/** @brief In check mode, hashes a call as the recorder runs it (its re-encoding). */
#ifdef RL_CHECKS
static void diff_record(uint32_t id, const void *p, size_t n, bool buffers);
static void diff_pipe(VkPipeline pl, bool bind);
static void diff_begin(void);
static void diff_end(void);
#endif
#define run_hash(i, p, n) run_hash_impl(i, p, n, false)
static void run_hash_impl(uint32_t id, const void *p, size_t n, bool buffers)
{
    (void)buffers;
    if (R.check) {
#ifdef RL_CHECKS
        diff_record(id, p, n, buffers);
#endif
        R.h_run = hash_bytes(R.h_run, id, p, n);
        R.n_run++;
    }
}

/** @brief Wakes the threads waiting in wait_tail (the recorder, after making calls). */
static void wake_waiters(void)
{
    pthread_mutex_lock(&R.mu);
    pthread_cond_broadcast(&R.drained);
    pthread_mutex_unlock(&R.mu);
}

static void *recorder_main(void *arg)
{
    rl_thread_name("relift-record");
    (void)arg;
    for (;;) {
        uint64_t t = R.tail;
        if (__atomic_load_n(&R.head, __ATOMIC_ACQUIRE) == t) {
            /* Made every call handed on: a thread waiting for that is told (the check after a full fence, so a
             * waiter that set its flag before reading the tail is never missed). */
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            if (__atomic_load_n(&R.waiting, __ATOMIC_RELAXED))
                wake_waiters();
#if defined(__ANDROID__) && defined(__aarch64__)
            const int spin_limit = 24000;
#else
            const int spin_limit = 4000;
#endif
            int spins = 0;
            while (__atomic_load_n(&R.head, __ATOMIC_ACQUIRE) == t && spins < spin_limit) {
                relax();
                spins++;
            }
            if (__atomic_load_n(&R.head, __ATOMIC_ACQUIRE) == t) {
                pthread_mutex_lock(&R.mu);
                __atomic_store_n(&R.sleeping, 1, __ATOMIC_SEQ_CST);
                while (__atomic_load_n(&R.head, __ATOMIC_SEQ_CST) == t)
                    pthread_cond_wait(&R.wake, &R.mu);
                __atomic_store_n(&R.sleeping, 0, __ATOMIC_RELAXED);
                pthread_mutex_unlock(&R.mu);
            }
        }
        uint64_t h = __atomic_load_n(&R.head, __ATOMIC_ACQUIRE);
        while (t != h) {
            const rec_hdr *r = (const rec_hdr *)(R.ring + t % RING);
            if (r->run)
                r->run(r + 1);
            t += r->size;
            __atomic_store_n(&R.tail, t, __ATOMIC_RELEASE);
            if (__atomic_load_n(&R.waiting, __ATOMIC_RELAXED))
                wake_waiters();
        }
    }
    return NULL;
}

/** @brief Wakes the recorder if it sleeps (a full fence first, so a recorder that went to sleep is seen). */
static void wake_recorder(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&R.sleeping, __ATOMIC_RELAXED)) {
        pthread_mutex_lock(&R.mu);
        pthread_cond_signal(&R.wake);
        pthread_mutex_unlock(&R.mu);
    }
}

/** @brief Shows the recorder every record put in (a waiting thread does first). */
static void publish(void)
{
    if (R.put != R.published) {
        R.published = R.put;
        __atomic_store_n(&R.head, R.put, __ATOMIC_RELEASE);
        if (__atomic_load_n(&R.sleeping, __ATOMIC_RELAXED))
            wake_recorder();
    }
}

/** @brief Waits until the ring holds at most keep bytes. */
static void wait_tail(uint64_t keep)
{
    uint64_t head = R.put;
    if (head - R.tail_seen <= keep)
        return;
    publish();
    if (head - R.tail_seen <= keep)
        return;
    if (head - (R.tail_seen = __atomic_load_n(&R.tail, __ATOMIC_ACQUIRE)) <= keep)
        return;
    wake_recorder();
    for (int i = 0; i < 5000; i++) {
        relax();
        if (head - (R.tail_seen = __atomic_load_n(&R.tail, __ATOMIC_ACQUIRE)) <= keep)
            return;
    }
    R.st.waits++;
    pthread_mutex_lock(&R.mu);
    __atomic_store_n(&R.waiting, 1, __ATOMIC_SEQ_CST);
    while (head - (R.tail_seen = __atomic_load_n(&R.tail, __ATOMIC_SEQ_CST)) > keep)
        pthread_cond_wait(&R.drained, &R.mu);
    __atomic_store_n(&R.waiting, 0, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&R.mu);
}

/** @brief Drains that found calls in the ring, by what drained: a command id, or one of the ids past VKG_COUNT. */
static uint64_t drain_by[VKG_COUNT + 16];
enum { DRAIN_OTHER = VKG_COUNT + 8, DRAIN_BIG, DRAIN_EXTERNAL, DRAIN_END };

static void drain_for(unsigned why)
{
    if (!nvn_rec_busy || !producer())
        return;
    if (R.ring_on && R.put != (R.tail_seen = __atomic_load_n(&R.tail, __ATOMIC_ACQUIRE))) {
        R.st.drains++;
        drain_by[why]++;
        wait_tail(0);
    }
}

void nvn_rec_drain(void) { drain_for(DRAIN_EXTERNAL); }

/** @brief Ends the batch's recording with the recorder: drains, and in check mode compares the batch's hashes. */
static void stop(void)
{
    drain_for(DRAIN_END);
    if (R.check) {
        if (R.h_enc != R.h_run || R.n_enc != R.n_run) {
            R.st.mismatches++;
            rl_log(RL_LOG_ERROR, "nvn", "recorder check (%s): a batch's %llu calls as encoded hash %016llx, its %llu as run %016llx",
                   R.ring_on ? "thread" : "at once", (unsigned long long)R.n_enc, (unsigned long long)R.h_enc, (unsigned long long)R.n_run,
                   (unsigned long long)R.h_run);
        }
        R.hist[R.nhist++ % 64] = R.h_enc;
    }
#ifdef RL_CHECKS
    diff_end();
#endif
    R.cb = NULL;
    R.check = false;
    __atomic_store_n(&nvn_rec_busy, 0, __ATOMIC_RELAXED);
}

void nvn_rec_sync(void)
{
    if (nvn_rec_busy && producer())
        stop();
}

/** @brief A call a segment cannot take reached a recording thread's drain or end: it went to the driver out of order. */
static void seg_fault(const char *what)
{
    /* Fatal invariant violation: avoid the shared diagnostic ring and tee. */
    rl_emergency_report(what);
    abort();
}

void nvn_rec_external(VkCommandBuffer cb)
{
    if (__builtin_expect(t_seg != NULL, 0))
        seg_fault("a command buffer recorded outside the layer");
    /* External recorders use their own Vulkan table. Even with the recorder thread off, their writes separate
     * the input and output barriers: the second cannot be elided as a duplicate of the first. */
    nvn_vk_command_note();
#ifdef RL_CHECKS
    if (nvn_rec_busy && cb == R.cb && producer() && getenv("NVN_DIFF_TRACE")) {
        static const char why[] = "external command buffer recording during NVN differential trace";
        rl_check_fail("nvn", why);
    }
#endif
    if (nvn_rec_busy && cb == R.cb && producer())
        stop();
    else
        nvn_rec_other(cb);
    if (cb == g.cb)
        nvn_dyn_reset();
}

void nvn_rec_other(VkCommandBuffer cb)
{
    if (__builtin_expect(t_seg != NULL, 0))
        seg_fault("a call on another command buffer");
    if (nvn_rec_busy && cb != R.cb && producer()) {
        R.st.others++;
        drain_for(DRAIN_OTHER);
    }
}

static int mode(void)
{
    if (R.force >= 0)
        return R.force;
#if defined(RL_NO_DEBUG_STUB)
    return 1;
#else
    static int cache = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_RECORDER", &cache, &is_ab);
#endif
}

/**
 * @brief In the child of a fork (the tests fork after the device is up): the recorder thread is not copied, so a new
 * one is started that runs what the ring holds and what comes after.
 */
#if !defined(_WIN32)
static void forked_child(void)
{
    pthread_mutex_init(&R.mu, NULL);
    pthread_cond_init(&R.wake, NULL);
    pthread_cond_init(&R.drained, NULL);
    R.sleeping = R.waiting = 0;
    pthread_t th;
    R.thread_ok = pthread_create(&th, NULL, recorder_main, NULL) == 0;
    if (R.thread_ok)
        pthread_detach(th);
    else
        R.cb = NULL, nvn_rec_busy = 0;
}
#endif

void nvn_rec_start(VkCommandBuffer cb)
{
    if (nvn_rec_busy)
        stop();
    nvn_rec_direct_producer(cb);
    nvn_vk_command_begin();
    V.on = false;
    V.next = V.joined = 0;
    /* the ring is drained (stop above): the recorder is idle, and the new command buffer has nothing bound */
    rec_gfx = NULL;
    nvn_rec_init();
    int m = mode();
#ifdef RL_CHECKS
    if (getenv("NVN_DIFF_TRACE"))
        m = 2;
#endif
    if (m <= 0)
        return;
    bool ring = m == 1 || m == 2 ? R.force < 0 || R.force_ring : false;
    if (!R.started) {
        R.started = true;
        pthread_mutex_init(&R.mu, NULL);
        pthread_cond_init(&R.wake, NULL);
        pthread_cond_init(&R.drained, NULL);
        R.ring = malloc(RING);
        if (R.ring)
            memset(R.ring, 0, RING); /* its pages are touched now, not on the first batches */
        R.scratch = malloc(RECORD_MAX + sizeof(rec_hdr));
        R.chk = malloc(RECORD_MAX + sizeof(rec_hdr));
        pthread_t th;
        R.thread_ok = R.ring && R.scratch && R.chk && pthread_create(&th, NULL, recorder_main, NULL) == 0;
        if (R.thread_ok) {
            pthread_detach(th);
#if !defined(_WIN32)
            pthread_atfork(NULL, NULL, forked_child);
#endif
        } else {
            rl_log(RL_LOG_WARN, "nvn", "the command recorder thread did not start; calls are made at once");
        }
    }
#ifdef RL_CHECKS
    if (getenv("NVN_DIFF_TRACE")) {
        if (!R.thread_ok) {
            static const char why[] = "NVN differential trace requires the command recorder thread";
            rl_check_fail("nvn", why);
        }
        ring = true;
    }
#endif
    if (!R.thread_ok)
        return;
    if (!ring && m != 2)
        return;
    t_owner.ring = true;
    R.cb = cb;
    R.ring_on = ring;
    R.check = m == 2;
    R.h_enc = R.h_run = 0xcbf29ce484222325ull;
    R.n_enc = R.n_run = 0;
    R.st.batches++;
#ifdef RL_CHECKS
    diff_begin();
#endif
    V.on = true;
    nvn_ab_engaged++;
    __atomic_store_n(&nvn_rec_busy, 1, __ATOMIC_RELAXED);
}

/**
 * @brief Room for a record of at most n payload bytes for a call on cb, or NULL when the call is to be made at once:
 * cb is not the recorded command buffer, the record is too big, or encodable is false (the ring is drained first,
 * so the call made at once follows every call before it).
 */
static void *take_record(VkCommandBuffer cb, size_t n, bool encodable)
{
    if (__builtin_expect(t_seg != NULL, 0))
        return seg_take(t_seg, cb, n, encodable);
    if (__builtin_expect(!__atomic_load_n(&nvn_rec_busy, __ATOMIC_RELAXED), 1) || !producer())
        return NULL;
    if (cb != R.cb || !encodable || n > RECORD_MAX) {
        R.st.direct++;
        drain_for(cb != R.cb ? DRAIN_OTHER : DRAIN_BIG);
        return NULL;
    }
    if (!R.ring_on)
        return R.scratch + sizeof(rec_hdr);
    size_t need = REC_SIZE(n);
    uint64_t off = R.put % RING;
    if (off + need > RING) {
        /* Skip to the ring's start with a record that only moves the reader on. */
        wait_tail(RING - (RING - off) - need);
        rec_hdr *s = (rec_hdr *)(R.ring + off);
        s->run = NULL;
        s->size = (uint32_t)(RING - off);
        s->id = 0;
        R.put += RING - off;
        off = 0;
    }
    wait_tail(RING - need);
    return R.ring + off + sizeof(rec_hdr);
}

/* Only command encoders come through here. Both the ring and direct fallback
 * issue a command. Standalone test segments without a replay context own no
 * barrier state; host records and segment reservations use take_record directly. */
static void *take(VkCommandBuffer cb, size_t n, bool encodable)
{
    bool recording;
    if (t_seg)
        recording = nvn_vk_range_worker();
    else if (__atomic_load_n(&nvn_rec_busy, __ATOMIC_RELAXED))
        recording = producer() && cb == R.cb;
    else
        recording = (t_owner.direct && cb == t_owner.cb) || (nvn_vk_lock_held() && cb == g.cb);
    if (recording)
        nvn_vk_command_note();
    return take_record(cb, n, encodable);
}

/** @brief Puts the reserved record in the ring, or in check mode without the ring runs it. */
static void give(uint32_t id, void (*run)(const void *), void *p, size_t n)
{
    if (__builtin_expect(t_seg != NULL, 0)) {
        seg_give(t_seg, id, run, p, n);
        return;
    }
    R.st.calls++;
    if (R.check) {
        R.h_enc = hash_bytes(R.h_enc, id, p, n);
        R.n_enc++;
    }
    if (!R.ring_on) {
        run(p);
        return;
    }
    rec_hdr *h = (rec_hdr *)p - 1;
    h->run = run;
    h->size = (uint32_t)REC_SIZE(n);
    h->id = id;
    R.put += h->size;
    /* The recorder sees new records in steps, so the line of head does not move between the threads per call; a
     * sleep missed here is seen by the next step or the next wait (wake_recorder). */
    if (R.put - R.published >= PUBLISH)
        publish();
}

/* ---- Segments (nvn_rec.h): a range's calls encoded on another thread, then joined into the batch in order. ---- */

/** @brief Bytes a record of n payload bytes takes in a segment (16-aligned, as in the ring). */
#define SEG_REC(n) ((sizeof(seg_hdr) + A8(n) + 15u) & ~(size_t)15u)

nvn_rec_seg *nvn_rec_seg_new(void)
{
    nvn_rec_seg *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->spill = malloc(RECORD_MAX + 64);
    if (!s->spill) {
        free(s);
        return NULL;
    }
    s->done = 1;
    return s;
}

void nvn_rec_seg_free(nvn_rec_seg *s)
{
    if (!s)
        return;
    free(s->buf);
    free(s->spill);
    free(s->map);
    free(s);
}

bool nvn_rec_seg_ready(void)
{
    return __atomic_load_n(&nvn_rec_busy, __ATOMIC_RELAXED) && t_owner.ring && !t_seg && R.cb;
}

void nvn_rec_seg_reset(nvn_rec_seg *s, VkCommandBuffer cb)
{
    s->cb = cb;
    s->len = 0;
    s->calls = 0;
    s->failed = false;
    s->nsets = 0;
    s->pool_at = SIZE_MAX;
}

void nvn_rec_seg_begin(nvn_rec_seg *s) { t_seg = s; }

void nvn_rec_pool_point(void)
{
    if (t_seg && t_seg->pool_at == SIZE_MAX)
        t_seg->pool_at = t_seg->len;
}
void nvn_rec_seg_end(void) { t_seg = NULL; }
bool nvn_rec_seg_active(void) { return t_seg != NULL; }
bool nvn_rec_seg_ok(const nvn_rec_seg *s) { return !s->failed; }
uint32_t nvn_rec_seg_calls(const nvn_rec_seg *s) { return s->calls; }
bool nvn_rec_seg_done(const nvn_rec_seg *s) { return __atomic_load_n(&s->done, __ATOMIC_ACQUIRE) != 0; }

static void *seg_take(nvn_rec_seg *s, VkCommandBuffer cb, size_t n, bool encodable)
{
    if (s->failed || cb != s->cb || !encodable || n > RECORD_MAX) {
        s->failed = true;
        return s->spill;
    }
    size_t need = s->len + SEG_REC(n);
    if (need > s->cap) {
        size_t cap = s->cap ? s->cap : 64u << 10;
        while (cap < need)
            cap *= 2;
        uint8_t *b = realloc(s->buf, cap);
        if (!b) {
            s->failed = true;
            return s->spill;
        }
        s->buf = b;
        s->cap = cap;
    }
    return s->buf + s->len + sizeof(seg_hdr);
}

static void seg_give(nvn_rec_seg *s, uint32_t id, void (*run)(const void *), void *p, size_t n)
{
    if (s->failed)
        return;
    seg_hdr *h = (seg_hdr *)p - 1;
    h->run = run;
    h->id = id;
    h->n = (uint32_t)n;
    s->len += SEG_REC(n);
    s->calls++;
}

/** @brief Makes a segment's calls in order, then marks it made. */
static void seg_run(nvn_rec_seg *s)
{
    rec_seg = s;
    for (size_t at = 0; at < s->len;) {
        const seg_hdr *h = (const seg_hdr *)(s->buf + at);
        h->run(h + 1);
        at += SEG_REC(h->n);
    }
    rec_seg = NULL;
    __atomic_store_n(&s->done, 1, __ATOMIC_RELEASE);
}

static void x_seg(const void *p)
{
    nvn_rec_seg *s;
    memcpy(&s, p, sizeof s);
    seg_run(s);
}

uint64_t nvn_rec_seg_hash(const nvn_rec_seg *s)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t at = 0; at < s->len;) {
        const seg_hdr *r = (const seg_hdr *)(s->buf + at);
        h = hash_bytes(h, r->id, r + 1, r->n);
        at += SEG_REC(r->n);
    }
    return h;
}

/* Reserve one ring entry without advancing the producer past it. take_record may
 * drain an earlier prefix and insert wrap padding, but this segment is never
 * visible until the owner advances R.put. No intervening recorder calls. */
bool nvn_rec_seg_prepare(nvn_rec_seg *s)
{
    if (!nvn_rec_seg_ready() || s->failed || s->cb != R.cb || !nvn_rec_seg_done(s) ||
        __atomic_load_n(&V.failed, __ATOMIC_ACQUIRE) || nvn_rec_pipe_failed() ||
        s->nsets > VSET_CAP - V.next - V.joined)
        return false;
    if (!s->calls)
        return true;
    if (!R.ring_on)
        return false;
    void *w = take_record(R.cb, sizeof s, true);
    if (!w)
        return false;
    memcpy(w, &s, sizeof s);
    rec_hdr *h = (rec_hdr *)w - 1;
    h->run = x_seg;
    h->size = (uint32_t)REC_SIZE(sizeof s);
    h->id = 0;
    return true;
}

void nvn_rec_seg_seal(nvn_rec_seg *s)
{
    s->encoded = R.h_enc;
    if (R.check)
        for (size_t at = 0; at < s->len;) {
            const seg_hdr *h = (const seg_hdr *)(s->buf + at);
            s->encoded = hash_bytes(s->encoded, h->id, h + 1, h->n);
            at += SEG_REC(h->n);
        }
}

void nvn_rec_seg_publish(nvn_rec_seg *s)
{
    V.made += s->nsets / 2;
    V.joined += s->nsets;
    R.st.calls += s->calls;
    if (R.check) {
        R.h_enc = s->encoded;
        R.n_enc += s->calls;
    }
    if (s->calls) {
        __atomic_store_n(&s->done, 0, __ATOMIC_RELAXED);
        R.put += REC_SIZE(sizeof s);
    }
}

void nvn_rec_kick(void) { publish(); }

bool nvn_rec_seg_join(nvn_rec_seg *s)
{
    /* Non-threaded recorder tests execute directly, outside worker merge. */
    if (!R.ring_on && s->calls) {
        if (!nvn_rec_seg_ready() || s->failed || s->cb != R.cb || !nvn_rec_seg_done(s))
            return false;
        V.made += s->nsets / 2;
        R.st.calls += s->calls;
        if (R.check)
            for (size_t at = 0; at < s->len;) {
                const seg_hdr *h = (const seg_hdr *)(s->buf + at);
                R.h_enc = hash_bytes(R.h_enc, h->id, h + 1, h->n);
                R.n_enc++;
                at += SEG_REC(h->n);
            }
        seg_run(s);
        return true;
    }
    if (!nvn_rec_seg_prepare(s))
        return false;
    nvn_rec_seg_seal(s);
    nvn_rec_seg_publish(s);
    publish();
    return true;
}

/* ---- Encoders. Each command has its argument record A_x, its encoder (the thunk VK() gives), and its run function
 * x_x that decodes the record, re-encodes it for the hash in check mode, and makes the call. ---- */

#define FN(name) ((PFN_##name)g.fns.f[VKG_##name])

/** @brief Copies n bytes to *w and moves *w past them, kept 8-aligned (the gap zeroed); returns where they went. */
static inline void *put(uint8_t **w, const void *src, size_t n)
{
    void *d = *w;
    if (n)
        memcpy(d, src, n);
    memset((uint8_t *)d + n, 0, A8(n) - n);
    *w += A8(n);
    return d;
}

static inline const void *get(const uint8_t **r, size_t n)
{
    const void *s = *r;
    *r += A8(n);
    return s;
}

/** @brief Whether n structs of stride bytes at p, each starting with sType and pNext, have no pNext chain. */
static bool no_next(const void *p, uint32_t n, size_t stride)
{
    for (uint32_t i = 0; i < n; i++) {
        const void *next;
        memcpy(&next, (const uint8_t *)p + i * stride + 8, sizeof next);
        if (next)
            return false;
    }
    return true;
}

/** @brief Zeroes the padding after each struct's sType and its last tail bytes, so an encoding hashes the same. */
static void canon(void *p, uint32_t n, size_t stride, size_t tail)
{
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *s = (uint8_t *)p + i * stride;
        memset(s + 4, 0, 4);
        if (tail)
            memset(s + stride - tail, 0, tail);
    }
}

#define TAIL(T, last) (sizeof(T) - offsetof(T, last) - sizeof(((T *)0)->last))

/* By-value commands: the record is the arguments. */
#define V_RUN(name, ...)                                                                                               \
    static void x_##name(const void *p)                                                                                \
    {                                                                                                                  \
        const A_##name *a = p;                                                                                         \
        run_hash(VKG_##name, a, sizeof *a);                                                                            \
        FN(name)(__VA_ARGS__);                                                                                         \
    }

#define V0(name)                                                                                                       \
    typedef struct { VkCommandBuffer cb; } A_##name;                                                                   \
    V_RUN(name, a->cb)                                                                                                 \
    static void t_##name(VkCommandBuffer cb)                                                     \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                \
        if (!a)                                                                                                        \
            { FN(name)(cb); return; }                                                                                       \
        memset(a, 0, sizeof *a);                                                                                       \
        a->cb = cb;                                                                                                    \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                      \
    }
#define V1(name, T1)                                                                                                   \
    typedef struct { VkCommandBuffer cb; T1 a1; } A_##name;                                                            \
    V_RUN(name, a->cb, a->a1)                                                                                          \
    static void t_##name(VkCommandBuffer cb, T1 a1)                                              \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                \
        if (!a)                                                                                                        \
            { FN(name)(cb, a1); return; }                                                                                   \
        memset(a, 0, sizeof *a);                                                                                       \
        a->cb = cb, a->a1 = a1;                                                                                        \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                      \
    }
#define V2(name, T1, T2)                                                                                               \
    typedef struct { VkCommandBuffer cb; T1 a1; T2 a2; } A_##name;                                                     \
    V_RUN(name, a->cb, a->a1, a->a2)                                                                                   \
    static void t_##name(VkCommandBuffer cb, T1 a1, T2 a2)                                       \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                \
        if (!a)                                                                                                        \
            { FN(name)(cb, a1, a2); return; }                                                                               \
        memset(a, 0, sizeof *a);                                                                                       \
        a->cb = cb, a->a1 = a1, a->a2 = a2;                                                                            \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                      \
    }
#define V3(name, T1, T2, T3)                                                                                           \
    typedef struct { VkCommandBuffer cb; T1 a1; T2 a2; T3 a3; } A_##name;                                              \
    V_RUN(name, a->cb, a->a1, a->a2, a->a3)                                                                            \
    static void t_##name(VkCommandBuffer cb, T1 a1, T2 a2, T3 a3)                                \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                \
        if (!a)                                                                                                        \
            { FN(name)(cb, a1, a2, a3); return; }                                                                           \
        memset(a, 0, sizeof *a);                                                                                       \
        a->cb = cb, a->a1 = a1, a->a2 = a2, a->a3 = a3;                                                                \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                      \
    }
#define V4(name, T1, T2, T3, T4)                                                                                       \
    typedef struct { VkCommandBuffer cb; T1 a1; T2 a2; T3 a3; T4 a4; } A_##name;                                       \
    V_RUN(name, a->cb, a->a1, a->a2, a->a3, a->a4)                                                                     \
    static void t_##name(VkCommandBuffer cb, T1 a1, T2 a2, T3 a3, T4 a4)                         \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                \
        if (!a)                                                                                                        \
            { FN(name)(cb, a1, a2, a3, a4); return; }                                                                       \
        memset(a, 0, sizeof *a);                                                                                       \
        a->cb = cb, a->a1 = a1, a->a2 = a2, a->a3 = a3, a->a4 = a4;                                                    \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                      \
    }
#define V5(name, T1, T2, T3, T4, T5)                                                                                   \
    typedef struct { VkCommandBuffer cb; T1 a1; T2 a2; T3 a3; T4 a4; T5 a5; } A_##name;                                \
    V_RUN(name, a->cb, a->a1, a->a2, a->a3, a->a4, a->a5)                                                              \
    static void t_##name(VkCommandBuffer cb, T1 a1, T2 a2, T3 a3, T4 a4, T5 a5)                  \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                \
        if (!a)                                                                                                        \
            { FN(name)(cb, a1, a2, a3, a4, a5); return; }                                                                   \
        memset(a, 0, sizeof *a);                                                                                       \
        a->cb = cb, a->a1 = a1, a->a2 = a2, a->a3 = a3, a->a4 = a4, a->a5 = a5;                                        \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                      \
    }
#define V6(name, T1, T2, T3, T4, T5, T6)                                                                               \
    typedef struct { VkCommandBuffer cb; T1 a1; T2 a2; T3 a3; T4 a4; T5 a5; T6 a6; } A_##name;                         \
    V_RUN(name, a->cb, a->a1, a->a2, a->a3, a->a4, a->a5, a->a6)                                                       \
    static void t_##name(VkCommandBuffer cb, T1 a1, T2 a2, T3 a3, T4 a4, T5 a5, T6 a6)                                  \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                 \
        if (!a) { FN(name)(cb, a1, a2, a3, a4, a5, a6); return; }                                                        \
        memset(a, 0, sizeof *a);                                                                                        \
        a->cb = cb, a->a1 = a1, a->a2 = a2, a->a3 = a3, a->a4 = a4, a->a5 = a5, a->a6 = a6;                             \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                       \
    }
#define V7(name, T1, T2, T3, T4, T5, T6, T7)                                                                           \
    typedef struct { VkCommandBuffer cb; T1 a1; T2 a2; T3 a3; T4 a4; T5 a5; T6 a6; T7 a7; } A_##name;                  \
    V_RUN(name, a->cb, a->a1, a->a2, a->a3, a->a4, a->a5, a->a6, a->a7)                                                \
    static void t_##name(VkCommandBuffer cb, T1 a1, T2 a2, T3 a3, T4 a4, T5 a5, T6 a6, T7 a7)    \
    {                                                                                                                  \
        A_##name *a = take(cb, sizeof(A_##name), true);                                                                \
        if (!a)                                                                                                        \
            { FN(name)(cb, a1, a2, a3, a4, a5, a6, a7); return; }                                                           \
        memset(a, 0, sizeof *a);                                                                                       \
        a->cb = cb, a->a1 = a1, a->a2 = a2, a->a3 = a3, a->a4 = a4, a->a5 = a5, a->a6 = a6, a->a7 = a7;                \
        give(VKG_##name, x_##name, a, sizeof *a);                                                                      \
    }

V4(vkCmdDraw, uint32_t, uint32_t, uint32_t, uint32_t)
V5(vkCmdDrawIndexed, uint32_t, uint32_t, uint32_t, int32_t, uint32_t)
V4(vkCmdDrawIndirect, VkBuffer, VkDeviceSize, uint32_t, uint32_t)
V4(vkCmdDrawIndexedIndirect, VkBuffer, VkDeviceSize, uint32_t, uint32_t)
V6(vkCmdDrawIndirectCount, VkBuffer, VkDeviceSize, VkBuffer, VkDeviceSize, uint32_t, uint32_t)
V6(vkCmdDrawIndexedIndirectCount, VkBuffer, VkDeviceSize, VkBuffer, VkDeviceSize, uint32_t, uint32_t)
V3(vkCmdDispatch, uint32_t, uint32_t, uint32_t)
V2(vkCmdDispatchIndirect, VkBuffer, VkDeviceSize)
V3(vkCmdBindIndexBuffer, VkBuffer, VkDeviceSize, VkIndexType)
V4(vkCmdFillBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, uint32_t)
V0(vkCmdEndRendering)
V3(vkCmdWriteTimestamp, VkPipelineStageFlagBits, VkQueryPool, uint32_t)
V3(vkCmdBeginQuery, VkQueryPool, uint32_t, VkQueryControlFlags)
V2(vkCmdEndQuery, VkQueryPool, uint32_t)
V3(vkCmdResetQueryPool, VkQueryPool, uint32_t, uint32_t)
V7(vkCmdCopyQueryPoolResults, VkQueryPool, uint32_t, uint32_t, VkBuffer, VkDeviceSize, VkDeviceSize, VkQueryResultFlags)

/** @brief nvn_rec_seg_rebase_query: moves a segment's query indices on pool by base (the query calls above). */
void nvn_rec_seg_rebase_query(nvn_rec_seg *s, VkQueryPool pool, uint32_t base)
{
    if (!base || !pool)
        return;
    for (size_t at = 0; at < s->len;) {
        seg_hdr *h = (seg_hdr *)(s->buf + at);
        if (h->id == VKG_vkCmdBeginQuery) {
            A_vkCmdBeginQuery *a = (A_vkCmdBeginQuery *)(h + 1);
            if (a->a1 == pool)
                a->a2 += base;
        } else if (h->id == VKG_vkCmdEndQuery) {
            A_vkCmdEndQuery *a = (A_vkCmdEndQuery *)(h + 1);
            if (a->a1 == pool)
                a->a2 += base;
        } else if (h->id == VKG_vkCmdWriteTimestamp) {
            A_vkCmdWriteTimestamp *a = (A_vkCmdWriteTimestamp *)(h + 1);
            if (a->a2 == pool)
                a->a3 += base;
        }
        at += SEG_REC(h->n);
    }
}

V2(vkCmdSetStencilWriteMask, VkStencilFaceFlags, uint32_t)
V2(vkCmdSetStencilReference, VkStencilFaceFlags, uint32_t)
V2(vkCmdSetStencilCompareMask, VkStencilFaceFlags, uint32_t)
V5(vkCmdSetStencilOp, VkStencilFaceFlags, VkStencilOp, VkStencilOp, VkStencilOp, VkCompareOp)
V1(vkCmdSetStencilTestEnable, VkBool32)
V1(vkCmdSetRasterizerDiscardEnable, VkBool32)
V1(vkCmdSetLineWidth, float)
V1(vkCmdSetFrontFace, VkFrontFace)
V1(vkCmdSetDepthWriteEnable, VkBool32)
V1(vkCmdSetDepthTestEnable, VkBool32)
V1(vkCmdSetDepthCompareOp, VkCompareOp)
V2(vkCmdSetDepthBounds, float, float)
V1(vkCmdSetDepthBiasEnable, VkBool32)
V3(vkCmdSetDepthBias, float, float, float)
V1(vkCmdSetCullMode, VkCullModeFlags)
V1(vkCmdSetAlphaToCoverageEnableEXT, VkBool32)
V1(vkCmdSetDepthClampEnableEXT, VkBool32)

/* vkCmdBindPipeline: by value, and the graphics pipeline it binds is what a split draw's bind compares with. */
typedef struct {
    VkCommandBuffer cb;
    VkPipelineBindPoint at;
    VkPipeline p;
} A_vkCmdBindPipeline;
static void x_vkCmdBindPipeline(const void *p)
{
    const A_vkCmdBindPipeline *a = p;
    run_hash(VKG_vkCmdBindPipeline, a, sizeof *a);
    if (a->at == VK_PIPELINE_BIND_POINT_GRAPHICS)
        rec_gfx = a->p;
    FN(vkCmdBindPipeline)(a->cb, a->at, a->p);
}
static void t_vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint at, VkPipeline pl)
{
    A_vkCmdBindPipeline *a = take(cb, sizeof(A_vkCmdBindPipeline), true);
    if (!a) {
        /* made at once, after a drain when the recorder is busy: it sees nothing of this bind */
        if (at == VK_PIPELINE_BIND_POINT_GRAPHICS && nvn_rec_busy && producer())
            rec_gfx = NULL;
        FN(vkCmdBindPipeline)(cb, at, pl);
        return;
    }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->at = at, a->p = pl;
    give(VKG_vkCmdBindPipeline, x_vkCmdBindPipeline, a, sizeof *a);
}

/* Commands with pointers: the record is the arguments, then each array in order, its pointer zeroed in the copy. */

typedef struct {
    VkCommandBuffer cb;
    float c[4];
} A_vkCmdSetBlendConstants;
static void x_vkCmdSetBlendConstants(const void *p)
{
    const A_vkCmdSetBlendConstants *a = p;
    run_hash(VKG_vkCmdSetBlendConstants, a, sizeof *a);
    FN(vkCmdSetBlendConstants)(a->cb, a->c);
}
static void t_vkCmdSetBlendConstants(VkCommandBuffer cb, const float c[4])
{
    A_vkCmdSetBlendConstants *a = take(cb, sizeof *a, true);
    if (!a)
        { FN(vkCmdSetBlendConstants)(cb, c); return; }
    a->cb = cb;
    memcpy(a->c, c, sizeof a->c);
    give(VKG_vkCmdSetBlendConstants, x_vkCmdSetBlendConstants, a, sizeof *a);
}

typedef struct {
    VkCommandBuffer cb;
    VkPipelineLayout layout;
    VkShaderStageFlags stages;
    uint32_t off, size;
} A_vkCmdPushConstants;
static size_t e_vkCmdPushConstants(uint8_t *w, VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages,
                                   uint32_t off, uint32_t size, const void *data)
{
    uint8_t *s = w;
    A_vkCmdPushConstants *a = put(&w, &(A_vkCmdPushConstants){ 0 }, sizeof *a);
    a->cb = cb, a->layout = layout, a->stages = stages, a->off = off, a->size = size;
    put(&w, data, size);
    return (size_t)(w - s);
}
static void x_vkCmdPushConstants(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdPushConstants *a = get(&r, sizeof *a);
    const void *data = get(&r, a->size);
    if (R.check)
        run_hash(VKG_vkCmdPushConstants, R.chk,
                 e_vkCmdPushConstants(R.chk, a->cb, a->layout, a->stages, a->off, a->size, data));
    FN(vkCmdPushConstants)(a->cb, a->layout, a->stages, a->off, a->size, data);
}
static void t_vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout layout,
                                                       VkShaderStageFlags stages, uint32_t off, uint32_t size,
                                                       const void *data)
{
    uint8_t *w = take(cb, sizeof(A_vkCmdPushConstants) + A8(size), true);
    if (!w)
        { FN(vkCmdPushConstants)(cb, layout, stages, off, size, data); return; }
    give(VKG_vkCmdPushConstants, x_vkCmdPushConstants, w,
         e_vkCmdPushConstants(w, cb, layout, stages, off, size, data));
}

typedef struct {
    VkCommandBuffer cb;
    VkPipelineStageFlags src, dst;
    VkDependencyFlags dep;
    uint32_t nm, nb, ni;
} A_vkCmdPipelineBarrier;
static size_t e_vkCmdPipelineBarrier(uint8_t *w, VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                                     VkDependencyFlags dep, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                                     const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
    uint8_t *s = w;
    A_vkCmdPipelineBarrier *a = put(&w, &(A_vkCmdPipelineBarrier){ 0 }, sizeof *a);
    a->cb = cb, a->src = src, a->dst = dst, a->dep = dep, a->nm = nm, a->nb = nb, a->ni = ni;
    canon(put(&w, m, nm * sizeof *m), nm, sizeof *m, TAIL(VkMemoryBarrier, dstAccessMask));
    canon(put(&w, b, nb * sizeof *b), nb, sizeof *b, TAIL(VkBufferMemoryBarrier, size));
    canon(put(&w, i, ni * sizeof *i), ni, sizeof *i, TAIL(VkImageMemoryBarrier, subresourceRange));
    return (size_t)(w - s);
}
static void x_vkCmdPipelineBarrier(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdPipelineBarrier *a = get(&r, sizeof *a);
    const VkMemoryBarrier *m = get(&r, a->nm * sizeof *m);
    const VkBufferMemoryBarrier *b = get(&r, a->nb * sizeof *b);
    const VkImageMemoryBarrier *i = get(&r, a->ni * sizeof *i);
    if (R.check)
        run_hash(VKG_vkCmdPipelineBarrier, R.chk,
                 e_vkCmdPipelineBarrier(R.chk, a->cb, a->src, a->dst, a->dep, a->nm, m, a->nb, b, a->ni, i));
    FN(vkCmdPipelineBarrier)(a->cb, a->src, a->dst, a->dep, a->nm, a->nm ? m : NULL, a->nb, a->nb ? b : NULL, a->ni,
                             a->ni ? i : NULL);
}
static void t_vkCmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags src,
                                                         VkPipelineStageFlags dst, VkDependencyFlags dep, uint32_t nm,
                                                         const VkMemoryBarrier *m, uint32_t nb,
                                                         const VkBufferMemoryBarrier *b, uint32_t ni,
                                                         const VkImageMemoryBarrier *i)
{
    bool ok = no_next(m, nm, sizeof *m) && no_next(b, nb, sizeof *b) && no_next(i, ni, sizeof *i);
    uint8_t *w = take(cb, sizeof(A_vkCmdPipelineBarrier) + A8(nm * sizeof *m) + A8(nb * sizeof *b) + A8(ni * sizeof *i), ok);
    if (!w)
        { FN(vkCmdPipelineBarrier)(cb, src, dst, dep, nm, m, nb, b, ni, i); return; }
    give(VKG_vkCmdPipelineBarrier, x_vkCmdPipelineBarrier, w,
         e_vkCmdPipelineBarrier(w, cb, src, dst, dep, nm, m, nb, b, ni, i));
}

typedef struct {
    VkCommandBuffer cb;
    VkPipelineBindPoint at;
    VkPipelineLayout layout;
    uint32_t first, n, nd;
} A_vkCmdBindDescriptorSets;
static size_t e_vkCmdBindDescriptorSets(uint8_t *w, VkCommandBuffer cb, VkPipelineBindPoint at, VkPipelineLayout layout,
                                        uint32_t first, uint32_t n, const VkDescriptorSet *sets, uint32_t nd,
                                        const uint32_t *dyn)
{
    uint8_t *s = w;
    A_vkCmdBindDescriptorSets *a = put(&w, &(A_vkCmdBindDescriptorSets){ 0 }, sizeof *a);
    a->cb = cb, a->at = at, a->layout = layout, a->first = first, a->n = n, a->nd = nd;
    put(&w, sets, n * sizeof *sets);
    put(&w, dyn, nd * sizeof *dyn);
    return (size_t)(w - s);
}
/** @brief The real set of a virtual one (V), or s itself. */
static inline VkDescriptorSet vset_real(VkDescriptorSet s)
{
    uint64_t v = vset_bits(s);
    if ((v & 0xffff000000000000ull) != VSET_TAG)
        return s;
    return v & VSET_LOCAL ? rec_seg->map[(uint32_t)v] : V.map[v & (VSET_CAP - 1u)];
}

/** @brief sets with each virtual set swapped for its real one, in tmp (of 16) when any is; else sets. */
static const VkDescriptorSet *vset_reals(const VkDescriptorSet *sets, uint32_t n, VkDescriptorSet *tmp)
{
    if (n > 16)
        return sets;
    bool any = false;
    for (uint32_t i = 0; i < n; i++)
        any |= (vset_bits(sets[i]) & 0xffff000000000000ull) == VSET_TAG;
    if (!any)
        return sets;
    for (uint32_t i = 0; i < n; i++)
        tmp[i] = vset_real(sets[i]);
    return tmp;
}

static void x_vkCmdBindDescriptorSets(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdBindDescriptorSets *a = get(&r, sizeof *a);
    const VkDescriptorSet *sets = get(&r, a->n * sizeof *sets);
    const uint32_t *dyn = get(&r, a->nd * sizeof *dyn);
    if (R.check)
        run_hash(VKG_vkCmdBindDescriptorSets, R.chk,
                 e_vkCmdBindDescriptorSets(R.chk, a->cb, a->at, a->layout, a->first, a->n, sets, a->nd, dyn));
    VkDescriptorSet tmp[16];
    FN(vkCmdBindDescriptorSets)(a->cb, a->at, a->layout, a->first, a->n, vset_reals(sets, a->n, tmp), a->nd,
                                a->nd ? dyn : NULL);
}
static void t_vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint at,
                                                            VkPipelineLayout layout, uint32_t first, uint32_t n,
                                                            const VkDescriptorSet *sets, uint32_t nd,
                                                            const uint32_t *dyn)
{
    uint8_t *w = take(cb, sizeof(A_vkCmdBindDescriptorSets) + A8(n * sizeof *sets) + A8(nd * sizeof *dyn), true);
    if (!w) {
        /* made at once after a drain (take drained): the map holds every virtual set handed on before */
        VkDescriptorSet tmp[16];
        FN(vkCmdBindDescriptorSets)(cb, at, layout, first, n, vset_reals(sets, n, tmp), nd, dyn);
        return;
    }
    give(VKG_vkCmdBindDescriptorSets, x_vkCmdBindDescriptorSets, w,
         e_vkCmdBindDescriptorSets(w, cb, at, layout, first, n, sets, nd, dyn));
}

typedef struct {
    VkCommandBuffer cb;
    uint32_t first, n;
    bool has_off;
} A_vkCmdBindVertexBuffers;
static size_t e_vkCmdBindVertexBuffers(uint8_t *w, VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *bufs,
                                       const VkDeviceSize *offs)
{
    uint8_t *s = w;
    A_vkCmdBindVertexBuffers *a = put(&w, &(A_vkCmdBindVertexBuffers){ 0 }, sizeof *a);
    a->cb = cb, a->first = first, a->n = n;
    put(&w, bufs, n * sizeof *bufs);
    put(&w, offs, n * sizeof *offs);
    return (size_t)(w - s);
}
static void x_vkCmdBindVertexBuffers(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdBindVertexBuffers *a = get(&r, sizeof *a);
    const VkBuffer *bufs = get(&r, a->n * sizeof *bufs);
    const VkDeviceSize *offs = get(&r, a->n * sizeof *offs);
    if (R.check)
        run_hash(VKG_vkCmdBindVertexBuffers, R.chk, e_vkCmdBindVertexBuffers(R.chk, a->cb, a->first, a->n, bufs, offs));
    FN(vkCmdBindVertexBuffers)(a->cb, a->first, a->n, bufs, offs);
}
static void t_vkCmdBindVertexBuffers(VkCommandBuffer cb, uint32_t first, uint32_t n,
                                                           const VkBuffer *bufs, const VkDeviceSize *offs)
{
    uint8_t *w = take(cb, sizeof(A_vkCmdBindVertexBuffers) + A8(n * sizeof *bufs) + A8(n * sizeof *offs), true);
    if (!w)
        { FN(vkCmdBindVertexBuffers)(cb, first, n, bufs, offs); return; }
    give(VKG_vkCmdBindVertexBuffers, x_vkCmdBindVertexBuffers, w, e_vkCmdBindVertexBuffers(w, cb, first, n, bufs, offs));
}

typedef struct {
    VkCommandBuffer cb;
    uint32_t first, n;
} A_viewports;
#define VIEWPORTS(name, T, FIRST, offset)                                                                              \
    static size_t e_##name(uint8_t *w, VkCommandBuffer cb, uint32_t first, uint32_t n, const T *v)                     \
    {                                                                                                                  \
        uint8_t *s = w;                                                                                                \
        A_viewports *a = put(&w, &(A_viewports){ 0 }, sizeof *a);                                                      \
        a->cb = cb, a->first = first, a->n = n;                                                                        \
        put(&w, v, n * sizeof *v);                                                                                     \
        return (size_t)(w - s);                                                                                        \
    }                                                                                                                  \
    static void x_##name(const void *p)                                                                                \
    {                                                                                                                  \
        const uint8_t *r = p;                                                                                          \
        const A_viewports *a = get(&r, sizeof *a);                                                                     \
        const T *v = get(&r, a->n * sizeof *v);                                                                        \
        if (R.check)                                                                                                   \
            run_hash(VKG_##name, R.chk, e_##name(R.chk, a->cb, a->first, a->n, v));                                    \
        FN(name)(a->cb, FIRST(a->first) a->n, v);                                                                      \
    }                                                                                                                  \
    static void t_##name(VkCommandBuffer cb, FIRST(uint32_t first) uint32_t n, const T *v)                             \
    {                                                                                                                  \
        uint8_t *w = take(cb, sizeof(A_viewports) + A8(n * sizeof *v), true);                                          \
        if (!w)                                                                                                        \
            { FN(name)(cb, FIRST(first) n, v); return; }                                                               \
        give(VKG_##name, x_##name, w, e_##name(w, cb, offset, n, v));                                                  \
    }
#define WITH_FIRST(x) x,
#define NO_FIRST(x)
VIEWPORTS(vkCmdSetViewport, VkViewport, WITH_FIRST, first)
VIEWPORTS(vkCmdSetScissor, VkRect2D, WITH_FIRST, first)
VIEWPORTS(vkCmdSetViewportWithCount, VkViewport, NO_FIRST, 0)
VIEWPORTS(vkCmdSetScissorWithCount, VkRect2D, NO_FIRST, 0)
#undef WITH_FIRST
#undef NO_FIRST

typedef struct {
    VkCommandBuffer cb;
    VkBuffer src, dst;
    uint32_t n;
} A_vkCmdCopyBuffer;
static size_t e_vkCmdCopyBuffer(uint8_t *w, VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n,
                                const VkBufferCopy *c)
{
    uint8_t *s = w;
    A_vkCmdCopyBuffer *a = put(&w, &(A_vkCmdCopyBuffer){ 0 }, sizeof *a);
    a->cb = cb, a->src = src, a->dst = dst, a->n = n;
    put(&w, c, n * sizeof *c);
    return (size_t)(w - s);
}
static void x_vkCmdCopyBuffer(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdCopyBuffer *a = get(&r, sizeof *a);
    const VkBufferCopy *c = get(&r, a->n * sizeof *c);
    if (R.check)
        run_hash(VKG_vkCmdCopyBuffer, R.chk, e_vkCmdCopyBuffer(R.chk, a->cb, a->src, a->dst, a->n, c));
    FN(vkCmdCopyBuffer)(a->cb, a->src, a->dst, a->n, c);
}
static void t_vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n,
                                                    const VkBufferCopy *c)
{
    uint8_t *w = take(cb, sizeof(A_vkCmdCopyBuffer) + A8(n * sizeof *c), true);
    if (!w)
        { FN(vkCmdCopyBuffer)(cb, src, dst, n, c); return; }
    give(VKG_vkCmdCopyBuffer, x_vkCmdCopyBuffer, w, e_vkCmdCopyBuffer(w, cb, src, dst, n, c));
}

/** @brief Image to buffer and buffer to image copies: one image, its layout, one buffer, regions. */
typedef struct {
    VkCommandBuffer cb;
    VkImage img;
    VkBuffer buf;
    VkImageLayout layout;
    uint32_t n;
} A_bufimg;
static size_t e_bufimg(uint8_t *w, VkCommandBuffer cb, VkImage img, VkImageLayout layout, VkBuffer buf, uint32_t n,
                       const VkBufferImageCopy *c)
{
    uint8_t *s = w;
    A_bufimg *a = put(&w, &(A_bufimg){ 0 }, sizeof *a);
    a->cb = cb, a->img = img, a->layout = layout, a->buf = buf, a->n = n;
    put(&w, c, n * sizeof *c);
    return (size_t)(w - s);
}
static void x_vkCmdCopyImageToBuffer(const void *p)
{
    const uint8_t *r = p;
    const A_bufimg *a = get(&r, sizeof *a);
    const VkBufferImageCopy *c = get(&r, a->n * sizeof *c);
    if (R.check)
        run_hash(VKG_vkCmdCopyImageToBuffer, R.chk, e_bufimg(R.chk, a->cb, a->img, a->layout, a->buf, a->n, c));
    FN(vkCmdCopyImageToBuffer)(a->cb, a->img, a->layout, a->buf, a->n, c);
}
static void t_vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage img, VkImageLayout layout,
                                                           VkBuffer buf, uint32_t n, const VkBufferImageCopy *c)
{
    uint8_t *w = take(cb, sizeof(A_bufimg) + A8(n * sizeof *c), true);
    if (!w)
        { FN(vkCmdCopyImageToBuffer)(cb, img, layout, buf, n, c); return; }
    give(VKG_vkCmdCopyImageToBuffer, x_vkCmdCopyImageToBuffer, w, e_bufimg(w, cb, img, layout, buf, n, c));
}
static void x_vkCmdCopyBufferToImage(const void *p)
{
    const uint8_t *r = p;
    const A_bufimg *a = get(&r, sizeof *a);
    const VkBufferImageCopy *c = get(&r, a->n * sizeof *c);
    if (R.check)
        run_hash(VKG_vkCmdCopyBufferToImage, R.chk, e_bufimg(R.chk, a->cb, a->img, a->layout, a->buf, a->n, c));
    FN(vkCmdCopyBufferToImage)(a->cb, a->buf, a->img, a->layout, a->n, c);
}
static void t_vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer buf, VkImage img,
                                                           VkImageLayout layout, uint32_t n, const VkBufferImageCopy *c)
{
    uint8_t *w = take(cb, sizeof(A_bufimg) + A8(n * sizeof *c), true);
    if (!w)
        { FN(vkCmdCopyBufferToImage)(cb, buf, img, layout, n, c); return; }
    give(VKG_vkCmdCopyBufferToImage, x_vkCmdCopyBufferToImage, w, e_bufimg(w, cb, img, layout, buf, n, c));
}

/** @brief Image to image copies and blits: two images, their layouts, regions, and a blit's filter. */
typedef struct {
    VkCommandBuffer cb;
    VkImage src, dst;
    VkImageLayout sl, dl;
    uint32_t n;
    VkFilter filter;
} A_imgimg;
static size_t e_imgimg(uint8_t *w, VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl,
                       uint32_t n, const void *regions, size_t size, VkFilter filter)
{
    uint8_t *s = w;
    A_imgimg *a = put(&w, &(A_imgimg){ 0 }, sizeof *a);
    a->cb = cb, a->src = src, a->sl = sl, a->dst = dst, a->dl = dl, a->n = n, a->filter = filter;
    put(&w, regions, n * size);
    return (size_t)(w - s);
}
static void x_vkCmdCopyImage(const void *p)
{
    const uint8_t *r = p;
    const A_imgimg *a = get(&r, sizeof *a);
    const VkImageCopy *c = get(&r, a->n * sizeof *c);
    if (R.check)
        run_hash(VKG_vkCmdCopyImage, R.chk, e_imgimg(R.chk, a->cb, a->src, a->sl, a->dst, a->dl, a->n, c, sizeof *c, 0));
    FN(vkCmdCopyImage)(a->cb, a->src, a->sl, a->dst, a->dl, a->n, c);
}
static void t_vkCmdCopyImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst,
                                                   VkImageLayout dl, uint32_t n, const VkImageCopy *c)
{
    uint8_t *w = take(cb, sizeof(A_imgimg) + A8(n * sizeof *c), true);
    if (!w)
        { FN(vkCmdCopyImage)(cb, src, sl, dst, dl, n, c); return; }
    give(VKG_vkCmdCopyImage, x_vkCmdCopyImage, w, e_imgimg(w, cb, src, sl, dst, dl, n, c, sizeof *c, 0));
}
static void x_vkCmdBlitImage(const void *p)
{
    const uint8_t *r = p;
    const A_imgimg *a = get(&r, sizeof *a);
    const VkImageBlit *c = get(&r, a->n * sizeof *c);
    if (R.check)
        run_hash(VKG_vkCmdBlitImage, R.chk,
                 e_imgimg(R.chk, a->cb, a->src, a->sl, a->dst, a->dl, a->n, c, sizeof *c, a->filter));
    FN(vkCmdBlitImage)(a->cb, a->src, a->sl, a->dst, a->dl, a->n, c, a->filter);
}
static void t_vkCmdBlitImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst,
                                                   VkImageLayout dl, uint32_t n, const VkImageBlit *c, VkFilter filter)
{
    uint8_t *w = take(cb, sizeof(A_imgimg) + A8(n * sizeof *c), true);
    if (!w)
        { FN(vkCmdBlitImage)(cb, src, sl, dst, dl, n, c, filter); return; }
    give(VKG_vkCmdBlitImage, x_vkCmdBlitImage, w, e_imgimg(w, cb, src, sl, dst, dl, n, c, sizeof *c, filter));
}

typedef struct {
    VkCommandBuffer cb;
    VkBuffer buf;
    VkDeviceSize off, size;
} A_vkCmdUpdateBuffer;
static size_t e_vkCmdUpdateBuffer(uint8_t *w, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkDeviceSize size,
                                  const void *data)
{
    uint8_t *s = w;
    A_vkCmdUpdateBuffer *a = put(&w, &(A_vkCmdUpdateBuffer){ 0 }, sizeof *a);
    a->cb = cb, a->buf = buf, a->off = off, a->size = size;
    put(&w, data, (size_t)size);
    return (size_t)(w - s);
}
static void x_vkCmdUpdateBuffer(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdUpdateBuffer *a = get(&r, sizeof *a);
    const void *data = get(&r, (size_t)a->size);
    if (R.check)
        run_hash(VKG_vkCmdUpdateBuffer, R.chk, e_vkCmdUpdateBuffer(R.chk, a->cb, a->buf, a->off, a->size, data));
    FN(vkCmdUpdateBuffer)(a->cb, a->buf, a->off, a->size, data);
}
static void t_vkCmdUpdateBuffer(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off,
                                                      VkDeviceSize size, const void *data)
{
    uint8_t *w = take(cb, sizeof(A_vkCmdUpdateBuffer) + A8(size), true);
    if (!w)
        { FN(vkCmdUpdateBuffer)(cb, buf, off, size, data); return; }
    give(VKG_vkCmdUpdateBuffer, x_vkCmdUpdateBuffer, w, e_vkCmdUpdateBuffer(w, cb, buf, off, size, data));
}

/** @brief Color and depth-stencil image clears: the image, its layout, the value (16 or 8 bytes) and the ranges. */
typedef struct {
    VkCommandBuffer cb;
    VkImage img;
    VkImageLayout layout;
    uint32_t n;
    uint8_t value[16];
} A_clearimg;
static size_t e_clearimg(uint8_t *w, VkCommandBuffer cb, VkImage img, VkImageLayout layout, const void *value,
                         size_t vsize, uint32_t n, const VkImageSubresourceRange *ranges)
{
    uint8_t *s = w;
    A_clearimg *a = put(&w, &(A_clearimg){ 0 }, sizeof *a);
    a->cb = cb, a->img = img, a->layout = layout, a->n = n;
    memcpy(a->value, value, vsize);
    put(&w, ranges, n * sizeof *ranges);
    return (size_t)(w - s);
}
static void x_vkCmdClearColorImage(const void *p)
{
    const uint8_t *r = p;
    const A_clearimg *a = get(&r, sizeof *a);
    const VkImageSubresourceRange *ranges = get(&r, a->n * sizeof *ranges);
    VkClearColorValue v;
    memcpy(&v, a->value, sizeof v);
    if (R.check)
        run_hash(VKG_vkCmdClearColorImage, R.chk, e_clearimg(R.chk, a->cb, a->img, a->layout, &v, sizeof v, a->n, ranges));
    FN(vkCmdClearColorImage)(a->cb, a->img, a->layout, &v, a->n, ranges);
}
static void t_vkCmdClearColorImage(VkCommandBuffer cb, VkImage img, VkImageLayout layout,
                                                         const VkClearColorValue *v, uint32_t n,
                                                         const VkImageSubresourceRange *ranges)
{
    uint8_t *w = take(cb, sizeof(A_clearimg) + A8(n * sizeof *ranges), true);
    if (!w)
        { FN(vkCmdClearColorImage)(cb, img, layout, v, n, ranges); return; }
    give(VKG_vkCmdClearColorImage, x_vkCmdClearColorImage, w, e_clearimg(w, cb, img, layout, v, sizeof *v, n, ranges));
}
static void x_vkCmdClearDepthStencilImage(const void *p)
{
    const uint8_t *r = p;
    const A_clearimg *a = get(&r, sizeof *a);
    const VkImageSubresourceRange *ranges = get(&r, a->n * sizeof *ranges);
    VkClearDepthStencilValue v;
    memcpy(&v, a->value, sizeof v);
    if (R.check)
        run_hash(VKG_vkCmdClearDepthStencilImage, R.chk,
                 e_clearimg(R.chk, a->cb, a->img, a->layout, &v, sizeof v, a->n, ranges));
    FN(vkCmdClearDepthStencilImage)(a->cb, a->img, a->layout, &v, a->n, ranges);
}
static void t_vkCmdClearDepthStencilImage(VkCommandBuffer cb, VkImage img, VkImageLayout layout,
                                                                const VkClearDepthStencilValue *v, uint32_t n,
                                                                const VkImageSubresourceRange *ranges)
{
    uint8_t *w = take(cb, sizeof(A_clearimg) + A8(n * sizeof *ranges), true);
    if (!w)
        { FN(vkCmdClearDepthStencilImage)(cb, img, layout, v, n, ranges); return; }
    give(VKG_vkCmdClearDepthStencilImage, x_vkCmdClearDepthStencilImage, w,
         e_clearimg(w, cb, img, layout, v, sizeof *v, n, ranges));
}

typedef struct {
    VkCommandBuffer cb;
    uint32_t na, nr;
} A_vkCmdClearAttachments;
static size_t e_vkCmdClearAttachments(uint8_t *w, VkCommandBuffer cb, uint32_t na, const VkClearAttachment *att,
                                      uint32_t nr, const VkClearRect *rects)
{
    uint8_t *s = w;
    A_vkCmdClearAttachments *a = put(&w, &(A_vkCmdClearAttachments){ 0 }, sizeof *a);
    a->cb = cb, a->na = na, a->nr = nr;
    put(&w, att, na * sizeof *att);
    put(&w, rects, nr * sizeof *rects);
    return (size_t)(w - s);
}
static void x_vkCmdClearAttachments(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdClearAttachments *a = get(&r, sizeof *a);
    const VkClearAttachment *att = get(&r, a->na * sizeof *att);
    const VkClearRect *rects = get(&r, a->nr * sizeof *rects);
    if (R.check)
        run_hash(VKG_vkCmdClearAttachments, R.chk, e_vkCmdClearAttachments(R.chk, a->cb, a->na, att, a->nr, rects));
    FN(vkCmdClearAttachments)(a->cb, a->na, att, a->nr, rects);
}
static void t_vkCmdClearAttachments(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *att,
                                                          uint32_t nr, const VkClearRect *rects)
{
    uint8_t *w = take(cb, sizeof(A_vkCmdClearAttachments) + A8(na * sizeof *att) + A8(nr * sizeof *rects), true);
    if (!w)
        { FN(vkCmdClearAttachments)(cb, na, att, nr, rects); return; }
    give(VKG_vkCmdClearAttachments, x_vkCmdClearAttachments, w, e_vkCmdClearAttachments(w, cb, na, att, nr, rects));
}

/** @brief vkCmdBeginRendering: the info (its pointers zeroed), whether it has depth and stencil, the attachments. */
typedef struct {
    VkCommandBuffer cb;
    VkRenderingInfo ri;
    bool depth, stencil;
} A_vkCmdBeginRendering;
static size_t e_vkCmdBeginRendering(uint8_t *w, VkCommandBuffer cb, const VkRenderingInfo *ri)
{
    uint8_t *s = w;
    A_vkCmdBeginRendering *a = put(&w, &(A_vkCmdBeginRendering){ 0 }, sizeof *a);
    a->cb = cb;
    a->ri = *ri;
    canon(&a->ri, 1, sizeof a->ri, 0);
    a->ri.pColorAttachments = NULL;
    a->ri.pDepthAttachment = NULL;
    a->ri.pStencilAttachment = NULL;
    a->depth = ri->pDepthAttachment != NULL;
    a->stencil = ri->pStencilAttachment != NULL;
    const size_t tail = TAIL(VkRenderingAttachmentInfo, clearValue);
    canon(put(&w, ri->pColorAttachments, ri->colorAttachmentCount * sizeof *ri->pColorAttachments),
          ri->colorAttachmentCount, sizeof *ri->pColorAttachments, tail);
    if (a->depth)
        canon(put(&w, ri->pDepthAttachment, sizeof *ri->pDepthAttachment), 1, sizeof *ri->pDepthAttachment, tail);
    if (a->stencil)
        canon(put(&w, ri->pStencilAttachment, sizeof *ri->pStencilAttachment), 1, sizeof *ri->pStencilAttachment, tail);
    return (size_t)(w - s);
}
static void x_vkCmdBeginRendering(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdBeginRendering *a = get(&r, sizeof *a);
    VkRenderingInfo ri = a->ri;
    ri.pColorAttachments = get(&r, ri.colorAttachmentCount * sizeof *ri.pColorAttachments);
    if (!ri.colorAttachmentCount)
        ri.pColorAttachments = NULL;
    if (a->depth)
        ri.pDepthAttachment = get(&r, sizeof *ri.pDepthAttachment);
    if (a->stencil)
        ri.pStencilAttachment = get(&r, sizeof *ri.pStencilAttachment);
    if (R.check)
        run_hash(VKG_vkCmdBeginRendering, R.chk, e_vkCmdBeginRendering(R.chk, a->cb, &ri));
    FN(vkCmdBeginRendering)(a->cb, &ri);
}
static void t_vkCmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo *ri)
{
    bool ok = !ri->pNext && no_next(ri->pColorAttachments, ri->colorAttachmentCount, sizeof *ri->pColorAttachments) &&
              no_next(ri->pDepthAttachment, ri->pDepthAttachment ? 1 : 0, sizeof *ri->pDepthAttachment) &&
              no_next(ri->pStencilAttachment, ri->pStencilAttachment ? 1 : 0, sizeof *ri->pStencilAttachment);
    uint8_t *w = take(cb, sizeof(A_vkCmdBeginRendering) + (ri->colorAttachmentCount + 2) * A8(sizeof(VkRenderingAttachmentInfo)), ok);
    if (!w)
        { FN(vkCmdBeginRendering)(cb, ri); return; }
    give(VKG_vkCmdBeginRendering, x_vkCmdBeginRendering, w, e_vkCmdBeginRendering(w, cb, ri));
}

/**
 * @brief vkUpdateDescriptorSets: the writes (their pointers zeroed), then each write's image, buffer or texel buffer
 * infos in order. Copies between sets, pNext chains and other descriptor types are made at once after a drain.
 */
typedef struct {
    VkDevice dev;
    uint32_t n;
} A_update;
/** @brief Which array of a write of type t is read: 1 images, 2 buffers, 3 texel buffer views, 0 none known. */
static int write_kind(VkDescriptorType t)
{
    switch (t) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        return 1;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
        return 2;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        return 3;
    default:
        return 0;
    }
}
static size_t info_size(int kind)
{
    return kind == 1 ? sizeof(VkDescriptorImageInfo) : kind == 2 ? sizeof(VkDescriptorBufferInfo) : sizeof(VkBufferView);
}
static const void *info_of(const VkWriteDescriptorSet *w, int kind)
{
    return kind == 1 ? (const void *)w->pImageInfo : kind == 2 ? (const void *)w->pBufferInfo : (const void *)w->pTexelBufferView;
}
static size_t e_update(uint8_t *w, VkDevice dev, uint32_t n, const VkWriteDescriptorSet *wr)
{
    uint8_t *s = w;
    A_update *a = put(&w, &(A_update){ 0 }, sizeof *a);
    a->dev = dev, a->n = n;
    VkWriteDescriptorSet *c = put(&w, wr, n * sizeof *wr);
    canon(c, n, sizeof *c, 0);
    for (uint32_t i = 0; i < n; i++) {
        c[i].pImageInfo = NULL;
        c[i].pBufferInfo = NULL;
        c[i].pTexelBufferView = NULL;
        int k = write_kind(wr[i].descriptorType);
        put(&w, info_of(&wr[i], k), wr[i].descriptorCount * info_size(k));
    }
    return (size_t)(w - s);
}
static void x_update(const void *p)
{
    const uint8_t *r = p;
    const A_update *a = get(&r, sizeof *a);
    const VkWriteDescriptorSet *c = get(&r, a->n * sizeof *c);
    VkWriteDescriptorSet wr[64];
    uint32_t n = a->n <= 64 ? a->n : 64;
    for (uint32_t i = 0; i < n; i++) {
        wr[i] = c[i];
        int k = write_kind(c[i].descriptorType);
        const void *info = get(&r, c[i].descriptorCount * info_size(k));
        if (k == 1)
            wr[i].pImageInfo = info;
        else if (k == 2)
            wr[i].pBufferInfo = info;
        else
            wr[i].pTexelBufferView = info;
    }
    if (R.check)
        run_hash(VKG_vkUpdateDescriptorSets, R.chk, e_update(R.chk, a->dev, n, wr));
    FN(vkUpdateDescriptorSets)(a->dev, n, wr, 0, NULL);
}
/* A virgin pool bind writes descriptors at this exact point in serial replay.
 * Encode into the private segment, never at its beginning in the main ring.
 * The pool lock is still held and all references are copied. */
bool nvn_rec_insert_pool(nvn_rec_seg *s, uint32_t n, const VkWriteDescriptorSet *wr)
{
    if (!s->calls || s->pool_at > s->len || !R.ring_on)
        return false;
    size_t size = A8(sizeof(A_update)) + A8(n * sizeof *wr);
    for (uint32_t i = 0; i < n; i++)
        size += A8(wr[i].descriptorCount * sizeof(VkDescriptorBufferInfo));
    if (size > RECORD_MAX)
        return false;
    (void)seg_take(s, s->cb, size, true);
    if (s->failed)
        return false;
    uint8_t *p = s->buf + s->pool_at;
    memmove(p + SEG_REC(size), p, s->len - s->pool_at);
    seg_hdr *h = (void *)p;
    h->run = x_update;
    h->id = VKG_vkUpdateDescriptorSets;
    h->n = (uint32_t)e_update((uint8_t *)(h + 1), g.dev, n, wr);
    s->len += SEG_REC(size);
    s->calls++;
    return true;
}

static void t_update(VkDevice dev, uint32_t n, const VkWriteDescriptorSet *wr, uint32_t nc, const VkCopyDescriptorSet *cp)
{
    bool ok = !nc && n <= 64 && no_next(wr, n, sizeof *wr);
    size_t size = sizeof(A_update) + A8(n * sizeof *wr);
    for (uint32_t i = 0; i < n && ok; i++) {
        int k = write_kind(wr[i].descriptorType);
        ok = k != 0;
        size += A8(wr[i].descriptorCount * info_size(k));
    }
    uint8_t *w = take_record(R.cb, size, ok);
    if (!w) {
        FN(vkUpdateDescriptorSets)(dev, n, wr, nc, cp);
        return;
    }
    give(VKG_vkUpdateDescriptorSets, x_update, w, e_update(w, dev, n, wr));
}

/* ---- vkDestroyImageView in order with the calls (RELIFT_NVN_LEAN): the recorder destroys the view after every call
 * handed to it before, as the drain before an at-once destroy made sure; the replay no longer waits for the ring. ---- */

typedef struct {
    VkDevice dev;
    VkImageView view;
} A_destroy_view;

static void x_destroy_view(const void *p)
{
    const A_destroy_view *a = p;
    run_hash(VKG_vkDestroyImageView, a, sizeof *a);
    FN(vkDestroyImageView)(a->dev, a->view, NULL);
}

static void t_destroy_view(VkDevice dev, VkImageView view, const VkAllocationCallbacks *alloc)
{
    if (!alloc && nvn_lean_on() && __atomic_load_n(&nvn_rec_busy, __ATOMIC_RELAXED) && producer() && R.ring_on) {
        A_destroy_view *a = take_record(R.cb, sizeof *a, true);
        if (a) {
            a->dev = dev;
            a->view = view;
            give(VKG_vkDestroyImageView, x_destroy_view, a, sizeof *a);
            return;
        }
    }
    nvn_rec_sync_call(VKG_vkDestroyImageView);
    FN(vkDestroyImageView)(dev, view, alloc);
}

/* ---- Per-draw descriptor sets made on the recorder (V above). ---- */

typedef struct {
    uint32_t slot, n, id;
    /** @brief id indexes the map of the segment being made (rec_seg), not the batch's. */
    uint32_t local;
    VkDescriptorSetLayout layouts[2];
} A_sets;

/** @brief Expand the compact stream only at the Vulkan call, never on a cache hit. */
static void update_buffers(VkDevice dev, const VkDescriptorSet sets[2], uint32_t n, const nvn_buffer_write *writes)
{
    VkWriteDescriptorSet wr[NVN_DRAW_WRITES];
    for (uint32_t i = 0; i < n; i++) {
        const nvn_buffer_write *w = &writes[i];
        wr[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        .dstSet = sets[w->set], .dstBinding = w->binding, .dstArrayElement = w->element,
                                        .descriptorCount = 1, .pBufferInfo = &w->info,
                                        .descriptorType = w->storage ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                                                    : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER };
    }
    if (n)
        FN(vkUpdateDescriptorSets)(dev, n, wr, 0, NULL);
}

typedef struct {
    VkDevice dev;
    VkDescriptorSet sets[2];
    uint32_t n, pad;
} A_buffers;

static void x_buffers(const void *p)
{
    const uint8_t *r = p;
    const A_buffers *a = get(&r, sizeof *a);
    const nvn_buffer_write *writes = get(&r, a->n * sizeof *writes);
    run_hash_impl(VKG_vkUpdateDescriptorSets, p, (size_t)(r - (const uint8_t *)p), true);
    update_buffers(a->dev, a->sets, a->n, writes);
}

void nvn_rec_buffers(VkDevice dev, const VkDescriptorSet sets[2], uint32_t n, const nvn_buffer_write *writes)
{
    nvn_vk_note_call(VKG_vkUpdateDescriptorSets);
    size_t size = A8(sizeof(A_buffers)) + A8(n * sizeof *writes);
    uint8_t *w = take_record(R.cb, size, true);
    if (!w) {
        update_buffers(dev, sets, n, writes);
        return;
    }
    uint8_t *p = w;
    put(&w, &(A_buffers){ dev, { sets[0], sets[1] }, n, 0 }, sizeof(A_buffers));
    put(&w, writes, n * sizeof *writes);
    give(VKG_vkUpdateDescriptorSets, x_buffers, p, size);
}

/** @brief The recorder: a pool of the slot with room, made when none is left. */
static bool vset_alloc(uint32_t slot, const VkDescriptorSetLayout layouts[2], VkDescriptorSet out[2])
{
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorSetCount = 2,
                                       .pSetLayouts = layouts };
    for (;;) {
        uint32_t c = V.pools[slot].cur;
        if (c >= VSET_POOLS)
            return false;
        if (c == V.pools[slot].n) {
            if (!nvn_draw_set_pool_new(&V.pools[slot].p[c]))
                return false;
            V.pools[slot].n++;
            __atomic_fetch_add(&V.pools_made, 1, __ATOMIC_RELAXED);
        }
        ai.descriptorPool = V.pools[slot].p[c];
        if (FN(vkAllocateDescriptorSets)(g.dev, &ai, out) == VK_SUCCESS)
            return true;
        V.pools[slot].cur++;
    }
}

static void x_sets(const void *p)
{
    const uint8_t *r = p;
    const A_sets *a = get(&r, sizeof *a);
    const nvn_buffer_write *writes = get(&r, a->n * sizeof *writes);
    VkDescriptorSet s[2];
    VkDescriptorSet *map = a->local ? rec_seg->map : V.map;
    uint32_t id = a->id;
    if (!vset_alloc(a->slot, a->layouts, s)) {
        if (!__atomic_exchange_n(&V.failed, 1, __ATOMIC_RELEASE))
            rl_log(RL_LOG_ERROR, "nvn", "the recorder could not allocate a draw's descriptor sets (%u pools)",
                   V.pools[a->slot].n);
        map[id] = map[id + 1] = NULL;
        return;
    }
    map[id] = s[0];
    map[id + 1] = s[1];
    run_hash(VKG_vkAllocateDescriptorSets, p, (size_t)(r - (const uint8_t *)p));
    update_buffers(g.dev, s, a->n, writes);
}


int nvn_rec_sets(uint32_t slot, const VkDescriptorSetLayout layouts[2], uint32_t n, const nvn_buffer_write *writes,
                 VkDescriptorSet out[2])
{
    if (t_seg) {
        /* A segment's sets: ids local to the segment, whose real sets go in the segment's own map, so any number of
         * segments make sets at once and the recorder still allocates them in the order it makes the calls. */
        nvn_rec_seg *sg = t_seg;
        /* a segment is made only while the recorder records the batch (nvn_rec_seg_ready), so V.on holds */
        if (sg->nsets + 2 > sg->map_cap) {
            uint32_t cap = sg->map_cap ? sg->map_cap * 2 : 256;
            VkDescriptorSet *m = realloc(sg->map, cap * sizeof *m);
            if (!m) {
                /* the segment is not joined (the replay replays the range in place), so its sets are never bound */
                sg->failed = true;
                out[0] = out[1] = vset_handle(VSET_TAG | VSET_LOCAL);
                return NVN_REC_SETS_OK;
            }
            sg->map = m;
            sg->map_cap = cap;
        }
        size_t size = A8(sizeof(A_sets)) + A8(n * sizeof *writes);
        uint8_t *w = take_record(sg->cb, size, true);
        uint32_t id = sg->nsets;
        sg->nsets += 2;
        uint8_t *p = w;
        put(&w, &(A_sets){ slot, n, id, 1, { layouts[0], layouts[1] } }, sizeof(A_sets));
        put(&w, writes, n * sizeof *writes);
        give(VKG_vkAllocateDescriptorSets, x_sets, p, size);
        out[0] = vset_handle(VSET_TAG | VSET_LOCAL | id);
        out[1] = vset_handle(VSET_TAG | VSET_LOCAL | (id + 1));
        return NVN_REC_SETS_OK;
    }
    if (__atomic_load_n(&V.failed, __ATOMIC_ACQUIRE))
        return NVN_REC_SETS_FAILED;
    if (n > NVN_DRAW_WRITES || slot >= NVN_SLOTS)
        return NVN_REC_SETS_FAILED;
    size_t size = A8(sizeof(A_sets)) + A8(n * sizeof *writes);
    if (V.on && V.next + V.joined + 2 > VSET_CAP)
        return NVN_REC_SETS_FULL;
    uint8_t *w = V.on ? take_record(R.cb, size, true) : NULL;
    if (!w) {
        /* The recorder is not recording this batch, or took the record back (take drained the ring first): the sets
         * are made at once, from the same pools and with the same writes as the recorder makes them. */
        if (!vset_alloc(slot, layouts, out))
            return NVN_REC_SETS_FULL;
        update_buffers(g.dev, out, n, writes);
        return NVN_REC_SETS_OK;
    }
    uint32_t id = V.next;
    V.next += 2;
    V.made++;
    uint8_t *p = w;
    put(&w, &(A_sets){ slot, n, id, 0, { layouts[0], layouts[1] } }, sizeof(A_sets));
    put(&w, writes, n * sizeof *writes);
    give(VKG_vkAllocateDescriptorSets, x_sets, p, size);
    out[0] = vset_handle(VSET_TAG | id);
    out[1] = vset_handle(VSET_TAG | (id + 1));
    return NVN_REC_SETS_OK;
}


void nvn_rec_sets_test_forget(void)
{
    /* a test's stand-in pools are forgotten, not reset, so a later batch on a real device makes its own */
    memset(V.pools, 0, sizeof V.pools);
}

void nvn_rec_sets_reset(uint32_t slot)
{
    /* The slot's batch finished and was drained at its end (its submit drains), so the recorder is past every
     * record naming these pools; it only touches the pools of the batch being recorded, in another slot. */
    if (slot >= NVN_SLOTS)
        return;
    for (uint32_t i = 0; i < V.pools[slot].n && i <= V.pools[slot].cur; i++)
        FN(vkResetDescriptorPool)(g.dev, V.pools[slot].p[i], 0);
    V.pools[slot].cur = 0;
}

uint64_t nvn_rec_sets_made(void) { return V.made; }

/* ---- A draw's pipeline looked up, noted and bound on the recorder (RELIFT_NVN_SPLIT_PIPE). ---- */

static int pipe_failed;
/** @brief Draws whose pipeline the recorder looked up (the replay's count of records handed on). */
static uint64_t pipes_made;
#if defined(RL_NO_DEBUG_STUB)
void nvn_rec_split_pipe_test_mode(int on) { (void)on; }

bool nvn_rec_split_pipe_on(void) { return false; }
#else
static int pipe_force = -1;

void nvn_rec_split_pipe_test_mode(int on) { pipe_force = on; }

bool nvn_rec_split_pipe_on(void)
{
    if (pipe_force >= 0)
        return pipe_force > 0;
    static int cache = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_SPLIT_PIPE", &cache, &is_ab) > 0;
}
#endif

bool nvn_rec_pipe_failed(void) { return __atomic_load_n(&pipe_failed, __ATOMIC_ACQUIRE) != 0; }

/** @brief A draw's pipeline key in its packed form (nvn_pipe_pack): len bytes after the header. */
typedef struct {
    VkCommandBuffer cb;
    char keys[5][65];
    uint8_t has[5];
    uint32_t len;
    uint8_t pk[];
} A_pipe_packed;

static void x_pipe_packed(const void *p)
{
    const A_pipe_packed *a = p;
    run_hash(VKG_vkCreateGraphicsPipelines, a, sizeof *a + a->len);
    const char *keys[5];
    for (int i = 0; i < 5; i++)
        keys[i] = a->has[i] ? a->keys[i] : NULL;
    VkPipeline pl = nvn_pipe_graphics_packed(a->pk, a->len, keys);
    if (!pl) {
        if (!__atomic_exchange_n(&pipe_failed, 1, __ATOMIC_RELEASE))
            rl_log(RL_LOG_ERROR, "nvn", "the host driver cannot make a pipeline for a draw (vertex %s, fragment %s): %s",
                   a->has[0] ? a->keys[0] : "none", a->has[1] ? a->keys[1] : "none", nvn_pipe_why());
        return;
    }
#ifdef RL_CHECKS
    diff_pipe(pl, pl != rec_gfx);
#endif
    if (pl != rec_gfx) {
        rec_gfx = pl;
        FN(vkCmdBindPipeline)(a->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
    }
}

/** @brief RELIFT_NVN_LEAN=1 (dev, A/B): view destroys go to the recorder in order, a texture set may sit in either of two memo entries, and nvn_motion.c reads the frame generation setting once a present. */
bool nvn_lean_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_LEAN", &on, &is_ab) > 0;
}

uint32_t nvn_rec_pipe_key_bytes(const struct nvn_pipe_key *k)
{
    static _Thread_local uint8_t *pk;
    if (!pk && !(pk = malloc(sizeof *k)))
        return (uint32_t)sizeof *k;
    return nvn_pipe_pack(k, pk);
}

bool nvn_rec_bind_graphics(VkCommandBuffer cb, const struct nvn_pipe_key *k, const char *const keys[5])
{
    if (!__atomic_load_n(&nvn_rec_busy, __ATOMIC_RELAXED) || !producer() || !R.ring_on || cb != R.cb)
        return false;
    /* room for the whole key; the record is as long as the packed form */
    A_pipe_packed *a = take(cb, sizeof(A_pipe_packed) + sizeof *k, true);
    if (!a)
        return false;
    uint32_t len = nvn_pipe_pack(k, a->pk);
    a->cb = cb;
    for (int i = 0; i < 5; i++) {
        a->has[i] = keys[i] != NULL;
        if (keys[i])
            memcpy(a->keys[i], keys[i], 65);
        else
            memset(a->keys[i], 0, 65);
    }
    a->len = len;
    give(VKG_vkCreateGraphicsPipelines, x_pipe_packed, a, sizeof(A_pipe_packed) + len);
    nvn_stat_add(&pipes_made, 1);
    return true;
}

/* The extension commands the layer calls through g's own pointers. Their ids are numbers past VKG_COUNT. */
enum {
    X_BEGIN_COND = VKG_COUNT,
    X_END_COND,
    X_MESH,
    X_SRI,
    X_PALETTE,
    X_BIND_XFB,
    X_BEGIN_XFB,
    X_END_XFB,
    X_MESH_IND,
    X_MESH_IND_COUNT,
    X_MARKER,
    X_CHECKPOINT,
    X_XFB_BYTE_COUNT
};

/** @brief VkConditionalRenderingBeginInfoEXT. */
typedef struct {
    VkStructureType sType;
    const void *pNext;
    VkBuffer buffer;
    VkDeviceSize offset;
    uint32_t flags;
} cond_info;
typedef struct {
    VkCommandBuffer cb;
    cond_info ci;
} A_begin_cond;
static void x_begin_cond(const void *p)
{
    const A_begin_cond *a = p;
    run_hash(X_BEGIN_COND, a, sizeof *a);
    R.begin_cond(a->cb, &a->ci);
}
static void t_begin_cond(VkCommandBuffer cb, const void *info)
{
    const cond_info *ci = info;
    A_begin_cond *a = take(cb, sizeof *a, !ci->pNext);
    if (!a)
        { R.begin_cond(cb, info); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb;
    a->ci.sType = ci->sType, a->ci.buffer = ci->buffer, a->ci.offset = ci->offset, a->ci.flags = ci->flags;
    give(X_BEGIN_COND, x_begin_cond, a, sizeof *a);
}
typedef struct {
    VkCommandBuffer cb;
} A_cb;
static void x_end_cond(const void *p)
{
    const A_cb *a = p;
    run_hash(X_END_COND, a, sizeof *a);
    R.end_cond(a->cb);
}
static void t_end_cond(VkCommandBuffer cb)
{
    A_cb *a = take(cb, sizeof *a, true);
    if (!a)
        { R.end_cond(cb); return; }
    a->cb = cb;
    give(X_END_COND, x_end_cond, a, sizeof *a);
}
typedef struct {
    VkCommandBuffer cb;
    uint32_t x, y, z;
} A_mesh;
static void x_mesh(const void *p)
{
    const A_mesh *a = p;
    run_hash(X_MESH, a, sizeof *a);
    R.draw_mesh_tasks(a->cb, a->x, a->y, a->z);
}
static void t_draw_mesh_tasks(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    A_mesh *a = take(cb, sizeof *a, true);
    if (!a)
        { R.draw_mesh_tasks(cb, x, y, z); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->x = x, a->y = y, a->z = z;
    give(X_MESH, x_mesh, a, sizeof *a);
}
/** @brief vkCmdDrawMeshTasksIndirectEXT and its count form (buf2 and off2 the count's, unused without it). */
typedef struct {
    VkCommandBuffer cb;
    VkBuffer buf, buf2;
    VkDeviceSize off, off2;
    uint32_t max, stride;
} A_mesh_ind;
static void x_mesh_ind(const void *p)
{
    const A_mesh_ind *a = p;
    run_hash(X_MESH_IND, a, sizeof *a);
    R.draw_mesh_indirect(a->cb, a->buf, a->off, a->max, a->stride);
}
static void t_draw_mesh_indirect(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n, uint32_t stride)
{
    A_mesh_ind *a = take(cb, sizeof *a, true);
    if (!a)
        { R.draw_mesh_indirect(cb, buf, off, n, stride); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->buf = buf, a->off = off, a->max = n, a->stride = stride;
    give(X_MESH_IND, x_mesh_ind, a, sizeof *a);
}
static void x_mesh_ind_count(const void *p)
{
    const A_mesh_ind *a = p;
    run_hash(X_MESH_IND_COUNT, a, sizeof *a);
    R.draw_mesh_indirect_count(a->cb, a->buf, a->off, a->buf2, a->off2, a->max, a->stride);
}
static void t_draw_mesh_indirect_count(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkBuffer cbuf, VkDeviceSize coff,
                             uint32_t max, uint32_t stride)
{
    A_mesh_ind *a = take(cb, sizeof *a, true);
    if (!a)
        { R.draw_mesh_indirect_count(cb, buf, off, cbuf, coff, max, stride); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->buf = buf, a->off = off, a->buf2 = cbuf, a->off2 = coff, a->max = max, a->stride = stride;
    give(X_MESH_IND_COUNT, x_mesh_ind_count, a, sizeof *a);
}
typedef struct {
    VkCommandBuffer cb;
    VkImageView view;
    VkImageLayout layout;
} A_sri;
static void x_sri(const void *p)
{
    const A_sri *a = p;
    run_hash(X_SRI, a, sizeof *a);
    R.bind_shading_rate_image(a->cb, a->view, a->layout);
}
static void t_bind_shading_rate_image(VkCommandBuffer cb, VkImageView view, VkImageLayout layout)
{
    A_sri *a = take(cb, sizeof *a, true);
    if (!a)
        { R.bind_shading_rate_image(cb, view, layout); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->view = view, a->layout = layout;
    give(X_SRI, x_sri, a, sizeof *a);
}
/** @brief VkShadingRatePaletteNV. */
typedef struct {
    uint32_t count;
    const uint32_t *entries;
} palette;
typedef struct {
    VkCommandBuffer cb;
    uint32_t first, n;
} A_palette;
static size_t e_palette(uint8_t *w, VkCommandBuffer cb, uint32_t first, uint32_t n, const palette *pal)
{
    uint8_t *s = w;
    A_palette *a = put(&w, &(A_palette){ 0 }, sizeof *a);
    a->cb = cb, a->first = first, a->n = n;
    uint32_t counts[NVN_SHADING_VIEWPORTS];
    for (uint32_t i = 0; i < n; i++)
        counts[i] = pal[i].count;
    put(&w, counts, n * sizeof(uint32_t));
    for (uint32_t i = 0; i < n; i++)
        put(&w, pal[i].entries, pal[i].count * sizeof(uint32_t));
    return (size_t)(w - s);
}
static void x_palette(const void *p)
{
    const uint8_t *r = p;
    const A_palette *a = get(&r, sizeof *a);
    const uint32_t *counts = get(&r, a->n * sizeof(uint32_t));
    palette pal[NVN_SHADING_VIEWPORTS];
    uint32_t n = a->n < NVN_SHADING_VIEWPORTS ? a->n : NVN_SHADING_VIEWPORTS;
    for (uint32_t i = 0; i < n; i++) {
        pal[i].count = counts[i];
        pal[i].entries = get(&r, counts[i] * sizeof(uint32_t));
    }
    if (R.check)
        run_hash(X_PALETTE, R.chk, e_palette(R.chk, a->cb, a->first, n, pal));
    R.set_shading_rate_palette(a->cb, a->first, n, pal);
}
static void t_set_shading_rate_palette(VkCommandBuffer cb, uint32_t first, uint32_t n, const void *p)
{
    const palette *pal = p;
    size_t size = sizeof(A_palette) + A8(n * sizeof(uint32_t));
    for (uint32_t i = 0; i < n; i++)
        size += A8(pal[i].count * sizeof(uint32_t));
    uint8_t *w = take(cb, size, n <= NVN_SHADING_VIEWPORTS);
    if (!w)
        { R.set_shading_rate_palette(cb, first, n, p); return; }
    give(X_PALETTE, x_palette, w, e_palette(w, cb, first, n, pal));
}
/** @brief The transform feedback commands: first, n, and up to three arrays of n (each may be NULL). */
typedef struct {
    VkCommandBuffer cb;
    uint32_t first, n;
    bool has[3];
} A_xfb;
static size_t e_xfb(uint8_t *w, VkCommandBuffer cb, uint32_t first, uint32_t n, const void *const arr[3])
{
    uint8_t *s = w;
    A_xfb *a = put(&w, &(A_xfb){ 0 }, sizeof *a);
    a->cb = cb, a->first = first, a->n = n;
    for (int i = 0; i < 3; i++) {
        a->has[i] = arr[i] != NULL;
        if (arr[i])
            put(&w, arr[i], n * 8u);
    }
    return (size_t)(w - s);
}
static void xfb_get(const uint8_t **r, const A_xfb *a, const void *arr[3])
{
    for (int i = 0; i < 3; i++)
        arr[i] = a->has[i] ? get(r, a->n * 8u) : NULL;
}
static void x_bind_xfb(const void *p)
{
    const uint8_t *r = p;
    const A_xfb *a = get(&r, sizeof *a);
    const void *arr[3];
    xfb_get(&r, a, arr);
    if (R.check)
        run_hash(X_BIND_XFB, R.chk, e_xfb(R.chk, a->cb, a->first, a->n, arr));
    R.bind_xfb(a->cb, a->first, a->n, arr[0], arr[1], arr[2]);
}
static void t_bind_xfb(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o,
                       const VkDeviceSize *s)
{
    uint8_t *w = take(cb, sizeof(A_xfb) + 3 * A8(n * 8u), true);
    if (!w)
        { R.bind_xfb(cb, first, n, b, o, s); return; }
    give(X_BIND_XFB, x_bind_xfb, w, e_xfb(w, cb, first, n, (const void *const[3]){ b, o, s }));
}
static void x_begin_xfb(const void *p)
{
    const uint8_t *r = p;
    const A_xfb *a = get(&r, sizeof *a);
    const void *arr[3];
    xfb_get(&r, a, arr);
    if (R.check)
        run_hash(X_BEGIN_XFB, R.chk, e_xfb(R.chk, a->cb, a->first, a->n, arr));
    R.begin_xfb(a->cb, a->first, a->n, arr[0], arr[1]);
}
static void t_begin_xfb(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o)
{
    uint8_t *w = take(cb, sizeof(A_xfb) + 2 * A8(n * 8u), true);
    if (!w)
        { R.begin_xfb(cb, first, n, b, o); return; }
    give(X_BEGIN_XFB, x_begin_xfb, w, e_xfb(w, cb, first, n, (const void *const[3]){ b, o, NULL }));
}
static void x_end_xfb(const void *p)
{
    const uint8_t *r = p;
    const A_xfb *a = get(&r, sizeof *a);
    const void *arr[3];
    xfb_get(&r, a, arr);
    if (R.check)
        run_hash(X_END_XFB, R.chk, e_xfb(R.chk, a->cb, a->first, a->n, arr));
    R.end_xfb(a->cb, a->first, a->n, arr[0], arr[1]);
}
static void t_end_xfb(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o)
{
    uint8_t *w = take(cb, sizeof(A_xfb) + 2 * A8(n * 8u), true);
    if (!w)
        { R.end_xfb(cb, first, n, b, o); return; }
    give(X_END_XFB, x_end_xfb, w, e_xfb(w, cb, first, n, (const void *const[3]){ b, o, NULL }));
}
typedef struct {
    VkCommandBuffer cb;
    VkBuffer buf;
    VkDeviceSize off;
    uint32_t instances, first_instance, counter_off, stride;
} A_bytecount;
static void x_draw_indirect_byte_count(const void *p)
{
    const A_bytecount *a = p;
    run_hash(X_XFB_BYTE_COUNT, a, sizeof *a);
    R.draw_indirect_byte_count(a->cb, a->instances, a->first_instance, a->buf, a->off, a->counter_off, a->stride);
}
static void t_draw_indirect_byte_count(VkCommandBuffer cb, uint32_t instances, uint32_t first_instance, VkBuffer buf,
                                       VkDeviceSize off, uint32_t counter_off, uint32_t stride)
{
    A_bytecount *a = take(cb, sizeof *a, true);
    if (!a)
        { R.draw_indirect_byte_count(cb, instances, first_instance, buf, off, counter_off, stride); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->buf = buf, a->off = off, a->instances = instances, a->first_instance = first_instance;
    a->counter_off = counter_off, a->stride = stride;
    give(X_XFB_BYTE_COUNT, x_draw_indirect_byte_count, a, sizeof *a);
}

/** @brief vkCmdWriteBufferMarkerAMD (GPU breadcrumbs, nvn_crumb.c). */
typedef struct {
    VkCommandBuffer cb;
    VkBuffer buf;
    VkDeviceSize off;
    uint32_t stage, value;
} A_marker;
static void x_marker(const void *p)
{
    const A_marker *a = p;
    run_hash(X_MARKER, a, sizeof *a);
    R.write_marker(a->cb, a->stage, a->buf, a->off, a->value);
}
static void t_write_marker(VkCommandBuffer cb, uint32_t stage, VkBuffer buf, VkDeviceSize off, uint32_t value)
{
    A_marker *a = take(cb, sizeof *a, true);
    if (!a)
        { R.write_marker(cb, stage, buf, off, value); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->buf = buf, a->off = off, a->stage = stage, a->value = value;
    give(X_MARKER, x_marker, a, sizeof *a);
}
/** @brief vkCmdSetCheckpointNV: the checkpoint's marker is a number, not a pointer to anything. */
typedef struct {
    VkCommandBuffer cb;
    const void *marker;
} A_checkpoint;
static void x_checkpoint(const void *p)
{
    const A_checkpoint *a = p;
    run_hash(X_CHECKPOINT, a, sizeof *a);
    R.set_checkpoint(a->cb, a->marker);
}
static void t_set_checkpoint(VkCommandBuffer cb, const void *marker)
{
    A_checkpoint *a = take(cb, sizeof *a, true);
    if (!a)
        { R.set_checkpoint(cb, marker); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->marker = marker;
    give(X_CHECKPOINT, x_checkpoint, a, sizeof *a);
}

/** @brief Moves one buffer reference: buf names virt, so it becomes real and its offset moves by base. */
static inline void rebase_one(VkBuffer *buf, VkDeviceSize *off, VkBuffer virt, VkBuffer real, uint64_t base)
{
    if (*buf == virt) {
        *buf = real;
        *off += base;
    }
}

bool nvn_rec_seg_rebase_buffer(nvn_rec_seg *s, VkBuffer virt, VkBuffer real, uint64_t base)
{
    for (size_t at = 0; at < s->len;) {
        seg_hdr *h = (seg_hdr *)(s->buf + at);
        uint8_t *p = (uint8_t *)(h + 1);
        if (h->id == VKG_vkCmdBindVertexBuffers) {
            A_vkCmdBindVertexBuffers *a = (A_vkCmdBindVertexBuffers *)p;
            VkBuffer *bufs = (VkBuffer *)(p + A8(sizeof *a));
            VkDeviceSize *offs = (VkDeviceSize *)((uint8_t *)bufs + A8(a->n * sizeof *bufs));
            for (uint32_t i = 0; i < a->n; i++)
                rebase_one(&bufs[i], &offs[i], virt, real, base);
        } else if (h->id == VKG_vkCmdBindIndexBuffer) {
            A_vkCmdBindIndexBuffer *a = (A_vkCmdBindIndexBuffer *)p;
            rebase_one(&a->a1, &a->a2, virt, real, base);
        } else if (h->id == VKG_vkCmdDrawIndirect) {
            A_vkCmdDrawIndirect *a = (A_vkCmdDrawIndirect *)p;
            rebase_one(&a->a1, &a->a2, virt, real, base);
        } else if (h->id == VKG_vkCmdDrawIndexedIndirect) {
            A_vkCmdDrawIndexedIndirect *a = (A_vkCmdDrawIndexedIndirect *)p;
            rebase_one(&a->a1, &a->a2, virt, real, base);
        } else if (h->id == VKG_vkCmdCopyBuffer) {
            A_vkCmdCopyBuffer *a = (A_vkCmdCopyBuffer *)p;
            VkBufferCopy *c = (VkBufferCopy *)(p + A8(sizeof *a));
            bool src = a->src == virt, dst = a->dst == virt;
            for (uint32_t i = 0; i < a->n; i++) {
                if (src)
                    c[i].srcOffset += base;
                if (dst)
                    c[i].dstOffset += base;
            }
            if (src)
                a->src = real;
            if (dst)
                a->dst = real;
        } else if (h->run == x_sets || h->run == x_buffers) {
            /* the draws' set records: the header, then the buffer writes */
            uint32_t n = h->run == x_sets ? ((A_sets *)p)->n : ((A_buffers *)p)->n;
            size_t head = h->run == x_sets ? sizeof(A_sets) : sizeof(A_buffers);
            nvn_buffer_write *w = (nvn_buffer_write *)(p + A8(head));
            for (uint32_t i = 0; i < n; i++)
                rebase_one(&w[i].info.buffer, &w[i].info.offset, virt, real, base);
        } else if (h->run == x_update) {
            A_update *a = (A_update *)p;
            VkWriteDescriptorSet *w = (void *)(p + A8(sizeof *a));
            uint8_t *info = (uint8_t *)w + A8(a->n * sizeof *w);
            for (uint32_t i = 0; i < a->n; i++) {
                int k = write_kind(w[i].descriptorType);
                if (k == 2) {
                    VkDescriptorBufferInfo *b = (void *)info;
                    for (uint32_t j = 0; j < w[i].descriptorCount; j++)
                        rebase_one(&b[j].buffer, &b[j].offset, virt, real, base);
                }
                info += A8(w[i].descriptorCount * info_size(k));
            }
        } else if (h->id == VKG_vkCmdPipelineBarrier) {
            A_vkCmdPipelineBarrier *a = (void *)p;
            VkBufferMemoryBarrier *b = (void *)(p + A8(sizeof *a) + A8(a->nm * sizeof(VkMemoryBarrier)));
            for (uint32_t i = 0; i < a->nb; i++)
                rebase_one(&b[i].buffer, &b[i].offset, virt, real, base);
        } else if (h->id == VKG_vkCmdDispatchIndirect) {
            A_vkCmdDispatchIndirect *a = (void *)p;
            rebase_one(&a->a1, &a->a2, virt, real, base);
        } else if (h->id == VKG_vkCmdFillBuffer) {
            A_vkCmdFillBuffer *a = (void *)p;
            rebase_one(&a->a1, &a->a2, virt, real, base);
        } else if (h->id == VKG_vkCmdCopyQueryPoolResults) {
            A_vkCmdCopyQueryPoolResults *a = (void *)p;
            rebase_one(&a->a4, &a->a5, virt, real, base);
        } else if (h->id == VKG_vkCmdUpdateBuffer) {
            A_vkCmdUpdateBuffer *a = (void *)p;
            rebase_one(&a->buf, &a->off, virt, real, base);
        } else if (h->id == VKG_vkCmdCopyImageToBuffer || h->id == VKG_vkCmdCopyBufferToImage) {
            A_bufimg *a = (void *)p;
            if (a->buf == virt) {
                VkBufferImageCopy *c = (void *)(p + A8(sizeof *a));
                a->buf = real;
                for (uint32_t i = 0; i < a->n; i++)
                    c[i].bufferOffset += base;
            }
        } else if (h->id == X_BEGIN_COND) {
            A_begin_cond *a = (void *)p;
            rebase_one(&a->ci.buffer, &a->ci.offset, virt, real, base);
        } else if (h->id == X_MESH_IND || h->id == X_MESH_IND_COUNT) {
            A_mesh_ind *a = (void *)p;
            rebase_one(&a->buf, &a->off, virt, real, base);
            rebase_one(&a->buf2, &a->off2, virt, real, base);
        } else if (h->id == X_MARKER) {
            A_marker *a = (void *)p;
            rebase_one(&a->buf, &a->off, virt, real, base);
        } else if (h->id == X_BIND_XFB || h->id == X_BEGIN_XFB || h->id == X_END_XFB) {
            A_xfb *a = (void *)p;
            VkBuffer *b = (void *)(p + A8(sizeof *a));
            if (a->has[0])
                for (uint32_t i = 0; i < a->n; i++) {
                    if (!a->has[1]) {
                        if (b[i] == virt)
                            return false; /* no offset field in this record */
                        continue;
                    }
                    VkDeviceSize *o = (void *)(b + a->n);
                    rebase_one(&b[i], &o[i], virt, real, base);
                }
        }
        at += SEG_REC(h->n);
    }
    return true;
}

void nvn_rec_unwrap_ext(void)
{
#define UNWRAP(name, params)                                                                                           \
    if ((void *)g.name == (void *)t_##name)                                                                            \
        g.name = R.name;
    NVN_EXT_CMDS(UNWRAP)
#undef UNWRAP
}

void nvn_rec_wrap_ext(void)
{
    /* every entry has its encoder t_<name>: one without does not compile */
#define WRAP(name, params)                                                                                             \
    if (g.name && (void *)g.name != (void *)t_##name) {                                                                \
        R.name = g.name;                                                                                               \
        g.name = t_##name;                                                                                             \
    }
    NVN_EXT_CMDS(WRAP)
#undef WRAP
}

bool nvn_rec_ext_wrapped(void)
{
#define WRAPPED(name, params)                                                                                          \
    if (g.name && (void *)g.name != (void *)t_##name)                                                                  \
        return false;
    NVN_EXT_CMDS(WRAPPED)
#undef WRAPPED
    return true;
}

#define T(name) [VKG_##name] = (void (*)(void))t_##name
void (*const nvn_rec_thunks[VKG_COUNT])(void) = {
    T(vkCmdDraw), T(vkCmdDrawIndexed), T(vkCmdDrawIndirect), T(vkCmdDrawIndexedIndirect), T(vkCmdDispatch),
    T(vkCmdDrawIndirectCount), T(vkCmdDrawIndexedIndirectCount),
    T(vkCmdDispatchIndirect), T(vkCmdBindPipeline), T(vkCmdBindIndexBuffer), T(vkCmdFillBuffer), T(vkCmdEndRendering),
    T(vkCmdWriteTimestamp), T(vkCmdBeginQuery), T(vkCmdEndQuery), T(vkCmdResetQueryPool), T(vkCmdCopyQueryPoolResults),
    T(vkCmdSetStencilWriteMask), T(vkCmdSetStencilReference), T(vkCmdSetStencilCompareMask), T(vkCmdSetStencilOp),
    T(vkCmdSetStencilTestEnable), T(vkCmdSetRasterizerDiscardEnable), T(vkCmdSetLineWidth), T(vkCmdSetFrontFace),
    T(vkCmdSetDepthWriteEnable), T(vkCmdSetDepthTestEnable), T(vkCmdSetDepthCompareOp), T(vkCmdSetDepthBounds),
    T(vkCmdSetDepthBiasEnable), T(vkCmdSetDepthBias), T(vkCmdSetCullMode), T(vkCmdSetBlendConstants),
    T(vkCmdSetAlphaToCoverageEnableEXT),
    T(vkCmdSetDepthClampEnableEXT),
    T(vkCmdPushConstants), T(vkCmdPipelineBarrier), T(vkCmdBindDescriptorSets), T(vkCmdBindVertexBuffers),
    T(vkCmdSetViewport), T(vkCmdSetScissor), T(vkCmdSetViewportWithCount), T(vkCmdSetScissorWithCount),
    T(vkCmdCopyBuffer), T(vkCmdCopyImageToBuffer), T(vkCmdCopyBufferToImage),
    T(vkCmdCopyImage), T(vkCmdBlitImage), T(vkCmdUpdateBuffer), T(vkCmdClearColorImage), T(vkCmdClearDepthStencilImage),
    T(vkCmdClearAttachments), T(vkCmdBeginRendering), [VKG_vkUpdateDescriptorSets] = (void (*)(void))t_update,
    [VKG_vkDestroyImageView] = (void (*)(void))t_destroy_view,
};
#undef T

uint8_t nvn_rec_sync_cmds[VKG_COUNT];
static bool sync_init_done;

void nvn_rec_init(void)
{
    if (sync_init_done)
        return;
    sync_init_done = true;
    for (int i = 0; i < VKG_COUNT; i++) {
        const char *n = vkg_cmds[i].name;
        if (!n || nvn_rec_thunks[i])
            continue;
        if (!strncmp(n, "vkCmd", 5))
            nvn_rec_sync_cmds[i] = NVN_REC_DRAIN;
    }
    static const int ends[] = { VKG_vkBeginCommandBuffer, VKG_vkEndCommandBuffer, VKG_vkResetCommandBuffer,
                                VKG_vkAllocateCommandBuffers, VKG_vkFreeCommandBuffers, VKG_vkResetCommandPool,
                                VKG_vkDestroyCommandPool, VKG_vkTrimCommandPool };
    for (size_t i = 0; i < sizeof ends / sizeof *ends; i++)
        nvn_rec_sync_cmds[ends[i]] = NVN_REC_STOP;
    /* Destroying what a call in the ring may name waits until the call is made, as the call was made before the
     * destroy without the recorder (so the device driver sees the two in the order it saw them before); a submit
     * of another command buffer waits for the descriptor updates before it. */
    static const int frees[] = { VKG_vkDestroyImage,          VKG_vkDestroyImageView,     VKG_vkDestroyBuffer,
                                 VKG_vkDestroyBufferView,     VKG_vkFreeMemory,           VKG_vkDestroyPipeline,
                                 VKG_vkDestroyPipelineLayout, VKG_vkDestroyDescriptorPool, VKG_vkFreeDescriptorSets,
                                 VKG_vkResetDescriptorPool,   VKG_vkDestroyQueryPool,     VKG_vkDestroyEvent,
                                 VKG_vkDestroySampler,        VKG_vkDestroyDescriptorSetLayout,
                                 VKG_vkDestroyDevice,         VKG_vkQueueSubmit,          VKG_vkQueueSubmit2 };
    for (size_t i = 0; i < sizeof frees / sizeof *frees; i++)
        nvn_rec_sync_cmds[frees[i]] = NVN_REC_DRAIN;
}

void nvn_rec_sync_call(unsigned cmd)
{
    /* The call goes to the driver now, ahead of the segment's calls and of every call joined before it. */
    if (__builtin_expect(t_seg != NULL, 0))
        seg_fault(vkg_cmds[cmd].name ? vkg_cmds[cmd].name : "a Vulkan call with no encoder");
    if (!producer())
        return;
#ifdef RL_CHECKS
    if (nvn_rec_busy && getenv("NVN_DIFF_TRACE") && vkg_cmds[cmd].name && !strncmp(vkg_cmds[cmd].name, "vkCmd", 5)) {
        static const char why[] = "synchronous Vulkan command during NVN differential trace";
        rl_check_fail("nvn", why);
    }
#endif
    if (nvn_rec_sync_cmds[cmd] == NVN_REC_STOP)
        stop();
    else
        drain_for(cmd);
}

void nvn_rec_drain_summary(char *top, size_t cap, const uint64_t *now, const uint64_t *before)
{
    if (!cap)
        return;
    top[0] = 0;
    size_t at = 0;
    bool seen[VKG_COUNT + 16] = { 0 };
    for (int k = 0; k < 24; k++) {
        unsigned best = 0;
        uint64_t bn = 0;
        for (unsigned i = 0; i < VKG_COUNT + 16; i++) {
            uint64_t n = now[i] - before[i];
            if (n > bn && !seen[i])
                best = i, bn = n;
        }
        if (bn < 30)
            break;
        seen[best] = true;
        const char *name = best < VKG_COUNT       ? vkg_cmds[best].name
                           : best == DRAIN_OTHER  ? "another command buffer"
                           : best == DRAIN_BIG    ? "a call made at once"
                           : best == DRAIN_END    ? "end of batch"
                                                  : "label or upscaler";
        at += (size_t)snprintf(top + at, cap - at, "%s%s %.1f", k ? ", " : "", name, (double)bn / 300);
        if (at >= cap)
            break;
    }
}

void nvn_rec_report(uint64_t presents)
{
    static nvn_rec_stats last;
    static uint64_t last_by[VKG_COUNT + 16];
    if (presents % 300 || R.st.batches == last.batches)
        return;
    nvn_rec_stats d = R.st;
    d.batches -= last.batches, d.calls -= last.calls, d.direct -= last.direct, d.drains -= last.drains;
    d.waits -= last.waits, d.others -= last.others, d.mismatches -= last.mismatches;
    last = R.st;
    char top[640];
    nvn_rec_drain_summary(top, sizeof top, drain_by, last_by);
    memcpy(last_by, drain_by, sizeof last_by);
    static uint64_t last_sets, last_pools, last_pipes;
    uint64_t pipes = pipes_made - last_pipes;
    last_pipes = pipes_made;
    uint64_t pm = __atomic_load_n(&V.pools_made, __ATOMIC_RELAXED);
    uint64_t sets = V.made - last_sets, pools = pm - last_pools;
    last_sets = V.made, last_pools = pm;
    rl_log(RL_LOG_INFO, "nvn",
           "recorder per present: %.1f batches, %.0f calls handed on, %.1f made at once, %.1f drains (%s), %.1f waits; "
           "%llu check mismatches; split: %.1f draws' sets made on the recorder, %llu pools made, %.1f draws' pipelines "
           "looked up on the recorder",
           (double)d.batches / 300, (double)d.calls / 300, (double)d.direct / 300, (double)d.drains / 300, top,
           (double)d.waits / 300, (unsigned long long)d.mismatches, (double)sets / 300, (unsigned long long)pools,
           (double)pipes / 300);
}

void nvn_rec_test_mode(int mode, bool ring)
{
    nvn_rec_init();
    R.force = mode;
    R.force_ring = ring;
}

uint32_t nvn_rec_test_hashes(uint64_t *out, uint32_t max)
{
    uint32_t n = R.nhist < max ? R.nhist : max;
    for (uint32_t i = 0; i < n; i++)
        out[i] = R.hist[(R.nhist - n + i) % 64];
    R.nhist = 0;
    return n;
}

void nvn_rec_stats_get(nvn_rec_stats *out) { *out = R.st; }

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_recording(void)
{
    uint64_t h = 0;
    SNAP(pipes_made);
    return h;
}
#endif

#include "nvn_rec_diff.inc"
