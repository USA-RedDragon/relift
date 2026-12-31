/** @file fast_unit_match.c
 * @brief Private POS0, store and linked fixtures. No live consumer or execution fallback. */
#include "fast_unit_linked_internal.h"
#include "agc_shader_layout.h"
#include "orbis.h"
#include "pm4_shadow.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    const void *data;
    size_t count, width;
} unit_span;

/** @brief Capacities and lifetime remain the fixture owner's responsibility. */
static const char *storage(const rl_fast_unit_input *in, const rl_fast_unit_link_input *link)
{
    const rl_fast_creation *c = in->creation;
    const rl_fast_unit_pin *a = in->pin, *b = in->offer;
#define UNIT_ARRAY(ptr, n) { ptr, n, sizeof *(ptr) }
#define UNIT_WORDS(w) UNIT_ARRAY((w).data, (w).count)
#define UNIT_RECORD(p) UNIT_ARRAY(p, 1), UNIT_WORDS(p->header), UNIT_WORDS(p->reachable), \
    UNIT_WORDS(p->candidate.original), UNIT_WORDS(p->candidate.reader), UNIT_WORDS(p->candidate.variants[0].compute), \
    UNIT_WORDS(p->candidate.variants[1].compute), UNIT_ARRAY(p->candidate.rows, p->candidate.row_count)
    const unit_span spans[] = {
        UNIT_RECORD(a), UNIT_RECORD(b), UNIT_ARRAY(c, 1), UNIT_WORDS(c->original), UNIT_WORDS(c->created),
        UNIT_WORDS(c->relocated), UNIT_WORDS(c->bound), UNIT_WORDS(in->relocated), UNIT_WORDS(in->bound),
        UNIT_WORDS(in->prefix.commands), UNIT_WORDS(in->prepared.commands),
        UNIT_ARRAY(in->sealed, 1), UNIT_ARRAY(in->start, 1),
        UNIT_ARRAY(link ? link->sealed : NULL, 1), UNIT_ARRAY(link ? link->start : NULL, 1),
    };
#undef UNIT_RECORD
#undef UNIT_WORDS
#undef UNIT_ARRAY
    for (size_t i = 0; i < sizeof spans / sizeof *spans - (link ? 0 : 2); ++i) {
        uintptr_t at = (uintptr_t)spans[i].data;
        if (!at || !spans[i].count || spans[i].count > (UINTPTR_MAX - at) / spans[i].width)
            return "unit storage extent";
        for (size_t j = 0; j < i; ++j) {
            uintptr_t other = (uintptr_t)spans[j].data;
            if (at < other + spans[j].width * spans[j].count && other < at + spans[i].width * spans[i].count)
                return "unit storage alias";
        }
    }
    return NULL;
}

static bool same(rl_fast_words a, rl_fast_words b, size_t limit)
{
    return a.count == b.count && a.count <= limit && !memcmp(a.data, b.data, a.count * sizeof *a.data);
}

static const char *variants(const rl_fast_unit_pin *a, const rl_fast_unit_pin *b, const rl_fast_unit_group *g)
{
    for (unsigned i = 0; i < 2; ++i) {
        const rl_fast_unit_slots *s = &a->slots[i], *t = &b->slots[i];
        if (s->declared[0] != g->declared[0] || t->declared[0] != g->declared[0])
            return "unit pin declared vertices";
        if (s->declared[1] != g->declared[1] || t->declared[1] != g->declared[1])
            return "unit pin declared primitives";
        if (s->reserved[0] != g->reserved[0] || t->reserved[0] != g->reserved[0])
            return "unit pin reserved vertices";
        if (s->reserved[1] != g->reserved[1] || t->reserved[1] != g->reserved[1])
            return "unit pin reserved primitives";
        const rl_fast_variant *x = &a->candidate.variants[i], *y = &b->candidate.variants[i];
        if (x->waves != i + 1 || x->waves != y->waves)
            return "unit variant waves";
        uint32_t stride = 32 + 66 * a->candidate.row_count, end = 48 + x->waves * stride;
#define UNIT_LAYOUT(field, expected) \
        if (x->entry.field != (expected) || x->entry.field != y->entry.field) return "unit layout " #field
        UNIT_LAYOUT(version, 1);
        UNIT_LAYOUT(indices, 10);
        UNIT_LAYOUT(values, 21);
        UNIT_LAYOUT(vectors, 32);
        UNIT_LAYOUT(stride, stride);
        UNIT_LAYOUT(images, end);
        UNIT_LAYOUT(ranges, end);
        UNIT_LAYOUT(words, end);
#undef UNIT_LAYOUT
        if (!same(x->compute, y->compute, 1048576))
            return i ? "unit two-wave module" : "unit one-wave module";
    }
    if (same(a->candidate.variants[0].compute, a->candidate.variants[1].compute, 1048576))
        return "unit indistinguishable modules";
    return NULL;
}

static const char *identity(const rl_fast_unit_pin *a, const rl_fast_unit_pin *b, const rl_fast_unit_launch *u,
                            const rl_fast_unit_link *link)
{
    const rl_fast_candidate *x = &a->candidate, *y = &b->candidate;
    const rl_orbis_fast_launch *f = &u->launch;
#define UNIT_FIELD(left, right, field, expected) \
    if (left->field != (expected) || left->field != right->field) return "unit pin " #field
    bool store = a->adapter == RL_FAST_UNIT_STORE;
    UNIT_FIELD(a, b, adapter, store ? RL_FAST_UNIT_STORE : 1u);
    UNIT_FIELD(a, b, contract, u->group.contract);
    UNIT_FIELD(a, b, groups, u->group.groups);
    UNIT_FIELD(a, b, start_valid, 127);
    if (!same(a->header, b->header, 16384))
        return "unit pin header";
    if (!same(x->original, y->original, 262144))
        return "unit pin original";
    if (!same(a->reachable, b->reachable, x->original.count) ||
        memcmp(a->reachable.data, x->original.data, a->reachable.count * sizeof(uint32_t)))
        return "unit pin reachable";
    if (!same(x->reader, y->reader, 1048576))
        return "unit pin reader";
    UNIT_FIELD(x, y, version, 1);
    UNIT_FIELD(x, y, stage, 2);
    UNIT_FIELD(x, y, wave_size, f->wave_size);
    UNIT_FIELD(x, y, es_lo, 0);
    UNIT_FIELD(x, y, es_hi, 0);
    UNIT_FIELD(x, y, rsrc1, f->rsrc1);
    UNIT_FIELD(x, y, rsrc2, f->rsrc2);
    UNIT_FIELD(x, y, out_config, f->out_config);
    UNIT_FIELD(x, y, idx_format, f->idx_format);
    UNIT_FIELD(x, y, pos_format, f->pos_format);
    UNIT_FIELD(x, y, vs_out_cntl, u->vs_out_cntl);
    UNIT_FIELD(x, y, subgroup, f->subgroup);
    UNIT_FIELD(x, y, gs_instance, f->gs_instance);
    UNIT_FIELD(x, y, user_count, f->user_count);
    UNIT_FIELD(x, y, entry_count, f->user_count);
    UNIT_FIELD(x, y, omitted_count, 0);
    UNIT_FIELD(x, y, row_count, link ? (link->key[3] == 1 ? 6u : 9u) : store ? 6u : 5u);
    UNIT_FIELD(x, y, ranges, 0);
    UNIT_FIELD(x, y, images, 0);
    UNIT_FIELD(x, y, image_capacity, 0);
    UNIT_FIELD(x, y, publication_abi, link ? 2u : 1u);
    UNIT_FIELD(x, y, scratch_words, 7696 + (store ? RL_FAST_STORE_SCRATCH : 0u));
    UNIT_FIELD(x, y, publication_words, link ? RL_FAST_UNIT_LINKED_WORDS : 901 + (store ? RL_FAST_STORE_TAIL : 0u));
    UNIT_FIELD(x, y, math_abi, 0);
    UNIT_FIELD(x, y, math_set, 0);
    UNIT_FIELD(x, y, math_binding, 0);
    UNIT_FIELD(x, y, math_required, false);
#undef UNIT_FIELD
    if (x->nan_stop != y->nan_stop)
        return "unit pin nan_stop";
    const uint32_t users[32] = { 0, 1, 2, 4, 5, 6, 7, 8, 9 }, zero[32] = { 0 };
#define UNIT_LIST(field, expected) \
    if (memcmp(x->field, expected, sizeof x->field) || memcmp(y->field, expected, sizeof y->field)) \
        return "unit pin " #field
    UNIT_LIST(users, users);
    UNIT_LIST(entry_users, users);
    UNIT_LIST(omitted_users, zero);
    UNIT_LIST(link_key, link ? link->key : zero);
    UNIT_LIST(link_extension, zero);
#undef UNIT_LIST
    for (unsigned i = 0; i < x->row_count; ++i) {
        unsigned reg = i == x->row_count - 1 && x->row_count < 9 ? 7 : i;
        if (store && i == 4)
            reg = 5;
        if (x->rows[i].reg != reg || x->rows[i].reg != y->rows[i].reg)
            return "unit pin row register";
        if (!x->rows[i].mask || x->rows[i].mask != y->rows[i].mask)
            return "unit pin row mask";
    }
    return variants(a, b, &u->group);
}

static const char *entry(const rl_fast_unit_input *in, const rl_fast_unit_launch *u,
                         const rl_fast_unit_link_input *link, rl_fast_vector *vectors)
{
    const rl_fast_unit_start *x = in->sealed, *y = in->start;
    const rl_fast_candidate *c = &in->pin->candidate;
#define UNIT_SCALAR(field, expected) \
    if (x->field != (expected) || x->field != y->field) return "unit start " #field
    UNIT_SCALAR(user_count, c->user_count);
    UNIT_SCALAR(valid, in->pin->start_valid);
    UNIT_SCALAR(index, 0);
    UNIT_SCALAR(s3, 0);
    UNIT_SCALAR(exec_lo, 0);
    UNIT_SCALAR(exec_hi, 0);
    UNIT_SCALAR(scc, 0);
    UNIT_SCALAR(vcc_lo, 0);
    UNIT_SCALAR(vcc_hi, 0);
    UNIT_SCALAR(row_count, link ? 5u : c->row_count);
#undef UNIT_SCALAR
    bool store = in->pin->adapter == RL_FAST_UNIT_STORE;
    const uint32_t values[] = { 7, 0, 3, 0, 0, 0, 0, 1u << 12, 1 };
    for (unsigned i = 0; i < 9; ++i) {
        if (x->users[i] != c->users[i] || x->users[i] != y->users[i])
            return "unit start user register";
        if (x->values[i] != y->values[i] || x->values[i] != u->launch.user[i] ||
            ((!store || i < 3 || i > 6) && x->values[i] != values[i]))
            return "unit start user value";
    }
    if (link && (link->sealed->count != c->row_count - 5 || link->start->count != link->sealed->count))
        return "FAST unit parameter rows";
    for (unsigned i = 0; i < c->row_count; ++i) {
        unsigned reg = c->rows[i].reg;
        unsigned j = link && reg == 7 ? 4 : i;
        const rl_fast_vector *v, *w;
        if (!link || reg <= 3 || reg == 7) {
            v = &x->vectors[j];
            w = &y->vectors[j];
        } else {
            unsigned channel = reg == 8 ? 3 : reg - 4;
            v = &link->sealed->row[channel];
            w = &link->start->row[channel];
        }
        if (v->row.reg != c->rows[i].reg || v->row.reg != w->row.reg)
            return "unit start vector register";
        if (v->row.mask != c->rows[i].mask || v->row.mask != w->row.mask)
            return "unit start vector mask";
        for (unsigned lane = 0; lane < 64; ++lane)
            if (v->value[lane] != w->value[lane])
                return "unit start lane value";
        if (link)
            vectors[i] = *w;
    }
    const uint32_t *indices = u->group.indices;
    uint32_t packed = indices[0] | (indices[1] << 10) | (indices[2] << 20);
    if (store) {
        for (unsigned lane = 0; lane < 64; ++lane)
            if ((x->vectors[4].value[lane] == 0) != (lane == 0))
                return "unit store participants";
    }
    if (x->vectors[x->row_count - 1].value[u->group.primitive_lane] != packed)
        return "unit start index order";
    return NULL;
}
static const char *history(const rl_orbis_pm4 *p, const rl_fast_unit_input *in)
{
    const rl_orbis_pm4 *q = in->history;
    if (!q || q == p || p->fast_writer.epoch || q->profile != &rl_orbis_pm4_gfx10 ||
        p->error[0] || q->error[0] || q->predicate_set || p->isolated_draw || p->worker || p->acb || p->mec_end)
        return "unit separate observations";
    for (unsigned s = RL_PM4_SH; s <= RL_PM4_UCONFIG; ++s) {
        size_t n = p->profile->ranges[s].count;
        if (!q->written[s] || !q->regs[s] || q->written[s] == p->written[s] || q->regs[s] == p->regs[s])
            return "unit history storage";
        if (memcmp(q->written[s], p->written[s], n))
            return "unit written masks";
        if (memcmp(q->regs[s], p->regs[s], n * sizeof(uint32_t)))
            return "unit register values";
    }
    return NULL;
}

static const char *receipt(const rl_fast_unit_input *in)
{
    const rl_orbis_pm4 *q = in->history;
    const rl_fast_creation *c = in->creation;
    rl_fast_creation now;
    const char *stop = rl_fast_writer_snapshot(q, &now);
    if (stop)
        return stop;
    if (c->generation != now.generation)
        return "unit creation generation";
    if (c->owners != now.owners)
        return "unit creation owners";
    if (c->base != now.base)
        return "unit header address";
    if (c->code != now.code)
        return "unit program address";
    for (unsigned i = 0; i < 2; ++i) {
        if (c->writer[i].generation != now.writer[i].generation)
            return "unit writer generation";
        if (c->writer[i].source != now.writer[i].source)
            return "unit writer source";
        if (q->fast_writer.word[i].command != in->prefix.address)
            return "unit writer command";
    }
    return NULL;
}

static bool table(const rl_orbis_pm4 *p, unsigned space, const uint32_t *pairs, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        uint32_t reg = pairs[i * 2];
        if (reg >= p->profile->ranges[space].count || !p->written[space][reg] ||
            p->regs[space][reg] != pairs[i * 2 + 1])
            return false;
    }
    return true;
}

/** @brief Only the authored linear stream: load both complete relocated
 * tables, then direct register writes, then the sole prepared AUTO. */
static const char *commands(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_fast_unit_input *in,
                            const agc_shader_header *h)
{
    const rl_fast_unit_stream *a = &in->prefix, *b = &in->prepared;
    if (!a->mapping || a->mapping == UINT64_MAX || a->mapping != b->mapping)
        return "unit mapping generation";
    if (!a->address || a->address != b->address || (a->address & 3))
        return "unit command address";
    if (a->commands.count < 13 || !same(a->commands, b->commands, 4096))
        return "unit command bytes";
    size_t end = a->commands.count - 3;
    const uint32_t *w = a->commands.data;
    if (a->address > (UINT64_C(1) << 48) - 4 * a->commands.count || k->addr != a->address + 4 * end ||
        w[end] != k->header || w[end + 1] != k->body[0] || w[end + 2] != k->body[1])
        return "unit command tail";
    uint64_t past = a->address + 4 * a->commands.count;
    const rl_fast_creation *c = in->creation;
    if ((past > c->base && a->address < c->base + h->size) || (past > c->code && a->address < c->code + h->length))
        return "unit command overlap";
    const uint32_t loads[] = {
        0xc0036300, (uint32_t)h->sh, (uint32_t)(h->sh >> 32), 0x80000000, 4,
        0xc0039f00, (uint32_t)h->cx, (uint32_t)(h->cx >> 32), 0x80000000, 6,
    };
    if (memcmp(w, loads, sizeof loads))
        return "unit command loads";
    unsigned packets = 2;
    for (size_t at = 10; at < end; ++packets) {
        uint32_t header = w[at++], opcode = (header >> 8) & 255, count = ((header >> 16) & 0x3fff) + 1;
        if ((header & 0xc00000ff) != 0xc0000000 || count < 2 || count > end - at)
            return "unit command format";
        unsigned space;
        if (opcode == RL_PM4_SET_SH_REG && w[at] == 0x8c && count == 10)
            space = RL_PM4_SH;
        else if (opcode == RL_PM4_SET_CONTEXT_REG)
            space = RL_PM4_CONTEXT;
        else if (opcode == RL_PM4_SET_UCONFIG_REG)
            space = RL_PM4_UCONFIG;
        else
            return "unit command opcode";
        uint32_t reg = w[at], limit = p->profile->ranges[space].count;
        if (reg >= limit || count - 1 > limit - reg)
            return "unit command range";
        for (unsigned i = 0; i < count - 1; ++i)
            if (!p->written[space][reg + i] || p->regs[space][reg + i] != w[at + 1 + i])
                return "unit command value";
        at += count;
    }
    if (in->history != p && in->history->packets != packets)
        return "unit prefix packets";
    if (p->packets != packets + 1)
        return "unit prepared packets";
    return NULL;
}

static const char *relocation(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                              const rl_fast_unit_input *in, const rl_fast_unit_launch *u)
{
    const rl_fast_creation *c = in->creation;
    if (!same(c->relocated, in->relocated, 16384))
        return "unit relocated bytes";
    if (!same(c->bound, in->bound, 262144))
        return "unit bound bytes";
    rl_fast_evidence e = { 0 };
    const char *stop = rl_fast_relocation(&in->pin->candidate, in->pin->header, c, &e);
    if (stop)
        return stop;
    if (!e.relocation_proved || e.stage != in->pin->candidate.stage || e.es_lo != u->es_lo || e.es_hi != u->es_hi)
        return "unit relocated program";
    agc_shader_header h;
    memcpy(&h, c->relocated.data, sizeof h);
    if (h.sh_count != 4 || h.cx_count != 6)
        return "unit register profile";
    if (!table(p, RL_PM4_SH, c->relocated.data + (h.sh - c->base) / 4, h.sh_count))
        return "unit effective SH";
    if (!table(p, RL_PM4_CONTEXT, c->relocated.data + (h.cx - c->base) / 4, h.cx_count))
        return "unit effective context";
    return commands(p, k, in, &h);
}

static const char *effective_link(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d,
                                  const rl_fast_unit_input *in, const rl_fast_unit_link_input *link)
{
    const char *why = rl_fast_unit_link_check(link->seal, in->pin);
    if (why)
        return why;
    if (!rl_fast_written(p, 0xA191) || !rl_fast_written(p, 0xA205))
        return "FAST unit input unwritten";
    uint32_t control = rl_orbis_pm4_reg(p, 0xA191);
    bool last = (rl_orbis_pm4_reg(p, 0xA205) & (1u << 19)) != 0;
    why = rl_fast_unit_control(control, last || d->raster.provoking_last);
    if (why)
        return why;
    if (control != link->seal->control || last != link->seal->provoking_last)
        return "FAST unit input control";
    for (unsigned i = 1; i < 32; ++i)
        if (rl_fast_written(p, 0xA191 + i))
            return "FAST unit input count";
    const uint32_t launch[][2] = { { 0xA1B3, 2 }, { 0xA1B4, 2 }, { 0xA1B6, 1 }, { 0xA1B8, 0 } };
    for (unsigned i = 0; i < sizeof launch / sizeof *launch; ++i)
        if (!rl_fast_written(p, launch[i][0]) || rl_orbis_pm4_reg(p, launch[i][0]) != launch[i][1])
            return "FAST unit pixel launch";
    return NULL;
}

static const char *validate(const rl_fast_unit_input *in)
{
    if (in->ordinary_hit)
        return "FAST ordinary row wins";
    if (!in->pin || in->pins != 1)
        return "unit pin count";
    if (!in->offer || in->offers != 1)
        return "unit offer count";
    if (!in->creation || !in->sealed || !in->start)
        return "unit missing evidence";
    if (!in->no_system_debugger)
        return "unit debugger";
    if (!in->exports_enabled)
        return "unit exports";
    return NULL;
}

static const char *compare_profile(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                   const rl_orbis_pm4_draw *draw, const rl_fast_unit_input *in,
                                   const rl_fast_unit_link_input *link, rl_fast_vector *vectors,
                                   rl_fast_unit_match *out, bool continuous)
{
    if (!in || !out)
        return "unit missing evidence";
    const char *invalid = validate(in);
    if (invalid)
        return invalid;
    if (rl_fast_unit_mixed(in->pin, in->offer, link != NULL))
        return "FAST unit linked plus store";
    rl_fast_unit_launch u;
    const char *stop = rl_fast_unit_profile_snapshot(p, packet, draw, &in->group, &u, link != NULL);
    if (!stop && link)
        stop = effective_link(p, draw, in, link);
    if (!stop && !continuous)
        stop = history(p, in);
    if (!stop)
        stop = receipt(in);
    if (!stop)
        stop = storage(in, link);
    if (!stop)
        stop = identity(in->pin, in->offer, &u, link ? link->seal : NULL);
    if (!stop)
        stop = relocation(p, packet, in, &u);
    if (!stop)
        stop = entry(in, &u, link, vectors);
    if (stop)
        return stop;
    *out = (rl_fast_unit_match){ .open = continuous ? RL_FAST_UNIT_UNOBSERVED_WRITES : RL_FAST_UNIT_SEPARATE_OBSERVATIONS,
        .pin = in->pin,
        .variant = &in->pin->candidate.variants[0], .snapshot = u, .start = *in->start };
    return NULL;
}

const char *rl_orbis_fast_unit_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                     const rl_orbis_pm4_draw *draw, const rl_fast_unit_input *in,
                                     rl_fast_unit_match *out)
{
    return compare_profile(p, packet, draw, in, NULL, NULL, out, false);
}

const char *rl_fast_unit_linked_compare(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                                       const rl_orbis_pm4_draw *draw, const rl_fast_unit_input *in,
                                       const rl_fast_unit_link_input *link, rl_fast_unit_linked_match *out)
{
    if (!link || !out)
        return "FAST unit linked profile";
    rl_fast_unit_linked_match result = { 0 };
    const char *why = compare_profile(p, packet, draw, in, link, result.vectors, &result.unit, false);
    if (!why) {
        result.seal = link->seal;
        result.link = *link->seal;
        *out = result;
    }
    return why;
}

typedef struct {
    rl_fast_unit_input input;
    rl_fast_creation creation;
    rl_fast_unit_capture *capture;
    void *user;
    rl_fast_unit_match result;
    const char *stop;
    bool called;
} observation;

/** @brief Save the queue itself and every allocated register and written bit.
 * The private collection hook may fill separate evidence buffers only. */
static const char *collect(observation *o, rl_orbis_pm4 *p)
{
    size_t bytes = 0;
    for (unsigned i = RL_PM4_SH; i <= RL_PM4_UCONFIG; ++i)
        bytes += 5 * p->profile->ranges[i].count;
    rl_orbis_pm4 *saved = malloc(sizeof *saved + bytes);
    if (!saved)
        return "history storage";
    memcpy(saved, p, sizeof *saved);
    unsigned char *cursor = (unsigned char *)(saved + 1);
    for (unsigned i = RL_PM4_SH; i <= RL_PM4_UCONFIG; ++i) {
        size_t n = p->profile->ranges[i].count;
        memcpy(cursor, p->regs[i], 4 * n);
        memcpy(cursor + 4 * n, p->written[i], n);
        cursor += 5 * n;
    }
    bool ok = o->capture(o->user, p);
    const char *why = NULL;
    if (p->observe || p->observe_done || p->diagnose_draw || rl_shadow_on())
        why = "history observer";
    else if (memcmp(saved, p, sizeof *saved))
        why = "history callback mutation";
    else if (!ok)
        why = "history capture failed";
    cursor = (unsigned char *)(saved + 1);
    for (unsigned i = RL_PM4_SH; !why && i <= RL_PM4_UCONFIG; ++i) {
        size_t n = saved->profile->ranges[i].count;
        if (memcmp(cursor, saved->regs[i], 4 * n) || memcmp(cursor + 4 * n, saved->written[i], n))
            why = "history register mutation";
        cursor += 5 * n;
    }
    if (why)
        memcpy(p, saved, sizeof *saved);
    free(saved);
    return why;
}

static bool prepared(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    observation *o = user;
    if (o->called || !p->fast_writer.sealed) {
        rl_fast_writer_reject("history second draw");
        return false;
    }
    o->called = true;
    rl_fast_creation *c = &o->creation;
    o->stop = rl_fast_writer_snapshot(p, c);
    if (o->stop)
        return true;
    const rl_fast_creation *spans = o->input.creation;
    c->original = spans->original;
    c->created = spans->created;
    c->relocated = spans->relocated;
    c->bound = spans->bound;
    o->input.creation = c;
    o->input.history = p;
    o->stop = collect(o, p);
    o->input.prepared.mapping = __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE);
    if (!o->stop)
        o->stop = compare_profile(p, k, d, &o->input, NULL, NULL, &o->result, true);
    return true;
}

const char *rl_orbis_fast_unit_observe(const rl_fast_unit_input *input, rl_fast_unit_capture *capture,
                                       void *user, rl_fast_unit_match *out)
{
    if (!input || !capture || !out || input->history)
        return "history evidence";
    const char *invalid = validate(input);
    if (invalid)
        return invalid;
    if (rl_fast_unit_mixed(input->pin, input->offer, false))
        return "FAST unit linked plus store";
    if (input->pin->adapter == RL_FAST_UNIT_STORE || input->offer->adapter == RL_FAST_UNIT_STORE)
        return "FAST unit store requires separate observations";
    if (input->pin->candidate.publication_abi == 2 || input->offer->candidate.publication_abi == 2)
        return "FAST unit linked requires separate observations";
    observation o = { .input = *input, .capture = capture, .user = user };
    rl_orbis_pm4_callbacks cb = { .user = &o, .draw = prepared };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    if (!p)
        return "history storage";
    rl_fast_unit_stream s = input->prefix;
    const char *why = rl_fast_writer_attach(p) ? rl_fast_writer_guard(p, s.address, s.commands, s.mapping) :
                                               "history inactive";
    if (!why) {
        bool ok = rl_orbis_pm4_run(p, s.address, s.commands.count);
        why = rl_fast_writer_finish(p, s.commands);
        if (!why)
            why = ok && o.called ? o.stop : "history incomplete draw";
    }
    rl_orbis_pm4_free(p);
    if (!why)
        *out = o.result;
    return why;
}
