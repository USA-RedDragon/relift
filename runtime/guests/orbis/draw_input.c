#include "draw.h"
#include "draw_input.h"
#include "pm4_pair.h"

#include <string.h>

bool rl_draw_capture_read(const rl_orbis_pm4 *p, rl_shadow_kind kind, uint64_t address, void *dst, size_t bytes)
{
    rl_draw_capture *capture = p->isolated_draw;
    if (capture->stop)
        return false;
    rl_ps_input key = { .address = address, .bytes = bytes };
    switch (kind) {
    case SH_SHADER: key.kind = RL_PS_SHADER; break;
    case SH_DESCRIPTOR: key.kind = RL_PS_DESCRIPTOR; break;
    case SH_CONSTANT: key.kind = RL_PS_CONSTANT; break;
    case SH_INDEX: key.kind = RL_PS_INDEX; break;
    case SH_VERTEX: key.kind = RL_PS_VERTEX; break;
    case SH_TEXTURE: key.kind = RL_PS_TEXTURE; break;
    case SH_TARGET: key.kind = RL_PS_COLOR; break;
    case SH_DEPTH: key.kind = RL_PS_DEPTH; break;
    case SH_STENCIL: key.kind = RL_PS_STENCIL; break;
    case SH_METADATA: key.kind = RL_PS_METADATA; break;
    default:
        capture->stop = "PS inputs unsupported read";
        return false;
    }
    if (capture->replay)
        capture->stop = rl_ps_inputs_restore(capture->inputs, key, dst);
    else if (!rl_shadow_read(p, kind, address, dst, bytes))
        capture->stop = "PS inputs unreadable";
    else
        capture->stop = rl_ps_inputs_add(capture->inputs, key, dst);
    return !capture->stop;
}

static const char *launch_copy(rl_draw_capture *capture, rl_ps_input key, void *dst, const void *src)
{
    if (capture->replay)
        return rl_ps_inputs_restore(capture->inputs, key, dst);
    memcpy(dst, src, key.bytes);
    return rl_ps_inputs_add(capture->inputs, key, dst);
}

static const char *launch_state(rl_orbis_pm4 *attempt, const rl_orbis_pm4 *source)
{
    for (unsigned s = 0; s < RL_PM4_SPACES; ++s) {
        rl_orbis_pm4_range range = source->profile->ranges[s];
        if (!range.count)
            continue;
        uint8_t *written = attempt->written[s];
        rl_ps_input mask = { RL_PS_WRITTEN, range.first * 4, range.count };
        const char *stop = launch_copy(attempt->isolated_draw, mask, written, source->written[s]);
        if (stop)
            return stop;
        for (unsigned i = 0; i < range.count;) {
            if (!written[i]) {
                ++i;
                continue;
            }
            unsigned start = i;
            while (i < range.count && written[i])
                ++i;
            rl_ps_input key = { RL_PS_LAUNCH, (range.first + start) * 4, (i - start) * 4 };
            stop = launch_copy(attempt->isolated_draw, key, attempt->regs[s] + start, source->regs[s] + start);
            if (stop)
                return stop;
        }
    }
    return NULL;
}

bool rl_orbis_draw_isolated(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                            const rl_orbis_pm4_draw *d, rl_ps_inputs *inputs, void *color, size_t bytes)
{
    if (!program || !k || !d || !color || !bytes || p->profile != &rl_orbis_pm4_gfx10 || !p->read ||
        !p->ordered_memory || p->acb || p->worker || p->mec_end || p->isolated_draw || p->error[0] ||
        p->observe || p->observe_done || p->launch_writers || rl_shadow_on() || rl_pair_on())
        return rl_orbis_pm4_fail(p, k, "PS inputs require isolated GFX10 draw");
    rl_draw_capture capture = { .inputs = inputs, .color = color, .bytes = bytes };
    capture.stop = rl_ps_inputs_begin(inputs, &capture.replay);
    if (capture.stop)
        return rl_orbis_pm4_fail(p, k, "%s", capture.stop);
    rl_orbis_pm4 *attempt = rl_orbis_pm4_new(p->profile, (rl_orbis_pm4_callbacks){ 0 });
    if (!attempt)
        return rl_orbis_pm4_fail(p, k, "PS inputs PM4 allocation");
    attempt->isolated_draw = &capture;
    attempt->ordered_memory = true;
    attempt->read = p->read;
    attempt->write = NULL;
    attempt->graphics_index = p->graphics_index;
    capture.stop = launch_state(attempt, p);
    bool ok = !capture.stop && rl_orbis_draw_catalog(program, attempt, k, d);
    if (ok && !capture.stop && !capture.replay)
        capture.stop = rl_ps_inputs_seal(inputs);
    if (capture.stop || !ok)
        ok = rl_orbis_pm4_fail(p, k, "%s", capture.stop ? capture.stop : attempt->error);
    rl_orbis_pm4_free(attempt);
    return ok;
}
