#ifndef RELIFT_TEAK_TIMER_H
#define RELIFT_TEAK_TIMER_H

#include <relift/teak/icu.h>

typedef struct {
    uint16_t config, start[2], visible[2];
    uint32_t count;
} rl_teak_timer;

static inline void rl_teak_timer_publish(rl_teak_timer *timer)
{
    if (!(timer->config & 0x200)) return;
    timer->visible[0] = (uint16_t)timer->count;
    timer->visible[1] = (uint16_t)(timer->count >> 16);
}

static inline void rl_teak_timer_reload(rl_teak_timer *timer)
{
    timer->count = (uint32_t)timer->start[1] << 16 | timer->start[0];
    rl_teak_timer_publish(timer);
}

static inline void rl_teak_timer_tick(rl_teak_timer *timer, rl_teak_icu *icu, unsigned index, bool event)
{
    unsigned mode = (timer->config >> 2) & 3;
    if ((timer->config & 0x100) || (mode == 3) != event) return;
    if (timer->count || mode == 2) {
        --timer->count;
        rl_teak_timer_publish(timer);
        if (!timer->count) rl_teak_icu_trigger(icu, (uint16_t)(0x400u >> index));
    } else if (mode == 1) {
        rl_teak_timer_reload(timer);
    }
}

static inline bool rl_teak_timer_mmio(rl_teak_timer *timers, rl_teak_icu *icu,
                                      uint16_t offset, bool write, uint16_t *word)
{
    unsigned index = (offset >> 4) & 1;
    rl_teak_timer *timer = &timers[index];
    unsigned reg = offset & 15;
    if (reg == 0) {
        if (!write) *word = timer->config;
        else {
            if (*word & ~0x70cu) return false;
            timer->config = *word & 0x30c;
            if ((*word & 0x400) && (*word & 12) != 8) rl_teak_timer_reload(timer);
        }
    } else if (reg == 2) {
        if (!write) *word = 0;
        else if (*word) rl_teak_timer_tick(timer, icu, index, true);
    } else if (reg <= 10 && !(reg & 1)) {
        uint16_t *field = reg < 8 ? &timer->start[(reg - 4) / 2] : &timer->visible[(reg - 8) / 2];
        if (write) *field = *word;
        else *word = *field;
    } else return false;
    return true;
}

#endif
