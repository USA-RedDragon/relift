/** @file fast_geometry_match.c
 * @brief Authored correspondence only, with no guest reads or draw hook. */
#include "fast_geometry_match.h"
#include "agc_shader_layout.h"
#include <string.h>

static bool zero_tail(const uint32_t *values, size_t used, size_t count)
{
    if (used > count)
        return false;
    for (size_t i = used; i < count; ++i)
        if (values[i])
            return false;
    return true;
}

static bool canonical(const rl_fast_candidate *a)
{
    return zero_tail(a->users, a->user_count, 32) && zero_tail(a->entry_users, a->entry_count, 32) &&
           zero_tail(a->omitted_users, a->omitted_count, 32) &&
           (a->publication_abi == 1 ? zero_tail(a->link_key, 0, 9) : a->link_key[0] == a->publication_abi) &&
           (a->publication_abi == 3 || zero_tail(a->link_extension, 0, 4));
}

typedef struct {
    const void *data;
    size_t count, width;
} geometry_span;

static geometry_span geometry_words(rl_fast_words w)
{
    return (geometry_span){ w.data, w.count, sizeof *w.data };
}

/** @brief Reject overlap before comparing any supposedly independent spans.
 * The author still owns the actual capacities, mappings and stable lifetime. */
static const char *geometry_storage(const rl_fast_geometry_pin *pin, const rl_fast_geometry_pin *offer,
                                    const rl_fast_creation *c)
{
    geometry_span spans[20];
    size_t n = 0;
    const rl_fast_geometry_pin *records[] = { pin, offer };
    for (unsigned i = 0; i < 2; ++i) {
        const rl_fast_geometry_pin *r = records[i];
        const rl_fast_candidate *a = &r->candidate;
        spans[n++] = (geometry_span){ r, 1, sizeof *r };
        spans[n++] = geometry_words(r->header);
        spans[n++] = geometry_words(r->reachable);
        spans[n++] = geometry_words(a->original);
        spans[n++] = geometry_words(a->reader);
        spans[n++] = geometry_words(a->variants[0].compute);
        spans[n++] = geometry_words(a->variants[1].compute);
        spans[n++] = (geometry_span){ a->rows, a->row_count, sizeof *a->rows };
    }
    size_t first_copy = n;
    spans[n++] = geometry_words(c->original);
    spans[n++] = geometry_words(c->relocated);
    spans[n++] = geometry_words(c->created);
    spans[n++] = geometry_words(c->bound);
    for (size_t i = 0; i < n; ++i) {
        uintptr_t start = (uintptr_t)spans[i].data;
        if (!start || spans[i].count > (UINTPTR_MAX - start) / spans[i].width)
            return "FAST geometry span";
        uintptr_t end = start + spans[i].count * spans[i].width;
        for (size_t j = 0; j < i; ++j) {
            uintptr_t other = (uintptr_t)spans[j].data;
            if (start < other + spans[j].count * spans[j].width && other < end)
                return i < first_copy ? "FAST geometry self comparison" : "FAST geometry snapshot alias";
        }
    }
    return NULL;
}

static bool separate_equal(rl_fast_words a, rl_fast_words b, size_t limit)
{
    return a.count && a.count == b.count && a.count <= limit &&
           !memcmp(a.data, b.data, a.count * sizeof *a.data);
}

static const char *geometry_identity(const rl_fast_geometry_pin *pin, const rl_fast_geometry_pin *offer,
                                     const rl_fast_creation *c)
{
    const rl_fast_candidate *a = &pin->candidate, *b = &offer->candidate;
    if (pin->adapter != 1 || offer->adapter != pin->adapter)
        return "FAST geometry adapter";
    if (pin->contract != 1 || offer->contract != pin->contract)
        return "FAST geometry obligations";
    if (pin->groups != 1 || pin->start_valid != 127 || offer->groups != pin->groups ||
        offer->start_valid != pin->start_valid)
        return "FAST geometry start contract";
    if (c->relocated.count < sizeof(agc_shader_header) / sizeof(uint32_t))
        return "FAST short relocated geometry";
    const char *stop = geometry_storage(pin, offer, c);
    if (stop)
        return stop;
    if (!separate_equal(pin->header, offer->header, 16384))
        return "FAST geometry header identity";
    if (!a->original.data || a->original.count > 262144 || pin->reachable.count > a->original.count ||
        !separate_equal(pin->reachable, offer->reachable, 262144) ||
        memcmp(pin->reachable.data, a->original.data, pin->reachable.count * sizeof(uint32_t)))
        return "FAST geometry reachable identity";
    if (!a->reader.count || a->reader.count > 1048576 || !a->variants[0].compute.count ||
        a->variants[0].compute.count > 1048576 || !a->variants[1].compute.count ||
        a->variants[1].compute.count > 1048576)
        return "FAST geometry module extent";
    if (!canonical(a) || !canonical(b))
        return "FAST geometry inactive fields";
    return NULL;
}

/** @brief After relocation has validated all spans, compare even controls
 * beyond the compiler's keyed projection. Require a written value in range. */
static bool effective_table(const rl_orbis_pm4 *p, rl_orbis_pm4_space space, const uint32_t *table,
                            unsigned count)
{
    rl_orbis_pm4_range range = p->profile->ranges[space];
    for (unsigned i = 0; i < count; ++i) {
        uint32_t offset = table[2 * i];
        if (offset >= range.count || !p->written[space][offset] ||
            rl_orbis_pm4_reg(p, range.first + offset) != table[2 * i + 1])
            return false;
    }
    return true;
}

const char *rl_fast_geometry_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                   const rl_orbis_pm4_draw *draw, const rl_fast_geometry_input *input,
                                   rl_fast_match *out)
{
    if (!p || !packet || !draw || !input || !out)
        return "FAST missing evidence";
    if (input->ordinary_hit)
        return "FAST ordinary row wins";
    const rl_fast_creation *c = input->creation;
    if (!c || !input->pin || !input->offer || !input->pins || !input->offers)
        return "FAST missing geometry evidence";
    if (input->pins != 1 || input->offers != 1)
        return "FAST ambiguous geometry evidence";
    if (p->profile != &rl_orbis_pm4_gfx10 || !p->regs[RL_PM4_SH] || !p->written[RL_PM4_SH] ||
        !p->regs[RL_PM4_CONTEXT] || !p->written[RL_PM4_CONTEXT] || !p->regs[RL_PM4_UCONFIG] ||
        !p->written[RL_PM4_UCONFIG])
        return "FAST geometry register storage";
    rl_fast_creation now;
    const char *stop = rl_fast_writer_snapshot(p, &now);
    if (stop)
        return stop;
    if (c->generation != now.generation)
        return "FAST stale geometry generation";
    if (c->owners != now.owners || c->base != now.base || c->code != now.code)
        return "FAST geometry owner mismatch";
    for (unsigned i = 0; i < 2; ++i)
        if (c->writer[i].generation != now.writer[i].generation || c->writer[i].source != now.writer[i].source)
            return "FAST geometry writer mismatch";
    const rl_fast_geometry_pin *pin = input->pin;
    stop = geometry_identity(pin, input->offer, c);
    if (stop)
        return stop;
    rl_fast_evidence e = {
        .no_system_debugger = input->no_system_debugger, .exports_enabled = input->exports_enabled,
        .user_count = input->user_count, .groups = input->groups, .waves = input->waves,
        .wave = { input->wave[0], input->wave[1] },
    };
    stop = rl_fast_relocation(&pin->candidate, pin->header, c, &e);
    if (stop)
        return stop;
    agc_shader_header h;
    memcpy(&h, c->relocated.data, sizeof h);
    if (e.has_opaque_context) {
        if (!effective_table(p, RL_PM4_CONTEXT, c->relocated.data + (h.cx - c->base) / 4, h.cx_count))
            return "FAST geometry effective context";
        return "FAST unknown context effect";
    }
    if (!effective_table(p, RL_PM4_SH, c->relocated.data + (h.sh - c->base) / 4, h.sh_count))
        return "FAST geometry effective SH";
    if (!effective_table(p, RL_PM4_CONTEXT, c->relocated.data + (h.cx - c->base) / 4, h.cx_count))
        return "FAST geometry effective context";
    memcpy(e.users, input->users, sizeof e.users);
    memcpy(e.values, input->values, sizeof e.values);
    return rl_orbis_fast_match(p, packet, draw, &e, &pin->candidate, &input->offer->candidate, input->offers, out);
}
