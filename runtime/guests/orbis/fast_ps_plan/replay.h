/** @file replay.h
 * @brief Private tail of draw_input.c in the authored harness. */
#include "plan.h"

const char *rl_fast_ps_build(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                             const rl_orbis_pm4_draw *draw, rl_fast_ps_plan *out)
{
    if (!out)
        return "PS output";
    *out = (rl_fast_ps_plan){ 0 };
    bool sealed = false;
    if (!p || p->profile != &rl_orbis_pm4_gfx10 || !p->isolated_draw || !p->isolated_draw->replay ||
        p->isolated_draw->stop || rl_ps_inputs_begin(p->isolated_draw->inputs, &sealed) || !sealed)
        return "PS sealed replay";
    const char *stop = launch_state(p, p);
    if (stop)
        return stop;
    return rl_fast_ps_derive(program, p, k, draw, out);
}
