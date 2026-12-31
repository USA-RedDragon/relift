/** @file fast_unit_reads.c
 * @brief Join every authored issue to its grant before any payload access. */
#include "fast_unit_reads.h"

static const uint64_t limit = UINT64_C(1) << 48;

static bool valid_span(const rl_ps_draw_witness *s)
{
    return s->token && s->view && s->lifetime && s->range.bytes && s->range.addr < limit &&
           s->range.bytes <= limit - s->range.addr && s->range.bytes <= UINT64_MAX - s->offset;
}

static bool overlap(const rl_ps_draw_witness *a, const rl_ps_draw_witness *b)
{
    return (a->range.addr < b->range.addr + b->range.bytes && b->range.addr < a->range.addr + a->range.bytes) ||
           (a->lifetime == b->lifetime && a->offset < b->offset + b->range.bytes &&
            b->offset < a->offset + a->range.bytes);
}

static const char *issue(const rl_unit_read_plan *p, unsigned i, const rl_unit_read_grant *g)
{
    const rl_unit_read_site *s = &p->site[i];
    const rl_ps_draw_witness *w = &g->span;
    if (s->id != i + 1 || g->id != s->id)
        return "unit read site";
    if (!s->fixed)
        return "unit read dependency";
    bool vector = s->kind == RL_UNIT_DWORD;
    if (s->kind != RL_UNIT_PAIR && s->kind != RL_UNIT_BUFFER && !vector)
        return "unit read kind";
    if (vector && (!s->exec || (s->exec & (s->exec - 1))))
        return "unit read lanes";
    if (s->bytes < 4 || s->bytes > 64 || (s->bytes & (s->bytes - 1)) ||
        (vector && s->bytes != 4) || s->offset > (vector ? 0xfffu : 0xfffffu))
        return "unit read shape";
    unsigned width = s->kind == RL_UNIT_PAIR ? 2 : 4;
    if (s->word > p->users || width > p->users - s->word)
        return "unit read word";
    for (unsigned j = 0; j < width; ++j) {
        if (!(p->written & (UINT32_C(1) << (s->word + j))))
            return "unit read unwritten";
        if (p->user[s->word + j] != g->root[j])
            return "unit read root";
    }
    if (!s->view || w->view != s->view)
        return "unit read view";
    if (!g->allowed)
        return "unit read denied";
    uint64_t base = g->root[0] | ((uint64_t)g->root[1] << 32);
    bool fetch = true;
    if (width == 4) {
        uint32_t policy = g->root[3], bytes = g->root[2];
        if ((g->root[1] >> 16) > 1 || (policy & ~0x0007ffffu) != 0x30000000u ||
            (vector && !(policy & 0x7f000u)))
            return "unit read descriptor";
        base &= limit - 1;
        if (bytes > limit - base)
            return "unit read wrap";
        fetch = s->offset + s->bytes <= bytes;
        if (!vector && !fetch)
            return "unit read bounds";
    }
    if ((base | s->offset) & 3)
        return "unit read alignment";
    if (base > limit - s->bytes - s->offset)
        return "unit read wrap";
    if (fetch != g->fetch)
        return "unit read fetch";
    if (!fetch) {
        if (w->range.addr || w->range.bytes || w->range.target || w->offset || w->lifetime || w->token)
            return "unit read nonfetch span";
        return NULL;
    }
    if (w->range.target || w->range.addr != base + s->offset || w->range.bytes != s->bytes)
        return "unit read extent";
    if (!valid_span(w))
        return "unit read version";
    return NULL;
}

const char *rl_fast_unit_reads(rl_unit_read_plan p, rl_unit_read_proof w,
                               rl_unit_payload read_payload, void *ctx, rl_unit_read_set *out)
{
    if (!out)
        return "unit read storage";
    memset(out, 0, sizeof *out);
    if (!p.complete)
        return "unit read incomplete";
    if (!p.program || !p.event || p.program != w.program || p.event != w.event)
        return "unit read scope";
    if (p.count > RL_PIX1_ROWS || p.users > 32 || (p.users < 32 && (p.written >> p.users)))
        return "unit read count";
    if (w.count != p.count)
        return "unit read witness";
    if (p.count && (!w.target.range.target || !valid_span(&w.target)))
        return "unit read target";
    unsigned order[RL_PIX1_ROWS], n = 0;
    for (unsigned i = 0; i < p.count; ++i) {
        const char *why = issue(&p, i, &w.grant[i]);
        if (why)
            return why;
        if (!w.grant[i].fetch)
            continue;
        const rl_ps_draw_witness *s = &w.grant[i].span;
        if (overlap(s, &w.target))
            return "unit read target";
        for (unsigned j = 0; j < n; ++j)
            if (overlap(s, &w.grant[order[j]].span))
                return "unit read overlap";
        unsigned at = n++;
        while (at && w.grant[order[at - 1]].span.range.addr > s->range.addr) {
            order[at] = order[at - 1];
            --at;
        }
        order[at] = i;
    }
    if (!n)
        return NULL;
    if (!read_payload)
        return "unit read storage";
    /** Initialize the private layout before requesting any payload. Every
     * row is filled in full below; there is no optional read or fallback. */
    static const uint32_t zero[16] = { 0 };
    rl_pix1_range ranges[RL_PIX1_ROWS];
    for (unsigned i = 0; i < n; ++i) {
        const rl_ps_draw_witness *s = &w.grant[order[i]].span;
        ranges[i] = (rl_pix1_range){ s->range.addr, s->range.bytes, s->token, zero };
    }
    rl_pix1_source source = { .range_capacity = n, .range_count = n, .ranges = ranges,
                              .max_storage_bytes = sizeof out->data };
    rl_pix1_packed packed;
    size_t capacity = p.capacity < sizeof out->data ? p.capacity : sizeof out->data;
    const char *why = rl_pix1_pack(&source, out->data, capacity, &packed);
    if (why)
        return why;
    memcpy(out->rows, packed.header + RL_PIX1_PREFIX, n * sizeof out->rows[0]);
    memcpy(out->version, packed.versions, n * sizeof out->version[0]);
    for (unsigned i = 0; i < n; ++i) {
        const rl_unit_read_grant *g = &w.grant[order[i]];
        out->site[i] = g->id;
        read_payload(ctx, &g->span, (uint8_t *)out->data + out->rows[i][4]);
    }
    out->bytes = packed.memory_bytes;
    out->count = n;
    return NULL;
}
