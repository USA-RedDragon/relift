#include "ps_batch.h"

#include <string.h>

rl_ps_batch_layout rl_ps_batch_sizes(size_t sites)
{
    const size_t record = sizeof(rl_ps_request) / sizeof(uint32_t);
    const size_t slot = record + RL_PS_WORD_LIMIT;
    if (sites > RL_PS_BATCH_SITES || sites > (SIZE_MAX / sizeof(uint32_t) - 5) / slot)
        return (rl_ps_batch_layout){ 0 };
    return (rl_ps_batch_layout){ 1 + sites * record, 5 + sites * slot };
}

static const uint32_t *payload(const rl_ps_answer *answers, rl_ps_site_set live, const rl_ps_request *q,
                               rl_ps_source src, unsigned width)
{
    if (!src.producer || src.producer > q->site || !rl_ps_has_site(live, src.producer - 1))
        return NULL;
    const rl_ps_answer *a = &answers[src.producer - 1];
    if (a->request.attempt >= q->attempt || src.word + width > a->request.words)
        return NULL;
    return a->data + src.word;
}

#include "ps_math.inc"

static rl_ps_batch_error resolve(const rl_ps_request *q, const rl_ps_site *s,
                                 const rl_ps_answer *answers, rl_ps_site_set live, math_state *math)
{
    if (!answers && (s->source.producer || s->delta.producer || s->buffer || s->launch_delta))
        return RL_PS_BATCH_FIELDS;
    if (!s->words || s->words > RL_PS_WORD_LIMIT || (s->words & (s->words - 1)))
        return RL_PS_BATCH_FIELDS;
    uint64_t base = s->base;
    uint32_t delta = s->launch_delta, extent = s->extent;
    if (math) {
        uint32_t result[5] = { 0 };
        if (!math_address(math, q, answers, live, result))
            return RL_PS_BATCH_DEPENDENCY;
        base = ((uint64_t)result[1] << 32) | result[0];
        if (s->buffer && extent > result[2])
            extent = result[2];
        delta = result[4];
    }
    if (s->source.producer) {
        const uint32_t *p = payload(answers, live, q, s->source, s->buffer ? 4 : 2);
        if (!p)
            return RL_PS_BATCH_DEPENDENCY;
        base = ((uint64_t)p[1] << 32) | p[0];
        if (s->buffer)
            extent = p[2];
    }
    if (s->delta.producer) {
        const uint32_t *p = payload(answers, live, q, s->delta, 1);
        if (!p)
            return RL_PS_BATCH_DEPENDENCY;
        delta = *p;
    }
    const uint64_t limit = UINT64_C(1) << 48;
    if (s->buffer) {
        if ((base >> 48) > 1)
            return RL_PS_BATCH_FIELDS;
        base &= limit - 1;
    }
    if (!base || s->offset >= (1u << 20) || ((base | s->offset | delta) & 3) || delta > INT32_MAX - s->offset)
        return RL_PS_BATCH_FIELDS;
    uint32_t offset = s->offset + delta;
    uint32_t end = offset + 4 * s->words;
    if (end > extent || base > limit - end)
        return RL_PS_BATCH_FIELDS;
    if (q->kind != RL_PS_NEED_BYTES || q->root != s->root || q->version != s->version ||
        q->offset != offset || q->words != s->words || (((uint64_t)q->hi << 32) | q->lo) != base + offset)
        return RL_PS_BATCH_FIELDS;
    return RL_PS_BATCH_OK;
}

static rl_ps_batch decode(const uint32_t *words, size_t length, const rl_ps_site *sites,
                               size_t site_count, uint64_t epoch, uint32_t attempt,
                               rl_ps_site_set answered, unsigned repeats, const rl_ps_answer *answers,
                               math_state *math)
{
    const size_t stride = sizeof(rl_ps_request) / sizeof *words;
    rl_ps_batch_layout layout = rl_ps_batch_sizes(site_count);
    if (!layout.request_words || repeats > RL_PS_REPEATS || attempt > RL_PS_REPEATS)
        return (rl_ps_batch){ .error = RL_PS_BATCH_LIMIT };
    if (!words || length != layout.request_words || (!sites && site_count))
        return (rl_ps_batch){ .error = RL_PS_BATCH_LENGTH };
    if (words[0] != 2)
        return (rl_ps_batch){ .error = RL_PS_BATCH_VERSION };

    unsigned resident = 0;
    for (unsigned i = 0; i < sizeof answered.bits / sizeof *answered.bits; ++i) {
        uint64_t bits = answered.bits[i];
        size_t first = i * 64;
        size_t valid = first < site_count ? site_count - first : 0;
        if (valid < 64 && (bits >> valid))
            return (rl_ps_batch){ .error = RL_PS_BATCH_LIMIT };
        for (; bits; bits &= bits - 1)
            ++resident;
    }
    if (resident > RL_PS_BATCH_ANSWERS)
        return (rl_ps_batch){ .error = RL_PS_BATCH_LIMIT };

    const rl_ps_request empty = { 0 };
    rl_ps_batch batch = { 0 };
    for (unsigned slot = 0; slot < site_count; ++slot) {
        if (answers && rl_ps_has_site(answered, slot)) {
            const rl_ps_request *prior = &answers[slot].request;
            if (prior->claimed != 1 || prior->site != slot || prior->attempt >= attempt ||
                (((uint64_t)prior->epoch_hi << 32) | prior->epoch_lo) != epoch ||
                resolve(prior, &sites[slot], answers, answered, math) != RL_PS_BATCH_OK)
                return (rl_ps_batch){ .error = RL_PS_BATCH_DEPENDENCY };
        }
        rl_ps_request q;
        memcpy(&q, words + 1 + stride * slot, sizeof q);
        if (!memcmp(&q, &empty, sizeof q))
            continue;
        if (q.claimed != 1 || !q.kind || !q.words || !(q.lo | q.hi))
            return (rl_ps_batch){ .error = RL_PS_BATCH_PARTIAL };
        if (q.site != slot)
            return (rl_ps_batch){ .error = RL_PS_BATCH_SLOT };
        if ((((uint64_t)q.epoch_hi << 32) | q.epoch_lo) != epoch)
            return (rl_ps_batch){ .error = RL_PS_BATCH_EPOCH };
        if (q.attempt != attempt)
            return (rl_ps_batch){ .error = RL_PS_BATCH_ATTEMPT };
        if (rl_ps_has_site(answered, slot))
            return (rl_ps_batch){ .error = RL_PS_BATCH_ANSWERED };
        rl_ps_batch_error error = resolve(&q, &sites[slot], answers, answered, math);
        if (error != RL_PS_BATCH_OK)
            return (rl_ps_batch){ .error = error };
        if (resident + batch.count >= RL_PS_BATCH_ANSWERS ||
            repeats == RL_PS_REPEATS || attempt == RL_PS_REPEATS)
            return (rl_ps_batch){ .error = RL_PS_BATCH_LIMIT };
        batch.sites.bits[slot / 64] |= UINT64_C(1) << (slot % 64);
        ++batch.count;
    }
    return batch;
}

rl_ps_batch rl_ps_batch_decode(const uint32_t *words, size_t length, const rl_ps_site *sites,
                               size_t site_count, uint64_t epoch, uint32_t attempt,
                               rl_ps_site_set answered, unsigned repeats)
{
    return decode(words, length, sites, site_count, epoch, attempt, answered, repeats, NULL, NULL);
}

rl_ps_batch rl_ps_batch_roots(const uint32_t *words, size_t length, const rl_ps_site *sites,
                               size_t site_count, uint64_t epoch, uint32_t attempt,
                               rl_ps_site_set answered, unsigned repeats, const rl_ps_answer *answers)
{
    if (!answers && site_count)
        return (rl_ps_batch){ .error = RL_PS_BATCH_DEPENDENCY };
    return decode(words, length, sites, site_count, epoch, attempt, answered, repeats, answers, NULL);
}

rl_ps_batch rl_ps_batch_math(const uint32_t *words, size_t length, const rl_ps_site *sites,
                             size_t site_count, uint64_t epoch, uint32_t attempt,
                             rl_ps_site_set answered, unsigned repeats, const rl_ps_answer *answers,
                             const rl_ps_math *math)
{
    if (!answers || !sites || !site_count || site_count > RL_PS_BATCH_SITES)
        return (rl_ps_batch){ .error = RL_PS_BATCH_DEPENDENCY };
    math_state state = { 0 };
    rl_ps_batch_error error = math_prepare(&state, math, sites, site_count);
    if (error != RL_PS_BATCH_OK)
        return (rl_ps_batch){ .error = error };
    return decode(words, length, sites, site_count, epoch, attempt, answered, repeats, answers, &state);
}

bool rl_ps_batch_complete(const rl_ps_batch *batch)
{
    return batch->error == RL_PS_BATCH_OK && !batch->count;
}
