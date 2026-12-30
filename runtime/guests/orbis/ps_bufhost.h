#ifndef RELIFT_ORBIS_PS_BUFHOST_H
#define RELIFT_ORBIS_PS_BUFHOST_H

#include "ps_refill.h"

enum { RL_PS_BUF_USES = 16, RL_PS_BUF_DIRECTORY = 4 * RL_PS_BUF_USES, RL_PS_BUF_RECORD = 14 };

typedef enum rl_ps_buf_error {
    RL_PS_BUF_OK, RL_PS_BUF_LIMIT, RL_PS_BUF_LENGTH, RL_PS_BUF_CLAIM, RL_PS_BUF_DUPLICATE,
    RL_PS_BUF_SOURCE, RL_PS_BUF_MISSING, RL_PS_BUF_EMPTY, RL_PS_BUF_SWIZZLE, RL_PS_BUF_CONTROL,
    RL_PS_BUF_ADDRESS, RL_PS_BUF_LAYOUT, RL_PS_BUF_STALE, RL_PS_BUF_UNMAPPED
} rl_ps_buf_error;

/** @brief Frozen CheckedBuffer. Site names the consumer, not the scalar producer.
 * Producer zero selects launch at descriptor; otherwise use producer-1 and word.
 */
typedef struct rl_ps_buf_recipe {
    uint32_t site, descriptor, kind, end;
    rl_ps_source source;
} rl_ps_buf_recipe;

typedef struct rl_ps_buf_need {
    uint64_t epoch, va;
    uint32_t attempt, site, version, descriptor[4], bytes;
} rl_ps_buf_need;

typedef struct rl_ps_buf_copy {
    rl_ps_buf_need need;
    const uint8_t *data;
    size_t length;
    uint32_t validated_attempt;
} rl_ps_buf_copy;

/** @brief Disjoint private CPU storage only. Recipe and copies have uses entries in
 * compiler order. Zero initialize each unanswered copy. Data starts with the trusted
 * five-word header and sites validated scalar slots of 28 words, never GPU readback.
 * Repeats includes restarts. Stamp validated_attempt only after owner revalidation.
 * Memory capacity in words includes the directory and respects device limits.
 */
typedef struct rl_ps_buf_view {
    const uint32_t *launch;
    size_t user_words, sites, uses;
    uint32_t repeats;
    const rl_ps_buf_recipe *recipe;
    const rl_ps_buf_copy *copies;
    uint32_t *data, *memory;
    size_t data_words, capacity, used;
} rl_ps_buf_view;

/** @brief After fence, invalidate and terminal check, decode a singleton kind 2 miss.
 * Success describes a required range, not permission to read it. The owner must
 * check mappings, ordering, versions, physical exclusions and the global repeat
 * budget before supplying an exact private copy. On restart discard every copy.
 */
rl_ps_buf_error rl_ps_buf_request(const rl_ps_buf_view *v, const rl_ps_request *q, rl_ps_buf_need *need);

/** @brief Rebuild binding 134 and the suffix of 136 from revalidated immutable
 * snapshots. Bind only used words at ABI base zero, only on success. No guest I/O.
 */
rl_ps_buf_error rl_ps_buf_pack(rl_ps_buf_view *v);

#endif
