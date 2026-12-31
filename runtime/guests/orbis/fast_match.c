/** @file fast_match.c
 * @brief Match sealed FAST metadata without fetching descriptors or guest data. */
#include "fast_match.h"

#include <string.h>

static bool same_words(rl_fast_words a, rl_fast_words b)
{
    return a.data && b.data && a.count && a.count == b.count && a.count <= SIZE_MAX / sizeof *a.data &&
           !memcmp(a.data, b.data, a.count * sizeof *a.data);
}

static bool same_row(rl_fast_row a, rl_fast_row b)
{
    return a.reg == b.reg && a.mask == b.mask;
}

static bool same_layout(rl_fast_layout a, rl_fast_layout b)
{
    return a.version == b.version && a.indices == b.indices && a.values == b.values &&
           a.vectors == b.vectors && a.stride == b.stride && a.images == b.images &&
           a.ranges == b.ranges && a.words == b.words;
}

static bool valid_placement(const rl_fast_candidate *a)
{
    if (a->user_count > 32 || a->entry_count > a->user_count ||
        a->omitted_count != a->user_count - a->entry_count || (a->user_count <= 11 && a->omitted_count))
        return false;
    bool used[106] = { false };
    uint32_t supplied = 0, omitted = 0;
    for (uint32_t i = 0; i < a->user_count; i++) {
        uint32_t r = a->users[i];
        if (r > 105 || r == 3 || used[r])
            return false;
        used[r] = true;
        if (supplied < a->entry_count && a->entry_users[supplied] == r)
            supplied++;
        else if (omitted < a->omitted_count && a->omitted_users[omitted] == r)
            omitted++;
        else
            return false;
    }
    return true;
}

static rl_fast_layout entry_layout(const rl_fast_candidate *a, uint32_t waves)
{
    uint32_t slots = a->entry_count <= 11 ? 11 : 32;
    uint32_t version = (slots == 11 ? 1u : 3u) + (a->ranges != 0);
    uint32_t vectors = 10 + 2 * slots, stride = vectors + 66 * a->row_count;
    uint32_t images = 48 + waves * stride, ranges = images + (a->images ? 2 : 0);
    for (uint32_t mask = a->images; mask; mask &= mask - 1)
        ranges += 12 * a->image_capacity;
    return (rl_fast_layout){ version, 10, 10 + slots, vectors, stride, images, ranges, ranges + 5 * a->ranges };
}

static const char *match_pair(const rl_fast_candidate *a, const rl_fast_candidate *b)
{
    if (a->version != 1 || a->version != b->version || a->stage != 2 || a->stage != b->stage ||
        a->wave_size != 64 || a->wave_size != b->wave_size)
        return "FAST catalog domain";
    if (!same_words(a->original, b->original))
        return "FAST catalog program";
    if (a->es_lo || a->es_hi || b->es_lo || b->es_hi || a->rsrc1 != b->rsrc1 || a->rsrc2 != b->rsrc2 ||
        a->out_config != b->out_config || a->idx_format != b->idx_format || a->pos_format != b->pos_format ||
        a->vs_out_cntl != b->vs_out_cntl || a->subgroup != b->subgroup || a->gs_instance != b->gs_instance)
        return "FAST catalog controls";
    if (!valid_placement(a) || a->user_count != b->user_count || a->entry_count != b->entry_count ||
        a->omitted_count != b->omitted_count || memcmp(a->users, b->users, sizeof a->users) ||
        memcmp(a->entry_users, b->entry_users, sizeof a->entry_users) ||
        memcmp(a->omitted_users, b->omitted_users, sizeof a->omitted_users))
        return "FAST catalog placement";
    if (!a->rows || !b->rows || !a->row_count || a->row_count > 256 || a->row_count != b->row_count)
        return "FAST catalog rows";
    for (uint32_t i = 0; i < a->row_count; i++)
        if (a->rows[i].reg > 255 || !a->rows[i].mask || (i && a->rows[i - 1].reg >= a->rows[i].reg) ||
            !same_row(a->rows[i], b->rows[i]))
            return "FAST catalog lanes";
    if (a->ranges > 64 || a->ranges != b->ranges || a->images > 7 || a->images != b->images ||
        a->image_capacity > 4 || (a->images == 0) != (a->image_capacity == 0) ||
        a->image_capacity != b->image_capacity)
        return "FAST catalog tables";
    if (a->publication_abi < 1 || a->publication_abi > 3 || a->publication_abi != b->publication_abi ||
        a->scratch_words != b->scratch_words || a->publication_words != b->publication_words ||
        memcmp(a->link_key, b->link_key, sizeof a->link_key) ||
        memcmp(a->link_extension, b->link_extension, sizeof a->link_extension))
        return "FAST catalog links";
    if ((a->math_abi ? a->math_abi != 3 || a->math_set != 1 || a->math_binding != 2 :
         a->math_set || a->math_binding || a->math_required) || a->math_abi != b->math_abi ||
        a->math_set != b->math_set || a->math_binding != b->math_binding ||
        a->math_required != b->math_required || a->nan_stop != b->nan_stop)
        return "FAST catalog arithmetic";
    if (!same_words(a->reader, b->reader))
        return "FAST catalog reader";
    for (uint32_t i = 0; i < 2; i++) {
        const rl_fast_variant *x = &a->variants[i], *y = &b->variants[i];
        if (x->waves != i + 1 || y->waves != x->waves || !same_layout(x->entry, entry_layout(a, i + 1)) ||
            !same_layout(x->entry, y->entry) || !same_words(x->compute, y->compute))
            return "FAST catalog variant";
    }
    return NULL;
}

static const char *match_waves(const rl_fast_candidate *a, const rl_fast_evidence *e)
{
    if (e->groups != 1 || !e->waves || e->waves > 2 || (e->waves == 1 && e->wave[1]))
        return "FAST wave membership";
    for (uint32_t i = 0; i < e->waves; i++) {
        const rl_fast_wave *w = e->wave[i];
        if (!w || w->index != i || ((w->s3 >> 24) & 15) != i)
            return "FAST wave membership";
        if (w->valid != 127 || w->scc > 1)
            return "FAST start scalars";
        if (!w->vectors || w->row_count != a->row_count)
            return "FAST start vectors";
        for (uint32_t j = 0; j < a->row_count; j++)
            if (!same_row(a->rows[j], w->vectors[j].row))
                return "FAST start vectors";
    }
    return NULL;
}

const char *rl_orbis_fast_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                const rl_orbis_pm4_draw *d, const rl_fast_evidence *e,
                                const rl_fast_candidate *trusted, const rl_fast_candidate *slice,
                                size_t count, rl_fast_match *out)
{
    if (!e || !out)
        return "FAST missing evidence";
    if (e->ordinary_hit)
        return "FAST ordinary row wins";
    rl_orbis_fast_launch f;
    const char *stop = rl_orbis_fast_singleton(p, k, d, &f);
    if (stop)
        return stop;
    if (!e->no_system_debugger || !e->exports_enabled)
        return "FAST debug environment";
    if (!trusted || !slice || !count)
        return "FAST missing pair";
    if (count != 1)
        return "FAST ambiguous pair";
    stop = match_pair(trusted, slice);
    if (stop)
        return stop;
    if (e->stage != trusted->stage || !same_words(trusted->original, e->original))
        return "FAST program identity";
    if (!e->relocation_proved || e->es_hi > 255 || !rl_fast_written(p, 0x2CC8) || !rl_fast_written(p, 0x2CC9) ||
        rl_orbis_pm4_reg(p, 0x2CC8) != e->es_lo || rl_orbis_pm4_reg(p, 0x2CC9) != e->es_hi)
        return "FAST program relocation";
    if (e->has_opaque_context) {
        if (!rl_fast_written(p, 0xA2AB))
            return "FAST opaque context unwritten";
        if (rl_orbis_pm4_reg(p, 0xA2AB) != e->opaque_context)
            return "FAST opaque context";
        return "FAST unknown context effect";
    }
    if (!rl_fast_written(p, 0xA207) || rl_orbis_pm4_reg(p, 0xA207) != trusted->vs_out_cntl)
        return "FAST PA_CL_VS_OUT_CNTL";
    if ((f.rsrc1 & 0x00AFF000u) != 0x002C0000u || f.rsrc1 != trusted->rsrc1 || f.rsrc2 != trusted->rsrc2 ||
        f.idx_format != trusted->idx_format || f.pos_format != trusted->pos_format ||
        f.out_config != trusted->out_config || f.subgroup != trusted->subgroup ||
        f.gs_instance != trusted->gs_instance || f.wave_size != trusted->wave_size)
        return "FAST effective controls";
    if (f.user_count != trusted->user_count || e->user_count != f.user_count)
        return "FAST user count";
    for (uint32_t i = 0; i < f.user_count; i++)
        if (trusted->users[i] != e->users[i] || f.user[i] != e->values[i])
            return "FAST user placement or value";
    stop = match_waves(trusted, e);
    if (stop)
        return stop;
    *out = (rl_fast_match){ .candidate = trusted, .variant = &trusted->variants[e->waves - 1],
                            .launch = f, .wave = { e->wave[0], e->wave[1] } };
    return NULL;
}
