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

static bool matches(const rl_ps_request *q, const rl_ps_site *s)
{
    if (s->source.producer || s->delta.producer || s->buffer || s->launch_delta)
        return false;
    if (!s->words || s->words > RL_PS_WORD_LIMIT || (s->words & (s->words - 1)))
        return false;
    if (!s->base || s->offset >= (1u << 20) || ((s->base | s->offset) & 3))
        return false;
    uint32_t end = s->offset + 4 * s->words;
    if (end > s->extent || s->base > (UINT64_C(1) << 48) - end)
        return false;
    return q->kind == RL_PS_NEED_BYTES && q->root == s->root && q->version == s->version &&
           q->offset == s->offset && q->words == s->words &&
           (((uint64_t)q->hi << 32) | q->lo) == s->base + s->offset;
}

rl_ps_batch rl_ps_batch_decode(const uint32_t *words, size_t length, const rl_ps_site *sites,
                               size_t site_count, uint64_t epoch, uint32_t attempt,
                               rl_ps_site_set answered, unsigned repeats)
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
        if (!matches(&q, &sites[slot]))
            return (rl_ps_batch){ .error = RL_PS_BATCH_FIELDS };
        if (resident + batch.count >= RL_PS_BATCH_ANSWERS ||
            repeats == RL_PS_REPEATS || attempt == RL_PS_REPEATS)
            return (rl_ps_batch){ .error = RL_PS_BATCH_LIMIT };
        batch.sites.bits[slot / 64] |= UINT64_C(1) << (slot % 64);
        ++batch.count;
    }
    return batch;
}

bool rl_ps_batch_complete(const rl_ps_batch *batch)
{
    return batch->error == RL_PS_BATCH_OK && !batch->count;
}
