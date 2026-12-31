/** @file pix1_inputset_impl.h
 * @brief Single-draw builder beside the private checked-copy primitives. */
#include "pix1_inputset.h"
#include "ps_inputs.h"

struct rl_pix1_set {
    rl_ps_inputs *storage;
    rl_ps_draw_owner owner;
    rl_pix1_inputs inputs;
    rl_pix1_read hints[RL_PIX1_ROWS];
    rl_pix1_range sites[RL_PIX1_ROWS];
};

void rl_pix1_release(rl_pix1_set *set)
{
    if (set) {
        rl_ps_inputs_free(set->storage);
        free(set);
    }
}

const rl_pix1_inputs *rl_pix1_projection(const rl_pix1_set *set)
{
    return set ? &set->inputs : NULL;
}

const rl_pix1_range *rl_pix1_at(const rl_pix1_set *set, uint32_t site)
{
    return set && site && site <= set->inputs.source.range_count ? &set->sites[site - 1] : NULL;
}

static const char *pix1_plan(const rl_pix1_program *p)
{
    if (!p || !p->authored)
        return "PIX1 live reads unsupported";
    if (!p->isolated)
        return "PIX1 writers unsealed";
    if (p->repeat)
        return "PIX1 repeat unsupported";
    if (!p->ticket || p->no_reads != (p->count == 0) || p->users > 32 ||
        (p->users < 32 && (p->written >> p->users)))
        return "PIX1 program";
    if (p->count > RL_PIX1_ROWS)
        return "PIX1 range limit";
    if (!p->known || !p->known_count || p->known_count > RL_PS_DRAW_RANGES)
        return "PIX1 targets";
    bool target = false;
    for (unsigned i = 0; i < p->known_count; ++i)
        target |= p->known[i].target;
    if (!target)
        return "PIX1 targets";
    if (p->required & ~p->written)
        return "PIX1 unwritten input";
    for (unsigned i = 0; i < p->count; ++i) {
        const rl_pix1_read *h = &p->hints[i];
        if (h->site != i + 1 || (h->kind != RL_PIX1_PAIR && h->kind != RL_PIX1_BUFFER))
            return "PIX1 site";
        if (h->bytes < 4 || h->bytes > 64 || (h->bytes & (h->bytes - 1)) || (h->offset & ~0xffffcu))
            return "PIX1 extent";
        if (h->parent > i)
            return "PIX1 dependency";
        unsigned width = h->kind == RL_PIX1_PAIR ? 2 : 4;
        unsigned available = h->parent ? p->hints[h->parent - 1].bytes / 4 : p->users;
        if (h->word > available || width > available - h->word)
            return "PIX1 dependency";
        if (!h->parent && ((~p->written >> h->word) & ((1u << width) - 1)))
            return "PIX1 unwritten input";
    }
    return NULL;
}

static const char *pix1_current_locked(const rl_pix1_set *set)
{
    const char *why = rl_ps_draw_owned_locked(&set->owner);
    if (why)
        return why;
    for (unsigned i = 0; i < set->inputs.source.range_count; ++i) {
        const rl_pix1_range *r = &set->sites[i];
        if (!rl_ps_read_match_locked(r->addr, r->bytes, r->version))
            return "PIX1 version changed";
    }
    return NULL;
}

static const char *pix1_address(const rl_pix1_set *set, const rl_pix1_read *h, uint64_t *va)
{
    const uint64_t limit = UINT64_C(1) << 48;
    const void *source = h->parent ? set->sites[h->parent - 1].copy : (const void *)set->inputs.source.users;
    uint32_t words[4] = {0};
    memcpy(words, (const uint8_t *)source + 4 * h->word, h->kind == RL_PIX1_PAIR ? 8 : 16);
    uint64_t base = words[0] | ((uint64_t)words[1] << 32);
    if (h->kind == RL_PIX1_BUFFER) {
        if ((words[1] >> 16) > 1 || words[3])
            return "PIX1 buffer controls";
        base &= limit - 1;
        if (words[2] > limit - base || h->offset > words[2] || h->bytes > words[2] - h->offset)
            return "PIX1 buffer bounds";
    }
    if (!base || (base & 3) || base >= limit || h->offset >= limit - base || h->bytes > limit - base - h->offset)
        return "PIX1 address";
    *va = base + h->offset;
    return NULL;
}

static const char *pix1_copy_locked(rl_pix1_set *set)
{
    unsigned n = set->inputs.source.range_count;
    const rl_pix1_read *h = &set->hints[n];
    uint64_t va;
    const char *why = pix1_address(set, h, &va);
    if (why)
        return why;
    rl_orbis_ps_read_span span;
    why = ps_checked_span_locked(va, h->bytes, &span);
    if (why)
        return why;
    for (unsigned i = 0; i < set->owner.count; ++i) {
        const rl_ps_draw_witness *w = &set->owner.ranges[i];
        if (!w->range.target)
            continue;
        if ((va < w->range.addr + w->range.bytes && w->range.addr < va + h->bytes) ||
            (span.lifetime == w->lifetime && span.offset < w->offset + w->range.bytes &&
             w->offset < span.offset + h->bytes))
            return "PIX1 target overlap";
    }
    for (unsigned i = 0; i < n; ++i) {
        const rl_pix1_range *old = &set->sites[i];
        if (va < old->addr + old->bytes && old->addr < va + h->bytes)
            return "PIX1 input overlap";
    }
    uint32_t data[16];
    rl_pix1_range *row = &set->sites[n];
    why = ps_checked_copy_locked(va, h->bytes, &span, &row->version, data);
    if (why)
        return why;
    rl_ps_input key = { RL_PS_CONSTANT, va, h->bytes };
    why = rl_ps_inputs_append(set->storage, key, data, &row->copy);
    if (why)
        return why;
    row->addr = va;
    row->bytes = h->bytes;
    ++set->inputs.source.range_count;
    return NULL;
}

static const char *pix1_collect(rl_pix1_set *set, const rl_pix1_program *p)
{
    rl_pix1_source *s = &set->inputs.source;
    set->inputs.ticket = p->ticket;
    set->inputs.required = p->required;
    s->written = p->written;
    s->range_capacity = p->count;
    s->max_storage_bytes = p->max_storage_bytes;
    for (unsigned i = 0; i < p->users; ++i)
        if ((p->written >> i) & 1)
            s->users[i] = p->user[i];
    memcpy(set->hints, p->hints, p->count * sizeof *p->hints);
    if (!rl_ps_versions_lock())
        return "PIX1 versions unavailable";
    const char *why = rl_ps_draw_own_locked(&set->owner, p->known, p->known_count);
    rl_ps_versions_unlock();
    while (!why && s->range_count < s->range_capacity) {
        if (!rl_ps_versions_lock())
            return "PIX1 versions unavailable";
        why = pix1_current_locked(set);
        if (!why)
            why = pix1_copy_locked(set);
        rl_ps_versions_unlock();
        if (!why && p->after_copy)
            p->after_copy(s->range_count);
    }
    if (why)
        return why;
    if (!rl_ps_versions_lock())
        return "PIX1 versions unavailable";
    why = pix1_current_locked(set);
    if (!why)
        why = rl_ps_inputs_seal(set->storage);
    rl_ps_versions_unlock();
    if (why)
        return why;
    rl_pix1_range *rows = set->inputs.ranges;
    for (unsigned i = 0; i < s->range_count; ++i) {
        unsigned j = i;
        while (j && rows[j - 1].addr > set->sites[i].addr) {
            rows[j] = rows[j - 1];
            --j;
        }
        rows[j] = set->sites[i];
    }
    return NULL;
}

const char *rl_pix1_resolve(const rl_pix1_program *p, rl_pix1_set **out)
{
    if (!out)
        return "PIX1 program";
    *out = NULL;
    const char *why = pix1_plan(p);
    if (why)
        return why;
    rl_pix1_set *set = calloc(1, sizeof *set);
    if (!set)
        return "PIX1 allocation";
    set->storage = rl_ps_inputs_new();
    why = set->storage ? pix1_collect(set, p) : "PIX1 allocation";
    if (why)
        rl_pix1_release(set);
    else
        *out = set;
    return why;
}
