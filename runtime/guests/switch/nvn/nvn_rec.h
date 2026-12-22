/**
 * @file nvn_rec.h
 * @brief The command recorder (nvn_rec.c): a thread that makes the layer's vkCmd* calls on the batch's command
 * buffer in the order the replay encodes them.
 */
#ifndef RELIFT_NVN_REC_H
#define RELIFT_NVN_REC_H

#include "vkf.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief Set while a batch's command buffer is recorded with the recorder (or hashed in check mode). */
extern uint32_t nvn_rec_busy;
/** @brief The encoder VK() gives for a vkCmd* or vkUpdateDescriptorSets, by command; NULL where the command has none. */
extern void (*const nvn_rec_thunks[VKG_COUNT])(void);
/** @brief What a call with no encoder does while nvn_rec_busy: 0 nothing, NVN_REC_DRAIN or NVN_REC_STOP. */
extern uint8_t nvn_rec_sync_cmds[VKG_COUNT];
/** @brief The call waits for the recorder to make every call before it (a vkCmd* with no encoder). */
#define NVN_REC_DRAIN 1u
/** @brief The call ends the recorder's batch after draining (begin, end or reset of a command buffer, the pool's calls). */
#define NVN_REC_STOP 2u

/** @brief Whether the calling thread holds the layer's lock (nvn_vk.c). */
bool nvn_vk_lock_held(void);
/** @brief Fills nvn_rec_sync_cmds (once, before the first VK() call). */
void nvn_rec_init(void);
/** @brief Identify a direct recording producer without starting a ring. */
void nvn_rec_direct_producer(VkCommandBuffer cb);
/** @brief Starts a batch on cb, which was just begun: from now its vkCmd* go to the recorder when the switch is on. */
void nvn_rec_start(VkCommandBuffer cb);
/** @brief Waits until the recorder has made every call handed to it; for a recorder the layer does not own. */
void nvn_rec_drain(void);
/** @brief Drains and ends the recorder's batch, as an end of the command buffer does. */
void nvn_rec_sync(void);
/**
 * @brief Before calls on cb recorded outside VK() (the frame generation capture through rl_post_device): when cb is the
 * recorder's batch, drains and ends that batch, so the rest of it is recorded on the calling thread and no two threads
 * ever record cb; otherwise as nvn_rec_other.
 */
void nvn_rec_external(VkCommandBuffer cb);
/** @brief Before a call on command buffer cb made outside VK(): drains when cb is not the recorder's batch. */
void nvn_rec_other(VkCommandBuffer cb);
/** @brief What VK() does before a call nvn_rec_sync_cmds names while nvn_rec_busy. */
void nvn_rec_sync_call(unsigned cmd);
/** @brief Points the layer's extension command pointers (g.begin_cond and kin) at their encoders, once they are loaded. */
void nvn_rec_wrap_ext(void);
/** @brief Points the layer's extension commands back at their host functions (tests that stand in for them). */
void nvn_rec_unwrap_ext(void);
/** @brief Whether every loaded extension command pointer (NVN_EXT_CMDS) points at its encoder. */
bool nvn_rec_ext_wrapped(void);

/** @brief One graphics buffer binding, both a constant-set cache key and a recorder payload.
 * The only supported types are uniform and storage buffers, and each write names one array element. */
typedef struct {
    VkDescriptorBufferInfo info;
    uint32_t binding;
    uint16_t element;
    uint8_t set, storage;
} nvn_buffer_write;
#define NVN_DRAW_WRITES 336u
/** @brief Updates the two already allocated sets, expanding the writes only where Vulkan consumes them. */
void nvn_rec_buffers(VkDevice dev, const VkDescriptorSet sets[2], uint32_t n, const nvn_buffer_write *writes);

/** @brief What nvn_rec_sets did: made the sets, the batch has no room for more sets (the caller ends the batch and
 * stages again), or the recorder failed (the caller stops). */
enum { NVN_REC_SETS_OK, NVN_REC_SETS_FULL, NVN_REC_SETS_FAILED };
/**
 * @brief Makes a draw's two descriptor sets of layouts (from the recorder's pools for batch slot slot) with their n
 * buffer writes (writes[i].set selects the set): while the recorder records the batch it makes them and the batch
 * binds the two virtual sets given in out (nvn_rec.c, V); otherwise they are made at once and out holds them.
 */
int nvn_rec_sets(uint32_t slot, const VkDescriptorSetLayout layouts[2], uint32_t n, const nvn_buffer_write *writes,
                 VkDescriptorSet out[2]);
/** @brief Resets batch slot slot's recorder pools when the slot is used again (its batch finished and drained). */
void nvn_rec_sets_reset(uint32_t slot);
/** @brief Test hook: forgets the pools (a test's stand-in ones), so a later batch makes its own. */
void nvn_rec_sets_test_forget(void);
/** @brief Records of sets handed to the recorder since the start. */
uint64_t nvn_rec_sets_made(void);
/** @brief Makes a descriptor pool of a batch slot's size for the draws' sets (nvn_draw.c); false when refused. */
bool nvn_draw_set_pool_new(VkDescriptorPool *out);

struct nvn_pipe_key;
/** @brief RELIFT_NVN_SPLIT_PIPE (dev only, off by default): draws leave their pipeline lookup to the recorder. */
bool nvn_rec_split_pipe_on(void);
/** @brief RELIFT_NVN_LEAN (dev, A/B): view destroys in order on the recorder, paired texture set memo entries, the frame generation setting read once a present. */
bool nvn_lean_on(void);
/**
 * @brief Hands the recorder a draw's pipeline key and program keys: it looks the pipeline up (nvn_pipe_graphics),
 * notes it (nvn_pipe_record_graphics) and binds it on cb when it is not bound already. False when the batch is not
 * recorded with the recorder (the caller looks it up and binds it itself).
 */
bool nvn_rec_bind_graphics(VkCommandBuffer cb, const struct nvn_pipe_key *k, const char *const keys[5]);
/** @brief Bytes of the key in the record nvn_rec_bind_graphics hands the recorder for a draw with pipeline key k. */
uint32_t nvn_rec_pipe_key_bytes(const struct nvn_pipe_key *k);
/** @brief The recorder could not make a draw's pipeline (logged); the replay stops at its next draw. */
bool nvn_rec_pipe_failed(void);
/** @brief Test hook: RELIFT_NVN_SPLIT_PIPE forced on (1), off (0) or read (-1). */
void nvn_rec_split_pipe_test_mode(int on);

/**
 * @brief A segment: the calls one thread encodes for a range of a batch, recorded apart and joined into the batch in
 * range order (parallel replay preparation). While a thread records into a segment, every call it makes through VK()
 * on the batch's command buffer is encoded into the segment's own buffer instead of the ring; nvn_rec_seg_join, on
 * the thread that records the batch, hands the whole segment to the recorder as one record, which makes its calls in
 * the order they were encoded. Joining segments in range order gives the driver the calls of a serial replay in the
 * same order with the same arguments. Check mode hashes a joined segment's calls as if they had been encoded in place.
 */
typedef struct nvn_rec_seg nvn_rec_seg;
/** @brief A new, empty segment (NULL when out of memory). Any thread; free with nvn_rec_seg_free once joined and drained. */
nvn_rec_seg *nvn_rec_seg_new(void);
void nvn_rec_seg_free(nvn_rec_seg *s);
/**
 * @brief On the thread that records the batch: whether segments can be joined into the batch now (it is recorded with
 * the recorder); when false, ranges are replayed in place, serially. A segment's descriptor sets
 * take ids in the segment's own map; the recorder allocates the real sets when it makes the segment's calls, in the
 * order a serial replay would.
 */
bool nvn_rec_seg_ready(void);
/**
 * @brief Readies s for a range of the batch on command buffer cb (the owner calls it when it hands the range out); a
 * segment that has been joined must be drained (nvn_rec_seg_done) before it is used again.
 */
void nvn_rec_seg_reset(nvn_rec_seg *s, VkCommandBuffer cb);
/** @brief The calling thread's VK() calls go to s until nvn_rec_seg_end (worker threads). */
void nvn_rec_seg_begin(nvn_rec_seg *s);
void nvn_rec_seg_end(void);
/** @brief Whether the calling thread records into a segment. */
bool nvn_rec_seg_active(void);
/**
 * @brief Whether s holds all of its range's calls: false when a call could not be encoded (another command buffer or a
 * record too big; nothing reached the driver), and then s must not be joined: the owner replays the range in place. A
 * vkCmd* with no encoder, a command buffer's begin, end or reset, or a call that drains the recorder made while a
 * thread records into a segment is a fault of the range's split: it is reported and the process stops, since the
 * call reached the driver out of order.
 */
bool nvn_rec_seg_ok(const nvn_rec_seg *s);
/** @brief The hash of s's calls and their arguments as encoded (what check mode hashes), to compare two segments. */
uint64_t nvn_rec_seg_hash(const nvn_rec_seg *s);
/** @brief Calls encoded in s. */
uint32_t nvn_rec_seg_calls(const nvn_rec_seg *s);
/** @brief On the thread that records the batch: puts s's calls into the batch after every call before (false: not ready). */
bool nvn_rec_seg_join(nvn_rec_seg *s);
/* Owner only, no recorder calls between prepare and publish. Kick after commit. */
bool nvn_rec_seg_prepare(nvn_rec_seg *s);
void nvn_rec_pool_point(void);
bool nvn_rec_insert_pool(nvn_rec_seg *s, uint32_t n, const VkWriteDescriptorSet *wr);
void nvn_rec_seg_seal(nvn_rec_seg *s);
void nvn_rec_seg_publish(nvn_rec_seg *s);
void nvn_rec_kick(void);
#ifdef RL_CHECKS
void nvn_diff_stream(uint32_t index);
void nvn_diff_readback(const uint8_t *mem);
void nvn_diff_submit(uint64_t seq, bool chunk);
#endif
/**
 * @brief Before s joins: adds base to the query index of every vkCmdBeginQuery, vkCmdEndQuery and vkCmdWriteTimestamp
 * in s on pool (a range's queries were numbered from 0 within the range; nvn_counters_ctx_join).
 */
void nvn_rec_seg_rebase_query(nvn_rec_seg *s, VkQueryPool pool, uint32_t base);
/**
 * @brief Before s joins: every buffer reference to virt in s (vertex and index binds, indirect draws, buffer copies, the
 * draws' descriptor buffer writes) becomes real at its offset plus base. False if a typed field cannot be moved.
 * Never interpret data, padding or handles of other types as buffers.
 */
bool nvn_rec_seg_rebase_buffer(nvn_rec_seg *s, VkBuffer virt, VkBuffer real, uint64_t base);
/** @brief Whether the recorder has made every call of joined segment s (it may be reset or freed). */
bool nvn_rec_seg_done(const nvn_rec_seg *s);

/** @brief The recorder's counts since the start. */
typedef struct nvn_rec_stats {
    /** @brief Batches started with the recorder, calls encoded, calls made at once, drains that waited, waits for the recorder. */
    uint64_t batches, calls, direct, drains, waits;
    /** @brief Calls on another command buffer while a batch was recorded, and check-mode batches whose hashes differed. */
    uint64_t others, mismatches;
} nvn_rec_stats;
void nvn_rec_stats_get(nvn_rec_stats *out);
/** @brief Every 300 presents, logs the recorder's counts per present and what drained it most (when it ran). */
void nvn_rec_report(uint64_t presents);
void nvn_rec_drain_summary(char *top, size_t cap, const uint64_t *now, const uint64_t *before);

/**
 * @brief Test hook: sets the switch (-1 reads RELIFT_NVN_RECORDER, 0 off, 1 on, 2 check) and, in check mode, whether
 * the calls go through the ring and thread (else they are encoded, hashed and run at once).
 */
void nvn_rec_test_mode(int mode, bool ring);
/** @brief Test hook: the encode hashes of the last check-mode batches (at most max, oldest first), then forgets them. */
uint32_t nvn_rec_test_hashes(uint64_t *out, uint32_t max);

#endif
