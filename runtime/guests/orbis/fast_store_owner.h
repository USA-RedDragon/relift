/** @file fast_store_owner.h
 * @brief Detached fixture for one complete draw with one private XYZ log. */
#ifndef RELIFT_ORBIS_FAST_STORE_OWNER_H
#define RELIFT_ORBIS_FAST_STORE_OWNER_H

#include "ps_draw_owner.h"
#include "ps_refill_colors.h"
#include <stdatomic.h>

typedef struct rl_fast_store_owner rl_fast_store_owner;

typedef struct {
    uint32_t index, data[3];
} rl_fast_issue;

typedef struct {
    uint32_t groups, waves, capacity, descriptor[4];
    uint64_t mask[2];
    rl_fast_issue issue[128];
    uint64_t picture;
    size_t bytes;
} rl_fast_store_plan;

/** @brief Call unlocked before any read. Supply every input and two exact
 * targets in VA order. The fixture owns queue order, stable modes and external
 * exclusion through retirement. Issue masks and values are independent pins
 * indexed by wave * 64 + lane. Keep the returned handle private and unique. */
const char *rl_fast_store_begin(rl_fast_store_owner **out, rl_ps_ownership mode, const rl_fast_store_plan *plan,
                                const rl_ps_draw_range *ranges, unsigned count);

/** @brief Consume once even on failure. Clean asserts both fences, coherent
 * readback and all status checks. Pass the private count + capacity * 11 word
 * tail and a tight, final picture, immutable until return. Sticky cancellation
 * is sampled under the VM lock. NULL means both outputs committed. */
const char *rl_fast_store_finish(rl_fast_store_owner **handle, bool clean, const atomic_bool *cancelled,
                                 const uint32_t *tail, size_t words, const void *picture, size_t bytes);

#endif
