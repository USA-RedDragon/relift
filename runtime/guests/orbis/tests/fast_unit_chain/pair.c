/** @file pair.c
 * @brief Exercise the private authored profile without relaxing unit_pair. */
#include "../../fast_pair.c"
#include "chain.h"

const char *chain_pair(const rl_fast_unit_match *fixture, const rl_fast_pair_input *raster, rl_fast_pair *pair)
{
    const rl_orbis_fast_launch *l = &fixture->snapshot.launch;
    const rl_fast_candidate *c = &fixture->pin->candidate;
    if (fixture->open != RL_FAST_UNIT_SEPARATE_OBSERVATIONS || fixture->pin->adapter != 1 ||
        fixture->variant != &c->variants[0] || fixture->variant->waves != 1 ||
        l->primitive != RL_ORBIS_PRIM_TRIANGLES || l->count != 3 || c->math_abi || c->ranges ||
        raster->profile != RL_FAST_PS_AUTHORED || raster->clip || c->link_key[2] != raster->input_count ||
        raster->input_count < 2 || raster->input_count > 31)
        return "chain fixture";
    const char *why = rl_fast_unit_shape(&fixture->snapshot.group);
    if (!why)
        why = rl_fast_unit_bounds(&fixture->snapshot);
    return why ? why : pair_stages(NULL, fixture, 0, raster, pair);
}
