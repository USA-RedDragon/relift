#include "ps_answer.h"

static const char *ps_answer_address(const rl_ps_launch *l, const rl_ps_request *q, uint32_t attempt, uint64_t *va)
{
    if (q->claimed != 1 || q->kind != RL_PS_NEED_BYTES || q->site)
        return "PS answer request";
    if ((((uint64_t)q->epoch_hi << 32) | q->epoch_lo) != l->epoch)
        return "PS answer epoch";
    if (q->attempt != attempt)
        return "PS answer attempt";
    if (q->root != l->root || q->version != l->version)
        return "PS retry source mismatch";
    if (q->words != l->words)
        return "PS retry count";
    uint64_t base = ((uint64_t)l->user[l->root + 1] << 32) | l->user[l->root];
    rl_ps_site site = { .offset = l->offset };
    return ps_checked_address(&site, q, l->words * 4, base, l->extent, 0, va);
}

static const char *ps_answer_current(const rl_ps_launch *l)
{
    if (!l || l->ownership != RL_PS_ISOLATED_FIXTURE)
        return "PS answer ownership";
    if (!l->epoch || l->attempt > l->repeats || l->repeats > RL_PS_REPEATS ||
        l->users > 32 || l->root > 30 || (l->root & 1) || l->root + 2 > l->users ||
        ((l->written >> l->root) & 3) != 3 || (l->offset & ~0xffffcu) ||
        !l->words || l->words > RL_PS_WORD_LIMIT || (l->words & (l->words - 1)))
        return "PS answer launch";
    const char *reason = rl_ps_draw_owned_locked(l->owner);
    if (reason || !l->resident)
        return reason;
    const rl_ps_request *q = &l->resident->answer.request;
    uint64_t va;
    if (q->attempt >= l->attempt || ps_answer_address(l, q, q->attempt, &va) ||
        !rl_ps_read_match_locked(va, l->words * 4, l->resident->token))
        return "PS answer changed";
    return NULL;
}

const char *rl_ps_answer_view_locked(const rl_ps_launch *l, uint32_t view[33])
{
    if (!view)
        return "PS answer view";
    const char *reason = ps_answer_current(l);
    if (reason)
        return reason;
    uint32_t header[] = { (uint32_t)l->epoch, (uint32_t)(l->epoch >> 32), l->attempt, l->version, l->extent };
    memcpy(view, header, sizeof header);
    memset(view + 5, 0, 28 * sizeof *view);
    if (l->resident) {
        rl_ps_request stamped = l->resident->answer.request;
        stamped.attempt = l->attempt;
        memcpy(view + 5, &stamped, sizeof stamped);
        memcpy(view + 17, l->resident->answer.data, l->words * sizeof *view);
    }
    return NULL;
}

static const char *ps_answer_copy(const rl_ps_launch *l, const rl_ps_request *q, rl_ps_receipt *out)
{
    uint64_t va;
    const char *reason = ps_answer_address(l, q, l->attempt, &va);
    if (reason)
        return reason;
    if (l->resident)
        return "PS retry no progress";
    if (l->repeats >= RL_PS_REPEATS)
        return "PS retry limit 32";
    unsigned bytes = l->words * 4;
    rl_orbis_ps_read_span span;
    reason = ps_checked_span_locked(va, bytes, &span);
    if (reason)
        return reason;
    for (unsigned i = 0; i < l->owner->count; ++i) {
        const rl_ps_draw_witness *w = &l->owner->ranges[i];
        if (w->range.target && w->lifetime == span.lifetime && w->offset < span.offset + bytes &&
            span.offset < w->offset + w->range.bytes)
            return "PS read target alias";
    }
    out->answer.request = *q;
    reason = ps_checked_copy_locked(va, bytes, &span, &out->token, out->answer.data);
    return reason ? reason : rl_ps_draw_owned_locked(l->owner);
}

rl_ps_reply rl_ps_answer_locked(const rl_ps_launch *l, const rl_ps_request *q, const uint32_t *terminal)
{
    static const rl_ps_request empty;
    rl_ps_receipt receipt = { 0 };
    const char *reason = NULL;
    if (!terminal)
        reason = "PS retry missing terminal";
    else if (*terminal)
        reason = "PS read shader fault";
    else if (!q)
        reason = "PS retry missing request";
    else
        reason = ps_answer_current(l);
    if (!reason && !memcmp(q, &empty, sizeof empty))
        return (rl_ps_reply){ .action = RL_PS_COMPLETE };
    if (!reason)
        reason = ps_answer_copy(l, q, &receipt);
    if (reason)
        return (rl_ps_reply){ .action = RL_PS_STOP, .stop = reason };
    return (rl_ps_reply){ .action = RL_PS_REPEAT, .receipt = receipt };
}
