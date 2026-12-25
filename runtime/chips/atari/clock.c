/**
 * @file clock.c
 * @brief The machine clocks: NTSC 315/176 MHz (the 3.579545 MHz color
 * burst over two), PAL 1.7734475 MHz (the 4.43361875 MHz burst times
 * four over ten).
 */
#include "antic.h"

uint64_t rl_atari_clock_hz_numerator(rl_atari_region region)
{
    return region == RL_ATARI_PAL ? 17734475u : 315000000u;
}

uint64_t rl_atari_clock_hz_denominator(rl_atari_region region) { return region == RL_ATARI_PAL ? 10u : 176u; }
