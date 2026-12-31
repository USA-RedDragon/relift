/** @file fast_unit_run.c
 * @brief Narrow a sealed fixture to one worker and verify its private result. */
#include "fast_unit_run_internal.h"
#include "fast_unit_resources.h"
#include <string.h>

const char *rl_fast_unit_preflight(const rl_fast_unit_match *m, const rl_fast_unit_linked_match *linked,
                                   const rl_fast_inputs *in, rl_fast_wave *wave)
{
    if (!m || !m->pin || !in || !in->cancelled || m->open != RL_FAST_UNIT_SEPARATE_OBSERVATIONS)
        return "FAST unit request";
    if (rl_fast_unit_mixed(m->pin, m->pin, linked != NULL))
        return "FAST unit linked plus store";
    const rl_fast_unit_pin *pin = m->pin;
    const rl_fast_candidate *c = &pin->candidate;
    const rl_fast_unit_group *g = &m->snapshot.group;
    const rl_orbis_fast_launch *f = &m->snapshot.launch;
    const rl_fast_unit_start *s = &m->start;
    const char *why = rl_fast_unit_shape(g);
    if (!why)
        why = rl_fast_unit_bounds(&m->snapshot);
    if (why)
        return why;
    if (linked) {
        if (&linked->unit != m)
            return "FAST unit linked profile";
        why = rl_fast_unit_link_check(&linked->link, pin);
        if (why)
            return why;
    }
    bool store = pin->adapter == RL_FAST_UNIT_STORE;
    if ((!store && pin->adapter != 1) || pin->contract != g->contract || pin->groups != g->groups || pin->start_valid != 127)
        return "FAST unit pin";
    if (m->variant != &c->variants[0] || m->variant->waves != g->waves)
        return "FAST unit wave";
    for (unsigned i = 0; i < 2; ++i) {
        if (memcmp(pin->slots[i].declared, g->declared, sizeof g->declared) ||
            memcmp(pin->slots[i].reserved, g->reserved, sizeof g->reserved))
            return "FAST unit slot key";
    }
    if (f->count != 3 || f->primitive != RL_ORBIS_PRIM_TRIANGLES || f->initiator != 2 || f->instances != 1 ||
        f->wave_size != g->wave_size || f->subgroup != 1 || c->subgroup != f->subgroup || f->threads_field ||
        f->stages != 0x82030 || f->ge_cntl != 0x601 || f->onchip != 0x400803 || f->max_output != 3 ||
        f->max_vert_out != 3 || f->gs_instance || f->out_primitive != 2 || f->rsrc1 != c->rsrc1 ||
        f->rsrc2 != 18 || f->rsrc2 != c->rsrc2 || f->idx_format != 1 || f->pos_format != 4 ||
        f->out_config != (linked ? 0u : 128u) || m->snapshot.vs_out_cntl)
        return "FAST unit launch";
    if (in->count != 1)
        return "FAST unit span count";
    why = rl_fast_unit_math(c, in);
    if (why)
        return why;
    if (c->ranges || c->publication_abi != (linked ? 2u : 1u))
        return "FAST unit profile";
    if (s->user_count != 9 || s->user_count != f->user_count || s->user_count != c->user_count ||
        memcmp(s->users, c->users, sizeof s->users) || memcmp(s->values, f->user, sizeof s->values) ||
        s->valid != pin->start_valid || s->index || s->row_count != (store ? 6u : 5u) ||
        (!linked && s->row_count != c->row_count))
        return "FAST unit entry";
    *wave = (rl_fast_wave){ s->valid, s->index, s->s3, s->exec_lo, s->exec_hi, s->scc, s->vcc_lo,
                            s->vcc_hi, c->row_count, linked ? linked->vectors : s->vectors };
    return NULL;
}

/** @brief Under the scratch read lock. The shared collector checks the
 * active worker, sender and group status. The caller has checked both
 * extents. Each PARAM owns 128 five-word slots and three live vertices. */
const char *rl_fast_unit_scratch(const rl_fast_unit_group *g, const rl_fast_candidate *c, uint32_t *param,
                                 const uint32_t *h, uint32_t position[12])
{
    if (h[1] & (1u << 27))
        return "FAST unit nonleader export";
    if (h[1] || h[3] || h[5] || h[7] || h[9] || h[12] || h[13] || h[14] || h[15])
        return "FAST unit extra worker";
    if (h[6] > g->declared[0] || h[6] > g->reserved[0])
        return "FAST unit vertex limit";
    if (h[8] > g->declared[1] || h[8] > g->reserved[1])
        return "FAST unit primitive limit";
    if (h[6] != 3 || h[8] != g->primitives)
        return "FAST unit count";
    uint32_t count = c->link_key[2];
    if (count > RL_FAST_UNIT_MAX_PARAMS || c->link_key[1])
        return "FAST unit plane count";
    const uint32_t writes[] = { c->link_key[3], c->link_key[4], c->link_extension[0], c->link_extension[1] };
    for (unsigned n = count; n < 32; ++n)
        if ((writes[n / 8] >> (4 * (n % 8))) & 15)
            return "FAST unit parameter mask";
    unsigned planes = 3 + (count < 9 ? 9 : count);
    for (unsigned plane = 0; plane < planes; ++plane) {
        unsigned n = plane >= 3 ? plane - 3 : count;
        uint32_t mask = n < count ? (writes[n / 8] >> (4 * (n % 8))) & 15 : 0;
        if (n < count && !mask)
            return "FAST unit parameter mask";
        for (unsigned slot = 0; slot < 128; ++slot) {
            const uint32_t *p = h + 16 + (128 * plane + slot) * 5;
            bool primitive = plane == 0 && slot == g->primitive_lane;
            bool vertex = plane == 1 && slot < h[6];
            if (slot >= 64 && p[0])
                return "FAST unit nonleader export";
            bool parameter = mask && slot < h[6];
            if (parameter) {
                if (p[0] != mask)
                    return "FAST unit parameter mask";
                for (unsigned i = 0; i < 4; ++i) {
                    if (!(mask & (1u << i)) && p[1 + i])
                        return "FAST unit inactive channel";
                    param[12 * n + 4 * slot + i] = p[1 + i];
                }
            } else if (p[0] != (primitive ? 1u : vertex ? 15u : 0u))
                return "FAST unit slot mask";
            if (count > 1 && plane >= 3 && !parameter && (p[1] || p[2] || p[3] || p[4]))
                return "FAST unit stale plane";
            if (vertex)
                memcpy(position + 4 * slot, p + 1, 4 * sizeof *p);
        }
    }
    uint32_t packed = g->indices[0] | (g->indices[1] << 10) | (g->indices[2] << 20);
    return h[17] == packed ? NULL : "FAST unit packed order";
}

/** @brief After the physical command and index checks. */
const char *rl_fast_unit_record(const rl_fast_unit_group *g, const rl_fast_candidate *c,
                                const uint32_t position[12],
                                const uint32_t *param, const uint32_t *record)
{
    if (memcmp(record + 512, g->indices, sizeof g->indices))
        return "FAST unit index order";
    if (memcmp(record, position, 12 * sizeof *record))
        return "FAST unit position";
    for (unsigned i = 12; i < 896; ++i)
        if ((i < 512 || i >= 515) && record[i])
            return "FAST unit stray output";
    unsigned base = c->publication_abi == 3 ? 914 : 910;
    for (unsigned n = 0; n < c->link_key[2]; ++n) {
        const uint32_t *plane = record + base + 512 * n;
        if (memcmp(plane, param + 12 * n, 12 * sizeof *record))
            return "FAST unit parameter value";
        for (unsigned i = 12; i < 512; ++i)
            if (plane[i])
                return "FAST unit stray parameter";
    }
    return NULL;
}
