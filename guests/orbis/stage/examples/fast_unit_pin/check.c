/** @file check.c
 * @brief Compile and inspect the authored generator output, without PM4 or a device. */
#include "fast_unit_pin.h"
#include <string.h>
#include "unit.inc"

static bool independent(rl_fast_words a, rl_fast_words b)
{
    return a.count && a.count == b.count && a.data != b.data &&
           !memcmp(a.data, b.data, a.count * sizeof *a.data);
}

static bool profile(const rl_fast_unit_pin *pin)
{
    const rl_fast_candidate *c = &pin->candidate;
    if (pin->adapter != 1 || pin->contract != RL_FAST_UNIT_GROUP_DRAW || pin->contract != 2 ||
        pin->groups != 1 || pin->start_valid != 127 || pin->header.count != 63 ||
        pin->reachable.count != 11 || c->original.count != 12 ||
        memcmp(pin->reachable.data, c->original.data, pin->reachable.count * sizeof(uint32_t)))
        return false;
    if (c->version != 1 || c->stage != 2 || c->wave_size != 64 || c->es_lo || c->es_hi ||
        c->rsrc1 != 0x002c0007 || c->rsrc2 != 18 || c->out_config != 128 || c->idx_format != 1 ||
        c->pos_format != 4 || c->vs_out_cntl || c->subgroup != 1 || c->gs_instance ||
        c->ranges || c->images || c->image_capacity || c->math_abi || c->math_required ||
        c->publication_abi != 1 || c->publication_words != 901 || !c->scratch_words)
        return false;
    const uint32_t regs[] = { 0, 1, 2, 4, 5, 6, 7, 8, 9 };
    if (c->user_count != 9 || c->entry_count != 9 || c->omitted_count || c->row_count != 5 ||
        memcmp(c->users, regs, sizeof regs) || memcmp(c->entry_users, regs, sizeof regs))
        return false;
    for (uint32_t i = 0; i < 5; ++i)
        if (c->rows[i].reg != (i == 4 ? 7 : i) || !c->rows[i].mask)
            return false;
    for (uint32_t i = 0; i < 2; ++i) {
        const rl_fast_unit_slots *key = &pin->slots[i];
        const rl_fast_variant *v = &c->variants[i];
        if (key->declared[0] != 3 || key->declared[1] != 1 || key->reserved[0] != 3 || key->reserved[1] != 1 ||
            v->waves != i + 1 || v->entry.version != 1 || !v->entry.words || !v->compute.count)
            return false;
    }
    return true;
}

int main(void)
{
    const rl_fast_candidate *a = &unit_build.candidate, *b = &unit_offer.candidate;
    if (!profile(&unit_build) || !profile(&unit_offer))
        return 1;
    if (!independent(unit_build.header, unit_offer.header) || !independent(unit_build.reachable, unit_offer.reachable) ||
        !independent(a->original, b->original) || !independent(a->reader, b->reader) || a->rows == b->rows)
        return 2;
    for (uint32_t i = 0; i < 2; ++i)
        if (!independent(a->variants[i].compute, b->variants[i].compute))
            return 3;
    puts("Independent authored unit pins: both keys and modules");
    return 0;
}
