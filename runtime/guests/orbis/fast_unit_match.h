/** @file fast_unit_match.h
 * @brief Detached authored Wave64 comparison, never a point match or a lease. */
#ifndef RL_ORBIS_FAST_UNIT_MATCH_H
#define RL_ORBIS_FAST_UNIT_MATCH_H

#include "fast_unit_pin.h"
#include "fast_writer.h"

/** @brief Authored POS0 entry, not derived from a compiler requirement mask.
 * All lanes are explicit, including lanes not read by the shader. */
typedef struct {
    uint32_t user_count, users[9], values[9];
    uint32_t valid, index, s3, exec_lo, exec_hi, scc, vcc_lo, vcc_hi, row_count;
    rl_fast_vector vectors[5];
} rl_fast_unit_start;

/** @brief Independent full stream copies including the final AUTO. The owner
 * supplies a non-reused mapping generation covering commands, header and code,
 * changed on any remap even if all addresses and bytes remain identical. */
typedef struct {
    uint64_t mapping, address;
    rl_fast_words commands;
} rl_fast_unit_stream;

/** @brief Freeze one isolated author-owned session, including both PM4 walks,
 * from before creation until retirement. Run the writer-attached prefix up to
 * but excluding AUTO, then replay the same immutable stream on a fresh PM4
 * object through its prepared callback. creation contains the prefix receipt
 * and copies. Capture relocated and bound again for the second observation.
 * Supply complete disjoint readable host spans, an independent authored start
 * seal, the actual inputs and the sole trusted compiler fixture and offer. */
typedef struct {
    bool ordinary_hit, no_system_debugger, exports_enabled;
    const rl_fast_unit_pin *pin, *offer;
    size_t pins, offers;
    const rl_orbis_pm4 *history;
    const rl_fast_creation *creation;
    rl_fast_unit_stream prefix, prepared;
    rl_fast_words relocated, bound;
    rl_fast_unit_group group;
    const rl_fast_unit_start *sealed, *start;
} rl_fast_unit_input;

enum { RL_FAST_UNIT_SEPARATE_OBSERVATIONS = 1 };

/** @brief Borrow only the trusted pin. The open obligation cannot be discharged
 * by comparing two observations. Never consume this for a live draw. */
typedef struct {
    uint32_t open;
    const rl_fast_unit_pin *pin;
    const rl_fast_variant *variant;
    rl_fast_unit_launch snapshot;
    rl_fast_unit_start start;
} rl_fast_unit_match;

/** @brief NULL commits a private fixture comparison. On refusal out is untouched.
 * No guest reads, resource authority, execution, publication or draw. */
const char *rl_orbis_fast_unit_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                     const rl_orbis_pm4_draw *draw, const rl_fast_unit_input *input,
                                     rl_fast_unit_match *out);

#endif
