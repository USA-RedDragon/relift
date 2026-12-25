#include "beeper.h"

#include <string.h>

void rl_pc98_beeper_reset(rl_pc98_beeper *b, uint32_t hz)
{
    memset(b, 0, sizeof *b);
    b->hz = hz;
}

void rl_pc98_beeper_update(rl_pc98_beeper *b, const rl_pc98_pit *pit, bool enabled, uint64_t ns)
{
    if (b->count > 0 && b->log[b->count - 1].ns == ns)
        b->count--;
    if (b->count == RL_PC98_BEEPER_LOG) {
        memmove(&b->log[0], &b->log[1], (RL_PC98_BEEPER_LOG - 1) * sizeof b->log[0]);
        b->count--;
    }
    rl_pc98_beeper_seg *s = &b->log[b->count++];
    s->ns = ns;
    s->ch = pit->ch[1];
    s->enabled = enabled;
}

void rl_pc98_beeper_render(const rl_pc98_beeper *b, int16_t *out, size_t n, uint32_t rate, uint64_t start_ns)
{
    unsigned seg = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t t = start_ns + (uint64_t)i * 1000000000ull / rate;
        while (seg + 1 < b->count && b->log[seg + 1].ns <= t)
            seg++;
        if (b->count == 0 || b->log[seg].ns > t || !b->log[seg].enabled) {
            out[i] = 0;
            continue;
        }
        out[i] = rl_pc98_pit_ch_output(&b->log[seg].ch, b->hz, t) ? RL_PC98_BEEPER_AMP : -RL_PC98_BEEPER_AMP;
    }
}

void rl_pc98_beeper_discard(rl_pc98_beeper *b, uint64_t ns)
{
    unsigned keep = 0;
    for (unsigned i = 0; i < b->count; i++)
        if (b->log[i].ns <= ns)
            keep = i;
    if (keep > 0) {
        memmove(&b->log[0], &b->log[keep], (b->count - keep) * sizeof b->log[0]);
        b->count -= keep;
    }
}
