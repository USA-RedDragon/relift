#ifndef RELIFT_ORBIS_DRAW_INPUT_H
#define RELIFT_ORBIS_DRAW_INPUT_H

#include "pm4_shadow.h"
#include "ps_inputs.h"

typedef struct rl_draw_capture {
    rl_ps_inputs *inputs;
    bool replay;
    const char *stop;
    void *color;
    size_t bytes;
} rl_draw_capture;

bool rl_draw_capture_read(const rl_orbis_pm4 *p, rl_shadow_kind kind, uint64_t address, void *dst, size_t bytes);

static inline bool rl_draw_read(const rl_orbis_pm4 *p, rl_shadow_kind kind, uint64_t address, void *dst, size_t bytes)
{
    if (p->isolated_draw)
        return rl_draw_capture_read(p, kind, address, dst, bytes);
    return rl_shadow_read(p, kind, address, dst, bytes);
}

#endif
