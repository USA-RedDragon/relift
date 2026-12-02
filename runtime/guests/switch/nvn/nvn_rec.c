/**
 * @file nvn_rec.c
 * @brief The recorder: a thread that makes the layer's command buffer calls (vkCmd*) for the thread that replays.
 *
 * The replay thread spends a fifth of its time inside the host driver recording commands. With the recorder on
 * (RELIFT_NVN_RECORDER, on unless 0), VK() hands every vkCmd* the layer makes on the batch's command buffer to an
 * encoder (the thunk below of that command) that copies the call, its by-value arguments and every array or struct
 * they point to, into a byte ring; the recorder thread takes the records out in the order they were put in and makes
 * the same calls on the same command buffer. The device gets the same calls in the same order, so what it runs is
 * the same by construction.
 *
 * What must see the command buffer complete, or touches it or its pool besides a vkCmd*, waits until the recorder
 * has made every call before it (it drains the ring): vkBeginCommandBuffer, vkEndCommandBuffer,
 * vkResetCommandBuffer, the pool's calls (a submit comes after the end), a vkCmd* with no encoder here, a call on another command
 * buffer while the ring holds calls (all come from one pool, which the spec says one thread at a time may use), and
 * the recorders the layer does not own (the debug label and the upscaler, nvn_rec_drain). Every other call (creating
 * objects, allocating and updating descriptor sets, fences, queries read on the host, maps) stays on the calling
 * thread as before: none of them is recorded into a command buffer. Descriptor updates run before the encoded bind
 * that names their set, as before, since the update is made at once and the bind only later. Objects a recorded
 * call names live until the batch finishes, as they must today (destroying one invalidates the command buffer), and
 * the ring is empty once the batch is ended, so the recorder never names an object after it is gone.
 *
 * The switch is read when a batch begins, so an A/B (RELIFT_NVN_AB=RELIFT_NVN_RECORDER:30) flips it between
 * batches. RELIFT_NVN_RECORDER=check runs the recorder and hashes every call twice, as encoded and as the recorder
 * decoded it again for the driver; a batch whose two hashes differ is logged as an error.
 *
 * The barrier dedupe (nvn_vk_barrier) counts calls in VK(), which the encoders go through and the recorder does not:
 * its count follows the calls as they are encoded, so where it drops a barrier does not depend on the recorder.
 */
#include "nvn_rec.h"
#include "nvn_vk.h"

#include <stdlib.h>
#include <string.h>

/** @brief Bytes of the ring, and the largest record put into it (a larger call drains and is made at once). */
#define RING (16u << 20)
#define RECORD_MAX (RING / 4)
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
    bool started, thread_ok;
    uint8_t *ring;
    /** @brief Bytes put in and taken out since the start (they never wrap; the offset is the count mod RING). */
    uint64_t head, tail;
    /** @brief The recorder sleeps for records; a thread waits for the ring to empty or to make room. */
    int sleeping, waiting;
    pthread_mutex_t mu;
    pthread_cond_t wake, drained;
    /** @brief The command buffer of the batch being recorded with the recorder, NULL when none. */
    VkCommandBuffer cb;
    /** @brief The batch puts its records into the ring (else, in check mode, it encodes and runs them at once). */
    bool ring_on;
    bool check;
    /** @brief The batch's hashes: of the calls as encoded and as run. */
    uint64_t h_enc, h_run;
    uint64_t n_enc, n_run;
    /** @brief Scratch for an encoding made to be hashed only (check mode without the ring) and for a re-encoding. */
    uint8_t *scratch, *chk;
    /** @brief The extension commands' host functions (the layer's g.begin_cond and kin point at the encoders). */
    void (*begin_cond)(VkCommandBuffer, const void *);
    void (*end_cond)(VkCommandBuffer);
    void (*draw_mesh_tasks)(VkCommandBuffer, uint32_t, uint32_t, uint32_t);
    void (*bind_sri)(VkCommandBuffer, VkImageView, VkImageLayout);
    void (*palette)(VkCommandBuffer, uint32_t, uint32_t, const void *);
    void (*bind_xfb)(VkCommandBuffer, uint32_t, uint32_t, const VkBuffer *, const VkDeviceSize *, const VkDeviceSize *);
    void (*begin_xfb)(VkCommandBuffer, uint32_t, uint32_t, const VkBuffer *, const VkDeviceSize *);
    void (*end_xfb)(VkCommandBuffer, uint32_t, uint32_t, const VkBuffer *, const VkDeviceSize *);
    /** @brief Test override of the switch: -1 reads it, else the mode (0 off, 1 on, 2 check). */
    int force;
    bool force_ring;
    nvn_rec_stats st;
    /** @brief The last batches' hashes, for tests. */
    uint64_t hist[64];
    uint32_t nhist;
} R = { .force = -1, .force_ring = true };

uint32_t nvn_rec_busy;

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
static void run_hash(uint32_t id, const void *p, size_t n)
{
    if (R.check) {
        R.h_run = hash_bytes(R.h_run, id, p, n);
        R.n_run++;
    }
}

static void *recorder_main(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t t = R.tail;
        if (__atomic_load_n(&R.head, __ATOMIC_SEQ_CST) == t) {
            int spins = 0;
            while (__atomic_load_n(&R.head, __ATOMIC_SEQ_CST) == t && spins < 4000) {
                relax();
                spins++;
            }
            if (__atomic_load_n(&R.head, __ATOMIC_SEQ_CST) == t) {
                pthread_mutex_lock(&R.mu);
                __atomic_store_n(&R.sleeping, 1, __ATOMIC_SEQ_CST);
                while (__atomic_load_n(&R.head, __ATOMIC_SEQ_CST) == t)
                    pthread_cond_wait(&R.wake, &R.mu);
                __atomic_store_n(&R.sleeping, 0, __ATOMIC_SEQ_CST);
                pthread_mutex_unlock(&R.mu);
            }
        }
        uint64_t h = __atomic_load_n(&R.head, __ATOMIC_ACQUIRE);
        while (t != h) {
            const rec_hdr *r = (const rec_hdr *)(R.ring + t % RING);
            if (r->run)
                r->run(r + 1);
            t += r->size;
            __atomic_store_n(&R.tail, t, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&R.waiting, __ATOMIC_SEQ_CST)) {
                pthread_mutex_lock(&R.mu);
                pthread_cond_broadcast(&R.drained);
                pthread_mutex_unlock(&R.mu);
            }
        }
    }
    return NULL;
}

/** @brief Waits until the ring holds at most keep bytes. */
static void wait_tail(uint64_t keep)
{
    uint64_t head = R.head;
    if (head - __atomic_load_n(&R.tail, __ATOMIC_SEQ_CST) <= keep)
        return;
    for (int i = 0; i < 5000; i++) {
        relax();
        if (head - __atomic_load_n(&R.tail, __ATOMIC_SEQ_CST) <= keep)
            return;
    }
    R.st.waits++;
    pthread_mutex_lock(&R.mu);
    __atomic_store_n(&R.waiting, 1, __ATOMIC_SEQ_CST);
    while (head - __atomic_load_n(&R.tail, __ATOMIC_SEQ_CST) > keep)
        pthread_cond_wait(&R.drained, &R.mu);
    __atomic_store_n(&R.waiting, 0, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&R.mu);
}

void nvn_rec_drain(void)
{
    if (!nvn_rec_busy)
        return;
    if (R.ring_on && R.head != __atomic_load_n(&R.tail, __ATOMIC_SEQ_CST)) {
        R.st.drains++;
        wait_tail(0);
    }
}

/** @brief Ends the batch's recording with the recorder: drains, and in check mode compares the batch's hashes. */
static void stop(void)
{
    nvn_rec_drain();
    if (R.check) {
        if (R.h_enc != R.h_run || R.n_enc != R.n_run) {
            R.st.mismatches++;
            rl_log(RL_LOG_ERROR, "nvn", "recorder check (%s): a batch's %llu calls as encoded hash %016llx, its %llu as run %016llx",
                   R.ring_on ? "thread" : "at once", (unsigned long long)R.n_enc, (unsigned long long)R.h_enc, (unsigned long long)R.n_run,
                   (unsigned long long)R.h_run);
        }
        R.hist[R.nhist++ % 64] = R.h_enc;
    }
    R.cb = NULL;
    R.check = false;
    __atomic_store_n(&nvn_rec_busy, 0, __ATOMIC_RELAXED);
}

void nvn_rec_sync(void)
{
    if (nvn_rec_busy)
        stop();
}

void nvn_rec_other(VkCommandBuffer cb)
{
    if (nvn_rec_busy && cb != R.cb) {
        R.st.others++;
        nvn_rec_drain();
    }
}

static int mode(void)
{
    if (R.force >= 0)
        return R.force;
    static int cache = -1;
    static int8_t is_ab = -1;
    return nvn_flag_on("RELIFT_NVN_RECORDER", &cache, &is_ab);
}

void nvn_rec_start(VkCommandBuffer cb)
{
    if (nvn_rec_busy)
        stop();
    nvn_rec_init();
    int m = mode();
    if (m <= 0)
        return;
    bool ring = m == 1 || m == 2 ? R.force < 0 || R.force_ring : false;
    if (!R.started) {
        R.started = true;
        pthread_mutex_init(&R.mu, NULL);
        pthread_cond_init(&R.wake, NULL);
        pthread_cond_init(&R.drained, NULL);
        R.ring = malloc(RING);
        R.scratch = malloc(RECORD_MAX + sizeof(rec_hdr));
        R.chk = malloc(RECORD_MAX + sizeof(rec_hdr));
        pthread_t th;
        R.thread_ok = R.ring && R.scratch && R.chk && pthread_create(&th, NULL, recorder_main, NULL) == 0;
        if (R.thread_ok)
            pthread_detach(th);
        else
            rl_log(RL_LOG_WARN, "nvn", "the command recorder thread did not start; calls are made at once");
    }
    if (!R.thread_ok)
        return;
    if (!ring && m != 2)
        return;
    R.cb = cb;
    R.ring_on = ring;
    R.check = m == 2;
    R.h_enc = R.h_run = 0xcbf29ce484222325ull;
    R.n_enc = R.n_run = 0;
    R.st.batches++;
    __atomic_store_n(&nvn_rec_busy, 1, __ATOMIC_RELAXED);
}

/**
 * @brief Room for a record of at most n payload bytes for a call on cb, or NULL when the call is to be made at once:
 * cb is not the recorded command buffer, the record is too big, or encodable is false (the ring is drained first,
 * so the call made at once follows every call before it).
 */
static void *take(VkCommandBuffer cb, size_t n, bool encodable)
{
    if (__builtin_expect(!nvn_rec_busy, 1))
        return NULL;
    if (cb != R.cb || !encodable || n > RECORD_MAX) {
        R.st.direct++;
        nvn_rec_drain();
        return NULL;
    }
    if (!R.ring_on)
        return R.scratch + sizeof(rec_hdr);
    size_t need = REC_SIZE(n);
    uint64_t off = R.head % RING;
    if (off + need > RING) {
        /* Skip to the ring's start with a record that only moves the reader on. */
        wait_tail(RING - (RING - off) - need);
        rec_hdr *s = (rec_hdr *)(R.ring + off);
        s->run = NULL;
        s->size = (uint32_t)(RING - off);
        s->id = 0;
        __atomic_store_n(&R.head, R.head + (RING - off), __ATOMIC_SEQ_CST);
        off = 0;
    }
    wait_tail(RING - need);
    return R.ring + off + sizeof(rec_hdr);
}

/** @brief Puts the record take gave (n bytes written at p) in the ring, or in check mode without the ring runs it. */
static void give(uint32_t id, void (*run)(const void *), void *p, size_t n)
{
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
    __atomic_store_n(&R.head, R.head + h->size, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&R.sleeping, __ATOMIC_SEQ_CST)) {
        pthread_mutex_lock(&R.mu);
        pthread_cond_signal(&R.wake);
        pthread_mutex_unlock(&R.mu);
    }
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
V3(vkCmdDispatch, uint32_t, uint32_t, uint32_t)
V2(vkCmdDispatchIndirect, VkBuffer, VkDeviceSize)
V2(vkCmdBindPipeline, VkPipelineBindPoint, VkPipeline)
V3(vkCmdBindIndexBuffer, VkBuffer, VkDeviceSize, VkIndexType)
V4(vkCmdFillBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, uint32_t)
V0(vkCmdEndRendering)
V3(vkCmdWriteTimestamp, VkPipelineStageFlagBits, VkQueryPool, uint32_t)
V3(vkCmdBeginQuery, VkQueryPool, uint32_t, VkQueryControlFlags)
V2(vkCmdEndQuery, VkQueryPool, uint32_t)
V3(vkCmdResetQueryPool, VkQueryPool, uint32_t, uint32_t)
V7(vkCmdCopyQueryPoolResults, VkQueryPool, uint32_t, uint32_t, VkBuffer, VkDeviceSize, VkDeviceSize, VkQueryResultFlags)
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
static void x_vkCmdBindDescriptorSets(const void *p)
{
    const uint8_t *r = p;
    const A_vkCmdBindDescriptorSets *a = get(&r, sizeof *a);
    const VkDescriptorSet *sets = get(&r, a->n * sizeof *sets);
    const uint32_t *dyn = get(&r, a->nd * sizeof *dyn);
    if (R.check)
        run_hash(VKG_vkCmdBindDescriptorSets, R.chk,
                 e_vkCmdBindDescriptorSets(R.chk, a->cb, a->at, a->layout, a->first, a->n, sets, a->nd, dyn));
    FN(vkCmdBindDescriptorSets)(a->cb, a->at, a->layout, a->first, a->n, sets, a->nd, a->nd ? dyn : NULL);
}
static void t_vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint at,
                                                            VkPipelineLayout layout, uint32_t first, uint32_t n,
                                                            const VkDescriptorSet *sets, uint32_t nd,
                                                            const uint32_t *dyn)
{
    uint8_t *w = take(cb, sizeof(A_vkCmdBindDescriptorSets) + A8(n * sizeof *sets) + A8(nd * sizeof *dyn), true);
    if (!w)
        { FN(vkCmdBindDescriptorSets)(cb, at, layout, first, n, sets, nd, dyn); return; }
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
#define VIEWPORTS(name, T)                                                                                             \
    static size_t e_##name(uint8_t *w, VkCommandBuffer cb, uint32_t first, uint32_t n, const T *v)                    \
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
        FN(name)(a->cb, a->first, a->n, v);                                                                            \
    }                                                                                                                  \
    static void t_##name(VkCommandBuffer cb, uint32_t first, uint32_t n, const T *v)            \
    {                                                                                                                  \
        uint8_t *w = take(cb, sizeof(A_viewports) + A8(n * sizeof *v), true);                                          \
        if (!w)                                                                                                        \
            { FN(name)(cb, first, n, v); return; }                                                                          \
        give(VKG_##name, x_##name, w, e_##name(w, cb, first, n, v));                                                   \
    }
VIEWPORTS(vkCmdSetViewport, VkViewport)
VIEWPORTS(vkCmdSetScissor, VkRect2D)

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

/* The extension commands the layer calls through g's own pointers. Their ids are numbers past VKG_COUNT. */
enum { X_BEGIN_COND = VKG_COUNT, X_END_COND, X_MESH, X_SRI, X_PALETTE, X_BIND_XFB, X_BEGIN_XFB, X_END_XFB };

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
static void t_mesh(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    A_mesh *a = take(cb, sizeof *a, true);
    if (!a)
        { R.draw_mesh_tasks(cb, x, y, z); return; }
    memset(a, 0, sizeof *a);
    a->cb = cb, a->x = x, a->y = y, a->z = z;
    give(X_MESH, x_mesh, a, sizeof *a);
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
    R.bind_sri(a->cb, a->view, a->layout);
}
static void t_sri(VkCommandBuffer cb, VkImageView view, VkImageLayout layout)
{
    A_sri *a = take(cb, sizeof *a, true);
    if (!a)
        { R.bind_sri(cb, view, layout); return; }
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
    R.palette(a->cb, a->first, n, pal);
}
static void t_palette(VkCommandBuffer cb, uint32_t first, uint32_t n, const void *p)
{
    const palette *pal = p;
    size_t size = sizeof(A_palette) + A8(n * sizeof(uint32_t));
    for (uint32_t i = 0; i < n; i++)
        size += A8(pal[i].count * sizeof(uint32_t));
    uint8_t *w = take(cb, size, n <= NVN_SHADING_VIEWPORTS);
    if (!w)
        { R.palette(cb, first, n, p); return; }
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

void nvn_rec_wrap_ext(void)
{
#define WRAP(field, raw, thunk)                                                                                        \
    if (g.field && (void *)g.field != (void *)thunk) {                                                                 \
        R.raw = g.field;                                                                                               \
        g.field = thunk;                                                                                               \
    }
    WRAP(begin_cond, begin_cond, t_begin_cond)
    WRAP(end_cond, end_cond, t_end_cond)
    WRAP(draw_mesh_tasks, draw_mesh_tasks, t_mesh)
    WRAP(bind_shading_rate_image, bind_sri, t_sri)
    WRAP(set_shading_rate_palette, palette, t_palette)
    WRAP(bind_xfb, bind_xfb, t_bind_xfb)
    WRAP(begin_xfb, begin_xfb, t_begin_xfb)
    WRAP(end_xfb, end_xfb, t_end_xfb)
#undef WRAP
}

#define T(name) [VKG_##name] = (void (*)(void))t_##name
void (*const nvn_rec_thunks[VKG_COUNT])(void) = {
    T(vkCmdDraw), T(vkCmdDrawIndexed), T(vkCmdDrawIndirect), T(vkCmdDrawIndexedIndirect), T(vkCmdDispatch),
    T(vkCmdDispatchIndirect), T(vkCmdBindPipeline), T(vkCmdBindIndexBuffer), T(vkCmdFillBuffer), T(vkCmdEndRendering),
    T(vkCmdWriteTimestamp), T(vkCmdBeginQuery), T(vkCmdEndQuery), T(vkCmdResetQueryPool), T(vkCmdCopyQueryPoolResults),
    T(vkCmdSetStencilWriteMask), T(vkCmdSetStencilReference), T(vkCmdSetStencilCompareMask), T(vkCmdSetStencilOp),
    T(vkCmdSetStencilTestEnable), T(vkCmdSetRasterizerDiscardEnable), T(vkCmdSetLineWidth), T(vkCmdSetFrontFace),
    T(vkCmdSetDepthWriteEnable), T(vkCmdSetDepthTestEnable), T(vkCmdSetDepthCompareOp), T(vkCmdSetDepthBounds),
    T(vkCmdSetDepthBiasEnable), T(vkCmdSetDepthBias), T(vkCmdSetCullMode), T(vkCmdSetBlendConstants),
    T(vkCmdPushConstants), T(vkCmdPipelineBarrier), T(vkCmdBindDescriptorSets), T(vkCmdBindVertexBuffers),
    T(vkCmdSetViewport), T(vkCmdSetScissor), T(vkCmdCopyBuffer), T(vkCmdCopyImageToBuffer), T(vkCmdCopyBufferToImage),
    T(vkCmdCopyImage), T(vkCmdBlitImage), T(vkCmdUpdateBuffer), T(vkCmdClearColorImage), T(vkCmdClearDepthStencilImage),
    T(vkCmdClearAttachments), T(vkCmdBeginRendering),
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
     * destroy without the recorder (so the device driver sees the two in the order it saw them before). */
    static const int frees[] = { VKG_vkDestroyImage,          VKG_vkDestroyImageView,     VKG_vkDestroyBuffer,
                                 VKG_vkDestroyBufferView,     VKG_vkFreeMemory,           VKG_vkDestroyPipeline,
                                 VKG_vkDestroyPipelineLayout, VKG_vkDestroyDescriptorPool, VKG_vkFreeDescriptorSets,
                                 VKG_vkResetDescriptorPool,   VKG_vkDestroyQueryPool,     VKG_vkDestroyEvent,
                                 VKG_vkDestroySampler,        VKG_vkDestroyDescriptorSetLayout,
                                 VKG_vkDestroyDevice };
    for (size_t i = 0; i < sizeof frees / sizeof *frees; i++)
        nvn_rec_sync_cmds[frees[i]] = NVN_REC_DRAIN;
}

void nvn_rec_sync_call(unsigned cmd)
{
    if (nvn_rec_sync_cmds[cmd] == NVN_REC_STOP)
        stop();
    else
        nvn_rec_drain();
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
