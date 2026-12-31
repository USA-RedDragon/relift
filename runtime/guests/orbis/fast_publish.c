/** @file fast_publish.c
 * @brief Bind both private submissions to the original isolated PIX1 epoch. */
#include "fast_publish.h"
#include <stdlib.h>

static bool covers_inputs(const rl_ps_draw_owner *owner, const rl_fast_inputs *in)
{
    if (!owner || !in || !in->cancelled || !in->count || in->count > 64 || owner->count != in->count + 1)
        return false;
    unsigned next = 0;
    for (unsigned i = 0; i < owner->count; ++i) {
        rl_ps_draw_range r = owner->ranges[i].range;
        if (r.target)
            continue;
        if (next == in->count || r.addr != in->span[next].addr || r.bytes != in->span[next].bytes)
            return false;
        ++next;
    }
    return next == in->count;
}

const char *rl_fast_publish(const rl_fast_pair_input *draw, const rl_fast_inputs *in, const rl_fast_output *out)
{
    if (!out || !out->authored_group)
        return "FAST wave to group mapping";
    if (!out->authored_vectors)
        return "FAST start vectors";
    if (out->mode != RL_PS_ISOLATED_FIXTURE || !covers_inputs(out->owner, in))
        return "FAST owner inputs";
    if (atomic_load(in->cancelled))
        return "FAST cancelled";
    rl_fast_pair pair;
    const char *why = rl_orbis_fast_pair(draw ? draw->match : NULL, draw, &pair);
    if (why)
        return why;
    if (pair.profile != RL_FAST_PS_CATALOG || pair.count || pair.candidate->publication_abi != 1)
        return "FAST POS0 catalog only";
    if (out->set.count != 1 || out->set.colors[0].image.width != pair.width ||
        out->set.colors[0].image.height != pair.height)
        return "FAST output extent";
    size_t bytes = (size_t)pair.width * pair.height * 4;
    uint8_t *seed = malloc(bytes);
    if (!seed)
        return "FAST seed storage";
    rl_pix1_sink *sink = NULL;
    why = rl_pix1_sink_begin(&sink, out->mode, out->owner, &out->set, draw->samples, seed, bytes);
    if (!why) {
        rl_fast_target target = { seed, bytes, out->authored_group, out->authored_vectors };
        rl_fast_pixels result = { 0 };
        why = rl_fast_draw(draw, in, &target, &result);
        const char *commit = rl_pix1_sink_finish(&sink, !why, in->cancelled, result.pixels, result.bytes);
        free(result.pixels);
        if (!why)
            why = commit;
    }
    free(seed);
    return why;
}
