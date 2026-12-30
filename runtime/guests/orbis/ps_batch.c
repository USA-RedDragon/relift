#include "ps_batch.h"

#include <string.h>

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
                               uint64_t answered, unsigned repeats)
{
    const size_t stride = sizeof(rl_ps_request) / sizeof *words;
    if (site_count > RL_PS_SITE_LIMIT || (answered >> site_count) ||
        repeats > RL_PS_REPEATS || attempt > RL_PS_REPEATS)
        return (rl_ps_batch){ .error = RL_PS_BATCH_LIMIT };
    if (!words || length != 1 + stride * site_count || (!sites && site_count))
        return (rl_ps_batch){ .error = RL_PS_BATCH_LENGTH };
    if (words[0] != 2)
        return (rl_ps_batch){ .error = RL_PS_BATCH_VERSION };

    unsigned resident = 0;
    for (uint64_t bits = answered; bits; bits &= bits - 1)
        ++resident;
    if (resident > RL_PS_REPEATS)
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
        if (answered & (UINT64_C(1) << slot))
            return (rl_ps_batch){ .error = RL_PS_BATCH_ANSWERED };
        if (!matches(&q, &sites[slot]))
            return (rl_ps_batch){ .error = RL_PS_BATCH_FIELDS };
        if (resident + batch.count >= RL_PS_REPEATS || repeats == RL_PS_REPEATS || attempt == RL_PS_REPEATS)
            return (rl_ps_batch){ .error = RL_PS_BATCH_LIMIT };
        batch.sites[batch.count++] = slot;
    }
    return batch;
}

bool rl_ps_batch_complete(const rl_ps_batch *batch)
{
    return batch->error == RL_PS_BATCH_OK && !batch->count;
}
