#include "ps_desc_image.h"

static bool copy_slice(const rl_ps_refill *r, rl_ps_desc_slice src, unsigned n, uint32_t *out)
{
    if (src.site >= r->site_count)
        return false;
    uint32_t words = r->sites[src.site].words;
    if (words > RL_PS_WORD_LIMIT || words < n || (words & (words - 1)) || src.first > words - n)
        return false;
    const uint32_t *data = NULL;
    for (unsigned i = 0; i < r->count; ++i) {
        if (r->entries[i].site != src.site)
            continue;
        if (data || r->entries[i].span.bytes != 4 * words)
            return false;
        data = r->entries[i].data + src.first;
    }
    if (!data)
        return false;
    memcpy(out, data, n * sizeof *out);
    return true;
}

static const char *unsupported(rl_ps_desc_op op, const uint32_t *t)
{
    if (op != RL_PS_SAMPLE_2D && op != RL_PS_LOAD_2D)
        return "PS descriptor needs prepared image";
    if (((t[1] >> 20) & 511) != 56)
        return "PS descriptor format";
    if ((t[1] & 0x200fff00u) || (t[2] & 0xf0003000u) != 0x80000000u ||
        t[3] != 0x90000facu || t[4] || t[5] || t[6] || t[7])
        return "PS descriptor layout";
    uint64_t base = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
    uint32_t width = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2));
    uint32_t height = 1 + ((t[2] >> 14) & 16383);
    uint64_t pitch = (width * 4 + 255) & ~255u;
    if (!base || pitch * height > (UINT64_C(1) << 48) - base)
        return "PS descriptor extent";
    if (op == RL_PS_SAMPLE_2D && (t[8] != ((1u << 27) | 18) || t[9] || t[10] || t[11]))
        return "PS descriptor sampler";
    return NULL;
}

static bool snapshot(const rl_ps_desc_plan *p, const rl_ps_desc_use *use, uint32_t *words)
{
    return copy_slice(p->bytes, use->image, 8, words) &&
           (rl_ps_desc_load(use->op) || copy_slice(p->bytes, use->sampler, 4, words + 8));
}

static const char *resolve(const rl_ps_desc_plan *p, const rl_ps_desc_use *use, rl_ps_desc_row *row)
{
    uint32_t *words = row->record + 6;
    if (!snapshot(p, use, words))
        return "PS descriptor bytes";
    uint64_t epoch = p->bytes->epoch;
    const rl_ps_desc_pin *match = NULL;
    bool prepared = false;
    for (unsigned i = 0; i < p->pin_count; ++i) {
        const rl_ps_desc_pin *pin = &p->pins[i];
        prepared |= pin->image != NULL;
        if (pin->epoch != epoch || pin->attempt != p->attempt || pin->version != p->version ||
            pin->op != use->op || memcmp(pin->words, words, sizeof pin->words))
            continue;
        if (match || !pin->pair.view || !pin->pair.sampler || pin->pair.view == p->inert.view)
            return "PS descriptor pin";
        if (pin->image && (use->op & RL_PS_MIMG)) {
            if (pin->image->source.op != use->op)
                return "PS descriptor prepared operation mismatch";
            if (!rl_ps_desc_view_matches(use->op, &pin->image->texture))
                return "PS descriptor prepared view mismatch";
        }
        if (pin->image && !rl_ps_desc_prepared(pin))
            return "PS descriptor stale image";
        match = pin;
    }
    if (!match && prepared)
        return (use->op & RL_PS_MIMG) ? "PS descriptor operation or pin mismatch" : "PS descriptor pin";
    if (!match || !match->image)
        row->invalid = unsupported(use->op, words);
    if (!row->invalid) {
        if (!match)
            return "PS descriptor pin";
        row->pair = match->pair;
        row->image = match->image;
    }
    rl_ps_desc_write(row->record, row->invalid ? RL_PS_DESC_INVALID : RL_PS_DESC_READY,
                     epoch, p->attempt, use->node, p->version);
    return NULL;
}

static const char *demands(const rl_ps_desc_plan *p, unsigned *slots)
{
    if (!p || !p->bytes || !p->uses || (!p->requests && p->request_count) || (!p->pins && p->pin_count))
        return "PS descriptor inputs";
    const rl_ps_refill *r = p->bytes;
    if (!p->use_count || p->use_count > RL_PS_DESC_LIMIT || p->use_count > p->capacity ||
        p->pin_count > RL_PS_DESC_LIMIT || p->request_count > p->attempt ||
        p->attempt > p->repeats || p->repeats > RL_PS_REPEATS ||
        r->site_count > RL_PS_SITE_LIMIT || r->count > RL_PS_REPEATS)
        return "PS descriptor limit";
    if (!r->epoch || r->stop || r->complete)
        return "PS descriptor epoch";
    if (!p->inert.view || !p->inert.sampler)
        return "PS descriptor inert";
    for (unsigned i = 0; i < p->use_count; ++i) {
        const rl_ps_desc_use *use = &p->uses[i];
        if ((i && use->node <= p->uses[i - 1].node) || use->binding != 3 + i + (i >= 4) ||
            !rl_ps_desc_valid_op(use->op))
            return "PS descriptor metadata";
    }
    bool seen[RL_PS_DESC_LIMIT] = { false };
    for (unsigned i = 0; i < p->request_count; ++i) {
        const rl_ps_request *q = &p->requests[i];
        if (q->claimed != 1 || q->kind != RL_PS_NEED_DESCRIPTOR || q->root || q->version ||
            q->offset || q->lo || q->hi || q->words)
            return "PS descriptor request";
        if ((((uint64_t)q->epoch_hi << 32) | q->epoch_lo) != r->epoch)
            return "PS descriptor epoch";
        if (q->attempt >= p->attempt || (i && q->attempt <= p->requests[i - 1].attempt))
            return "PS descriptor attempt";
        unsigned slot = 0;
        while (slot < p->use_count && p->uses[slot].node != q->site)
            ++slot;
        if (slot == p->use_count)
            return "PS descriptor node";
        if (seen[slot])
            return "PS descriptor duplicate";
        seen[slot] = true;
        slots[i] = slot;
    }
    return NULL;
}

const char *rl_ps_desc_source(const rl_ps_desc_plan *p, unsigned request, rl_ps_desc_pin *source)
{
    unsigned slots[RL_PS_REPEATS];
    const char *stop = demands(p, slots);
    if (stop)
        return stop;
    if (!source || request >= p->request_count)
        return "PS descriptor demand";
    const rl_ps_desc_use *use = &p->uses[slots[request]];
    *source = (rl_ps_desc_pin){ .epoch = p->bytes->epoch, .attempt = p->attempt, .version = p->version, .op = use->op };
    return snapshot(p, use, source->words) ? NULL : "PS descriptor bytes";
}

static const char *build(const rl_ps_desc_plan *p, rl_ps_desc_table *out)
{
    unsigned slots[RL_PS_REPEATS];
    const char *stop = demands(p, slots);
    if (stop)
        return stop;
    for (unsigned i = 0; i < p->use_count; ++i) {
        out->rows[i].binding = p->uses[i].binding;
        out->rows[i].pair = p->inert;
    }
    for (unsigned i = 0; i < p->request_count; ++i) {
        unsigned slot = slots[i];
        stop = resolve(p, &p->uses[slot], &out->rows[slot]);
        if (stop)
            return stop;
    }
    out->count = p->use_count;
    return NULL;
}

const char *rl_ps_desc_build(const rl_ps_desc_plan *plan, rl_ps_desc_table *out)
{
    if (!out)
        return "PS descriptor output";
    *out = (rl_ps_desc_table){ 0 };
    const char *stop = build(plan, out);
    if (stop)
        *out = (rl_ps_desc_table){ 0 };
    return stop;
}
