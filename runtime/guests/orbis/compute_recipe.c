#include "compute.h"
#include "compute_recipe.h"

#include <string.h>

bool rl_orbis_recipe_eval(const rl_orbis_compute *k, const rl_orbis_pm4 *p, uint32_t out[4])
{
    uint32_t values[128];
    if (!k->recipe || k->recipe_count < 4 || k->recipe_count > sizeof values / sizeof *values)
        return false;
    uint32_t users = (k->rsrc2 >> 1) & 31;
    if (users > 16)
        return false;
    for (size_t i = 0; i < k->recipe_count; ++i) {
        const rl_orbis_recipe_op *step = &k->recipe[i];
        switch (step->kind) {
        case RL_ORBIS_RECIPE_CONST:
            values[i] = step->a;
            break;
        case RL_ORBIS_RECIPE_USER:
            if (step->a >= users)
                return false;
            values[i] = rl_orbis_pm4_reg(p, 0x2e40 + step->a);
            break;
        case RL_ORBIS_RECIPE_BITSET1:
            if (step->a >= i || step->b >= i)
                return false;
            values[i] = values[step->a] | (UINT32_C(1) << (values[step->b] & 31));
            break;
        case RL_ORBIS_RECIPE_COPY:
            if (step->a >= i)
                return false;
            values[i] = values[step->a];
            break;
        default:
            return false;
        }
    }
    memcpy(out, values + k->recipe_count - 4, sizeof(uint32_t) * 4);
    return true;
}
