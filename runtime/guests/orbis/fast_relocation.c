/** @file fast_relocation.c
 * @brief Detached inverse check of h_sceAgcCreateShader for the FAST GS profile. */
#include "fast_relocation.h"
#include "agc_shader_layout.h"
#include <string.h>

typedef struct {
    uint64_t base, size;
    struct { uint64_t start, end; } spans[11];
    unsigned count;
} fast_tables;

static bool relocate(fast_tables *t, uint64_t field, uint64_t *value, uint64_t bytes, unsigned align)
{
    if (!*value)
        return !bytes;
    if (*value > t->size - field)
        return false;
    uint64_t at = field + *value;
    if (at < sizeof(agc_shader_header) || bytes > t->size - at || (at & (align - 1)))
        return false;
    if (bytes) {
        for (unsigned i = 0; i < t->count; ++i)
            if (at < t->spans[i].end && at + bytes > t->spans[i].start)
                return false;
        t->spans[t->count].start = at;
        t->spans[t->count++].end = at + bytes;
    }
    *value = t->base + at;
    return true;
}

static const char *registers(const uint32_t *pairs, unsigned count, const uint32_t expected[][2],
                             unsigned required, bool sh, bool extended)
{
    enum { CHECKSUM = 0x80 };
    unsigned matched = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t reg = pairs[2 * i];
        if (extended && sh && reg == CHECKSUM)
            continue;
        for (unsigned j = 0; j < i; ++j)
            if (pairs[2 * j] == reg)
                return "FAST geometry duplicate register";
        unsigned j = 0;
        while (j < required && expected[j][0] != reg)
            ++j;
        if (j == required) {
            if (sh) {
                if (reg != CHECKSUM)
                    return "FAST geometry unknown SH register";
                continue;
            }
            if (!extended && reg == 0x1ff)
                continue;
            if (extended && reg == 0x2ab)
                continue;
            if (reg != 0x291 && reg != 0x2ab && reg != 0x1ff && reg != 0x2ce)
                return "FAST geometry unknown CX register";
            if (!extended)
                return "FAST geometry missing register";
            if (pairs[2 * i + 1] != (reg == 0x291 ? 0x400801u : 128u))
                return "FAST geometry context launch";
            continue;
        }
        if (pairs[2 * i + 1] != expected[j][1])
            return "FAST geometry register pin";
        ++matched;
    }
    if (extended && sh && (count != 6 || pairs[4] != CHECKSUM || pairs[6] != CHECKSUM ||
                           pairs[8] != 0x8a || pairs[10] != 0x8b))
        return "FAST geometry checksum order";
    return matched == required ? NULL : "FAST geometry missing register";
}

static bool payload(rl_fast_words words, const rl_fast_candidate *pin)
{
    return words.data && words.count == pin->original.count &&
           !memcmp(words.data, pin->original.data, words.count * sizeof *words.data);
}

/** @brief The only edits after the fixed header are the five nested pointers
 * and the program pair. Compare every other byte including holes and padding. */
static bool matches(const uint8_t *before, const uint8_t *after, const agc_shader_header *h,
                    const agc_shader_user *user, size_t u, size_t sh, const uint32_t program[4])
{
    size_t first = u < sh ? u : sh, second = u < sh ? sh : u;
    size_t middle = first + (u < sh ? sizeof *user : 16);
    size_t last = second + (u < sh ? 16 : sizeof *user);
    return !memcmp(after, h, sizeof *h) && !memcmp(after + u, user, sizeof *user) &&
           !memcmp(after + sh, program, 16) &&
           !memcmp(before + sizeof *h, after + sizeof *h, first - sizeof *h) &&
           !memcmp(before + middle, after + middle, second - middle) &&
           !memcmp(before + last, after + last, h->size - last);
}

const char *rl_fast_relocation(const rl_fast_candidate *pin, rl_fast_words header,
                               const rl_fast_creation *record, rl_fast_evidence *out)
{
    if (!pin || !record || !out || pin->version != 1 || pin->stage != 2 || pin->wave_size != 64 ||
        pin->es_lo || pin->es_hi || !pin->original.data || !header.data ||
        header.count < sizeof(agc_shader_header) / 4 || header.count > UINT32_MAX / 4)
        return "FAST geometry pin";
    if (record->owners != 1 || !record->generation)
        return "FAST geometry owner";
    agc_shader_header h;
    memcpy(&h, header.data, sizeof h);
    if (h.magic != 0x34333231 || h.version != 24 || h.stage != 2 || h.code || h.sh_count < 2 ||
        h.special_size < 20 || h.size != header.count * 4 ||
        !h.length || (h.length & 3) || h.length / 4 != pin->original.count)
        return "FAST geometry header";
    const uint64_t limit = UINT64_C(1) << 48;
    uint64_t base = record->base, code = record->code;
    if (!base || (base & 7) || base > limit - h.size || !code || (code & 255) || code > limit - h.length ||
        (base < code + h.length && code < base + h.size))
        return "FAST geometry ranges";
    if (!record->original.data || record->original.count != header.count ||
        !record->relocated.data || record->relocated.count != header.count ||
        memcmp(header.data, record->original.data, h.size))
        return "FAST geometry creation";
    if (!payload(record->created, pin))
        return "FAST created geometry bytes";
    if (!payload(record->bound, pin))
        return "FAST bound geometry bytes";
    fast_tables t = { .base = base, .size = h.size };
    agc_shader_user user;
    if (!relocate(&t, 8, &h.user, sizeof user, 8) || !relocate(&t, 24, &h.cx, 8 * h.cx_count, 4) ||
        !relocate(&t, 32, &h.sh, 8 * h.sh_count, 4) || !relocate(&t, 40, &h.specials, h.special_size, 4) ||
        !relocate(&t, 48, &h.inputs, 4ull * h.input_count, 4) ||
        !relocate(&t, 56, &h.outputs, 4 * h.output_count, 4))
        return "FAST geometry tables";
    const uint8_t *before = (const uint8_t *)header.data;
    size_t u = h.user - base, sh = h.sh - base;
    memcpy(&user, before + u, sizeof user);
    for (unsigned i = 0; i < 5; ++i)
        if (!relocate(&t, u + 8 * i, &user.tables[i], 2 * user.counts[i], 2))
            return "FAST geometry user tables";
    const uint32_t *pairs = header.data + sh / 4;
    const uint32_t resources[][2] = {
        { 0xc8, 0 }, { 0xc9, 0 }, { 0x8a, pin->rsrc1 }, { 0x8b, pin->rsrc2 },
    };
    const uint32_t context[][2] = {
        { 0x1b1, pin->out_config }, { 0x1c2, pin->idx_format }, { 0x1c3, pin->pos_format },
        { 0x207, pin->vs_out_cntl }, { 0x2d3, pin->subgroup }, { 0x2e4, pin->gs_instance },
    };
    if (pairs[0] != 0xc8 || pairs[2] != 0xc9)
        return "FAST geometry register pin";
    if (!h.cx_count)
        return "FAST geometry missing register";
    const uint32_t *cx = header.data + (h.cx - base) / 4;
    bool extended = h.cx_count == 10;
    const char *stop = registers(cx, h.cx_count, context, 6, false, extended);
    if (!stop)
        stop = registers(pairs, h.sh_count, resources, 4, true, extended);
    if (stop)
        return stop;
    for (unsigned i = 0; i < 2; ++i)
        if (record->writer[i].generation != record->generation || record->writer[i].source != h.sh + 8 * i + 4)
            return "FAST geometry program writer";
    h.code = code;
    const uint32_t program[] = { 0xc8, (uint32_t)(code >> 8), 0xc9, (uint32_t)(code >> 40) };
    if (!matches(before, (const uint8_t *)record->relocated.data, &h, &user, u, sh, program))
        return "FAST geometry relocation";
    out->has_opaque_context = false;
    out->opaque_context = 0;
    for (unsigned i = 0; i < h.cx_count; ++i) {
        if (cx[2 * i] == 0x2ab) {
            out->has_opaque_context = true;
            out->opaque_context = cx[2 * i + 1];
        }
    }
    out->stage = h.stage;
    out->original = record->bound;
    out->es_lo = program[1];
    out->es_hi = program[3];
    out->relocation_proved = true;
    return NULL;
}
