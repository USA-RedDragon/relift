/**
 * @file ps1_int.h
 * @brief The machine's state, shared by its files (mem.c, timers.c).
 */
#ifndef RELIFT_PS1_INT_H
#define RELIFT_PS1_INT_H

#include "ps1.h"

#include <relift/sched.h>

/** @brief One root counter: its registers, the cycle they are current at and whether its one-shot interrupt fired. */
typedef struct ps1_timer {
    uint16_t counter;
    uint16_t target;
    uint32_t mode;
    uint64_t at;
    bool fired;
} ps1_timer;

struct rl_ps1 {
    uint8_t ram[RL_PS1_RAM_SIZE];
    uint32_t i_stat;
    uint32_t i_mask;
    rl_sched *s;
    rl_sched_cpu *k;
    uint64_t now;
    ps1_timer timer[3];
    rl_event timer_event[3];
    uint8_t scratch[RL_PS1_SCRATCH_SIZE];
    uint8_t bios[RL_PS1_BIOS_SIZE];
    uint32_t mc1[9];
    uint32_t ram_size;
    uint32_t cache_ctrl;
    bool isolated;
    rl_ps1_io io;
    rl_ps1_stats stats;
};

/** @brief The CPU's cycle now: the scheduler CPU's, or the time rl_ps1_set_now gave without one. */
uint64_t ps1_now(const rl_ps1 *m);
/** @brief The counters at reset: 0, mode with no interrupt request (bit 10 set). */
void ps1_timers_reset(rl_ps1 *m);
/** @brief A read of the timer registers (0x1F801100 to 0x1F80112F). */
bool ps1_timers_read(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t *value);
/** @brief A write of the timer registers. */
bool ps1_timers_write(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t value);

#endif
