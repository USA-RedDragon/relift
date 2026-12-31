/** @file fast_unit_reads.h
 * @brief Detached authored issue list and independent fixed-range proof. */
#ifndef RL_ORBIS_FAST_UNIT_READS_H
#define RL_ORBIS_FAST_UNIT_READS_H

#include "pix1_pack.h"
#include "ps_draw_owner.h"

enum { RL_UNIT_PAIR = 1, RL_UNIT_BUFFER, RL_UNIT_DWORD };

/** @brief One-based issue ordinal, logical user root and fixed nonnegative
 * immediate only. No register offset or indexing. DWORD is raw OOB3 with
 * one active lane; scalar issues count even with empty EXEC. */
typedef struct {
    uint32_t id, kind, word, offset, bytes;
    uint64_t exec, view;
    bool fixed;
} rl_unit_read_site;

typedef struct {
    uint64_t program, event;
    bool complete;
    uint32_t users, written, user[32], count, capacity;
    rl_unit_read_site site[RL_PIX1_ROWS];
} rl_unit_read_plan;

/** @brief Independent grant for this issue and its exact root. A proven
 * nonfetch carries only the view in span, never an authorized byte range. */
typedef struct {
    uint32_t id, root[4];
    bool fetch, allowed;
    rl_ps_draw_witness span;
} rl_unit_read_grant;

typedef struct {
    uint64_t program, event;
    uint32_t count;
    rl_ps_draw_witness target;
    rl_unit_read_grant grant[RL_PIX1_ROWS];
} rl_unit_read_proof;

/** @brief Sorted private FAST rows and exact bytes, not a launch header. */
typedef struct {
    uint32_t count, bytes, site[RL_PIX1_ROWS];
    uint64_t version[RL_PIX1_ROWS];
    uint32_t rows[RL_PIX1_ROWS][RL_PIX1_ROW_WORDS], data[RL_PIX1_ROWS * 16];
} rl_unit_read_set;

/** @brief Only for sealed authored storage. Supply a complete reached issue
 * list, ordered written words, independent same-event grants and an infallible
 * copy of exactly the witnessed bytes. Capacity limits packed payload bytes.
 * No live producer, lease or VM access.
 * Keep ctx disjoint from out. Refusal clears out and never calls read_payload. */
typedef void (*rl_unit_payload)(void *ctx, const rl_ps_draw_witness *w, void *dst);
const char *rl_fast_unit_reads(rl_unit_read_plan plan, rl_unit_read_proof proof,
                               rl_unit_payload read_payload, void *ctx, rl_unit_read_set *out);

#endif
