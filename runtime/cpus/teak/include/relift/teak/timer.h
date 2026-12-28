#ifndef RELIFT_TEAK_TIMER_H
#define RELIFT_TEAK_TIMER_H

#include <relift/teak/icu.h>

typedef struct {
    uint16_t config, forced, start[2], visible[2], pwm[2];
    uint8_t phase;
    bool divided;
    uint32_t count;
} rl_teak_timer;

static inline void rl_teak_timers_divided(rl_teak_timer *timers)
{
    timers[0].divided = true;
    timers[1].divided = true;
}

static inline unsigned rl_teak_timer_mode(const rl_teak_timer *timer)
{
    unsigned mode = (timer->config >> 2) & 7;
    return mode == 7 ? 0 : mode;
}

static inline void rl_teak_timer_publish(rl_teak_timer *timer)
{
    if (!((timer->config | timer->forced) & 0x200)) return;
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
    unsigned mode = rl_teak_timer_mode(timer);
    if (((timer->config | timer->forced) & 0x100) || (mode == 3) != event) return;
    if (!event && timer->divided) {
        static const uint8_t divisors[] = {1, 2, 4, 16};
        if (timer->config & 0x1000) return;
        if (++timer->phase < divisors[timer->config & 3]) return;
        timer->phase = 0;
    }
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
        if (!write) *word = timer->config | timer->forced;
        else {
            unsigned allowed = timer->divided ? 0x371f : 0x70c;
            if ((*word & 0x10) && (*word & 0x1c) != 0x1c) return false;
            if (*word & ~allowed) return false;
            if (timer->divided && (*word & 0x1c) == 12 && (*word & 0x1003)) return false;
            if (((timer->config ^ *word) & 0x1003) || (*word & 0x400)) timer->phase = 0;
            timer->config = *word & ~0x400u;
            if (timer->divided) {
                rl_teak_timer *peer = &timers[index ^ 1];
                peer->forced = (*word & 0x2000) ? (uint16_t)(0x200u >> index) : 0;
                rl_teak_timer_publish(peer);
                rl_teak_timer_publish(timer);
            }
            if ((*word & 0x400) && (*word & 12) != 8) rl_teak_timer_reload(timer);
        }
    } else if (reg == 2) {
        if (!write) *word = 0;
        else if (timer->divided ? (*word & 1) : *word) rl_teak_timer_tick(timer, icu, index, true);
    } else if (reg <= 10 && !(reg & 1)) {
        if (timer->divided && write && reg >= 8) return false;
        uint16_t *field = reg < 8 ? &timer->start[(reg - 4) / 2] : &timer->visible[(reg - 8) / 2];
        if (write) *field = *word;
        else *word = *field;
    } else if (timer->divided && (reg == 12 || reg == 14)) {
        uint16_t *field = &timer->pwm[(reg - 12) / 2];
        if (write) *field = *word;
        else *word = *field;
    } else return false;
    return true;
}

#endif
