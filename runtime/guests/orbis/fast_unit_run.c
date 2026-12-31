/** @file fast_unit_run.c
 * @brief Narrow a sealed fixture to one worker and verify its private result. */
#include "fast_unit_run_internal.h"
#include <string.h>

const char *rl_fast_unit_preflight(const rl_fast_unit_match *m, const rl_fast_inputs *in, rl_fast_wave *wave)
{
    if (!m || !m->pin || !in || !in->cancelled || m->open != RL_FAST_UNIT_SEPARATE_OBSERVATIONS)
        return "FAST unit request";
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
    if (pin->adapter != 1 || pin->contract != g->contract || pin->groups != g->groups || pin->start_valid != 127)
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
        f->out_config != 128 || m->snapshot.vs_out_cntl)
        return "FAST unit launch";
    if (in->count != 1)
        return "FAST unit span count";
    if (c->ranges || c->math_abi || c->publication_abi != 1)
        return "FAST unit profile";
    if (s->user_count != 9 || s->user_count != f->user_count || s->user_count != c->user_count ||
        memcmp(s->users, c->users, sizeof s->users) || memcmp(s->values, f->user, sizeof s->values) ||
        s->valid != pin->start_valid || s->index || s->row_count != 5 || s->row_count != c->row_count)
        return "FAST unit entry";
    *wave = (rl_fast_wave){ s->valid, s->index, s->s3, s->exec_lo, s->exec_hi, s->scc, s->vcc_lo,
                            s->vcc_hi, s->row_count, s->vectors };
    return NULL;
}

/** @brief Under the scratch read lock. The shared collector checks the
 * active worker, sender and group status. ABI 1 has twelve zero-seeded
 * planes of 128 five-word slots, only PRIM and POS0 enabled here. */
const char *rl_fast_unit_scratch(const rl_fast_unit_group *g, const uint32_t *h, uint32_t position[12])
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
    for (unsigned plane = 0; plane < 12; ++plane) {
        for (unsigned slot = 0; slot < 128; ++slot) {
            const uint32_t *p = h + 16 + (128 * plane + slot) * 5;
            bool primitive = plane == 0 && slot == g->primitive_lane;
            bool vertex = plane == 1 && slot < h[6];
            if (slot >= 64 && p[0])
                return "FAST unit nonleader export";
            if (p[0] != (primitive ? 1u : vertex ? 15u : 0u))
                return "FAST unit slot mask";
            if (vertex)
                memcpy(position + 4 * slot, p + 1, 4 * sizeof *p);
        }
    }
    uint32_t packed = g->indices[0] | (g->indices[1] << 10) | (g->indices[2] << 20);
    return h[17] == packed ? NULL : "FAST unit packed order";
}

/** @brief After the physical command and index checks. */
const char *rl_fast_unit_record(const rl_fast_unit_group *g, const uint32_t position[12], const uint32_t *record)
{
    if (memcmp(record + 512, g->indices, sizeof g->indices))
        return "FAST unit index order";
    if (memcmp(record, position, 12 * sizeof *record))
        return "FAST unit position";
    for (unsigned i = 12; i < 896; ++i)
        if ((i < 512 || i >= 515) && record[i])
            return "FAST unit stray output";
    return NULL;
}
