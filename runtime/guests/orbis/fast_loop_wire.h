/** @file fast_loop_wire.h
 * @brief Detached cyclic FAST v1 reader. No catalog lookup or live evidence. */
#ifndef RL_ORBIS_FAST_LOOP_WIRE_H
#define RL_ORBIS_FAST_LOOP_WIRE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief Wire order. Each field is a little-endian word count then that
 * many words. Options absent iff empty. Map rows are register,value; lane
 * rows register,low,high. Variants are wave count, eight layout words and
 * the complete compute module. Duties use ordered IDs 1..18 plus 19 for
 * opaque context. No implicit native layout or host alignment. */
enum rl_fast_loop_field {
    RL_FL_DOMAIN, RL_FL_HEADER, RL_FL_PAYLOAD, RL_FL_REACHABLE, RL_FL_SH, RL_FL_CONTEXT,
    RL_FL_USERS, RL_FL_ENTRY, RL_FL_OMITTED, RL_FL_ROWS, RL_FL_RANGES, RL_FL_MATH,
    RL_FL_KEY, RL_FL_EXTENSION, RL_FL_STATE, RL_FL_DUTIES, RL_FL_READER, RL_FL_ONE,
    RL_FL_TWO, RL_FL_BODY, RL_FL_READS, RL_FL_GUARDS, RL_FL_WAITS, RL_FL_CLIP, RL_FL_COUNT
};

/** @brief BODY: version, declared[2], reserved[2], SGPR/VGPR/LDS limits,
 * barrier, allocation, root/limit faults, worker/end bases, group/status/success.
 * READS: node, root pair, descriptor, offset, destination. GUARDS: header,
 * exit, latch, root, bound, start, turns, read index. WAITS: node, word.
 * CLIP: target, mask, done, format, output, clip/param offsets, param count,
 * required feature, distances, vertex output and fragment input components. */
typedef struct {
    const uint8_t *bytes;
    size_t count;
} rl_fast_loop_span;

typedef struct {
    const uint32_t *words;
    size_t count;
} rl_fast_loop_native;

typedef struct {
    uint32_t profile;
    rl_fast_loop_native fields[RL_FL_COUNT];
} rl_fast_loop_pin;

typedef struct {
    uint32_t profile;
    rl_fast_loop_span fields[RL_FL_COUNT];
} rl_fast_loop_view;

static inline uint32_t rl_fast_loop_le(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/** @brief Only for an index below count in a successfully read view. */
static inline uint32_t rl_fast_loop_word(const rl_fast_loop_span *s, size_t index)
{
    return rl_fast_loop_le(s->bytes + 4 * index);
}

/** @brief Require a trusted, independently compiled native pin with readable
 * spans. Keep pin, bytes and output disjoint, bytes immutable throughout the
 * view lifetime. Return NULL only for exactly one complete matching record.
 * The pin supplies the order and full extent of every field; never fabricate
 * it from the offer. No allocations or writes to out on refusal. */
static inline const char *rl_fast_loop_read(const rl_fast_loop_pin *pin, const uint8_t *bytes,
                                            size_t n, rl_fast_loop_view *out)
{
    if (!pin || !bytes || !out || n < 12 || n % 4)
        return "FAST loop wire field";
    if (memcmp(bytes, "FSLP", 4) || rl_fast_loop_le(bytes + 4) != 1)
        return "FAST loop wire version";
    rl_fast_loop_view v = {0};
    v.profile = rl_fast_loop_le(bytes + 8);
    if (v.profile == 3)
        return "FAST loop wire plain profile unavailable";
    if ((v.profile != 1 && v.profile != 2) || v.profile != pin->profile)
        return "FAST loop wire profile";
    bytes += 12;
    n -= 12;
    for (size_t k = 0; k < RL_FL_COUNT; k++) {
        const rl_fast_loop_native *a = &pin->fields[k];
        if (n < 4 || rl_fast_loop_le(bytes) != a->count || a->count > (n - 4) / 4 ||
            (a->count && !a->words))
            return "FAST loop wire extent";
        bytes += 4;
        n -= 4;
        v.fields[k] = (rl_fast_loop_span){bytes, a->count};
        for (size_t i = 0; i < a->count; i++)
            if (rl_fast_loop_word(&v.fields[k], i) != a->words[i])
                return "FAST loop wire field";
        bytes += a->count * 4;
        n -= a->count * 4;
    }
    if (n)
        return "FAST loop wire trailing data";
    const rl_fast_loop_native *p = pin->fields;
    if (p[RL_FL_DOMAIN].count != 5 || p[RL_FL_DOMAIN].words[0] != 1 ||
        p[RL_FL_BODY].count != 17 || p[RL_FL_BODY].words[0] != 1 ||
        p[RL_FL_STATE].count != 7 || p[RL_FL_KEY].count != 9 ||
        p[RL_FL_CLIP].count != (v.profile == 2 ? 12u : 0u))
        return "FAST loop wire contract";
    uint32_t abi = p[RL_FL_STATE].words[2];
    if ((abi != 2 && abi != 3) || p[RL_FL_EXTENSION].count != (abi == 3 ? 4u : 0u))
        return "FAST loop wire publication";
    for (size_t k = RL_FL_ONE; k <= RL_FL_TWO; k++)
        if (p[k].count < 10 || p[k].words[0] != k - RL_FL_ONE + 1 ||
            p[k].words[1] < 1 || p[k].words[1] > 4)
            return "FAST loop wire variant";
    *out = v;
    return NULL;
}

#endif
