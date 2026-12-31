#ifndef RELIFT_ORBIS_PIXEL_RG_H
#define RELIFT_ORBIS_PIXEL_RG_H

#include "orbis.h"
#include "pm4.h"

static inline bool rl_orbis_rg_target(const rl_orbis_graphics *ps, const rl_orbis_color *color,
                                      unsigned format, unsigned mask)
{
    if (!ps || ps->shader_mask != 3 ||
        (ps->requirements != RL_ORBIS_PS_NO_LIVE_INPUTS &&
         (ps->requirements & ~RL_ORBIS_PS_PARAM0_ZW) != RL_ORBIS_PS_PERSP_PARAM0))
        return true;
    return color->format == RL_ORBIS_RG8 && format == 4 && mask == 3 && color->write_mask == 3 && !color->blend;
}

#endif
