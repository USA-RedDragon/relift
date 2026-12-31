/** @file pix1_pack.h
 * @brief Detached PIX1 table encoder for little-endian hosts. */
#ifndef RL_ORBIS_PIX1_PACK_H
#define RL_ORBIS_PIX1_PACK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { RL_PIX1_ROWS = 64, RL_PIX1_SLOTS = 16, RL_PIX1_EXACT_MAX = 128, RL_PIX1_PREFIX = 48,
       RL_PIX1_ROW_WORDS = 5, RL_PIX1_PAIR_WORDS = 14 };

typedef struct {
    uint64_t addr, bytes, version;
    const void *copy;
} rl_pix1_range;

/** @brief Pinned combined binding token, not a pointer to guest storage. */
typedef struct {
    uint32_t use_id, image[8], sampler[4];
    uint64_t view, version;
} rl_pix1_pair;

typedef struct {
    uint32_t users[32], written, range_capacity, slot_capacity, use_count;
    uint32_t range_count, pair_count, max_storage_bytes;
    const rl_pix1_range *ranges;
    const rl_pix1_pair *pairs;
} rl_pix1_source;

typedef struct {
    uint32_t header[RL_PIX1_PREFIX + RL_PIX1_ROWS * RL_PIX1_ROW_WORDS];
    uint32_t directory[RL_PIX1_EXACT_MAX * RL_PIX1_PAIR_WORDS];
    uint32_t fault, header_words, directory_words, memory_bytes, slot_count;
    uint64_t versions[RL_PIX1_ROWS];
    struct { uint64_t view, version; } slots[RL_PIX1_EXACT_MAX];
} rl_pix1_packed;

/** @brief Internal wire writer for one validated, active binding. */
static inline void rl_pix1_write_slot(rl_pix1_packed *out, uint32_t i, const rl_pix1_pair *p)
{
    uint32_t *row = out->directory + RL_PIX1_PAIR_WORDS * i;
    row[0] = p->use_id;
    row[1] = 1;
    memcpy(row + 2, p->image, sizeof p->image);
    memcpy(row + 10, p->sampler, sizeof p->sampler);
    out->slots[i].view = p->view;
    out->slots[i].version = p->version;
}

/** @brief Return NULL on success or a static refusal without changing either output.
 * Supply stable authorized spans and typed pairs, zero unwritten users and
 * non-overlapping input/output storage. Bind only the returned lengths at
 * 0 (header), 1 (memory), 7 (directory if present), 137 (one fault word).
 * For R=0 memory holds one inert word. Supply typed inert bindings after
 * slot_count through K. The caller owns all pins and freshness checks. */
const char *rl_pix1_pack(const rl_pix1_source *source, void *memory, size_t capacity, rl_pix1_packed *out);

#endif
