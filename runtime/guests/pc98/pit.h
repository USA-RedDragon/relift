/**
 * @file pit.h
 * @brief The i8253/i8254 interval timer of the PC-98 (ports 71h, 73h, 75h
 * data of channels 0-2 and 77h control): the shared rl_i8253 chip
 * (chips/i8253, see NOTICE-neetan) at the PC-98 clocks. Channel 0 drives
 * IRQ0 (the system tick), channel 1 the beeper and channel 2 the RS-232C
 * baud clock.
 */
#ifndef RELIFT_PC98_PIT_H
#define RELIFT_PC98_PIT_H

#include "i8253.h"

/** @brief The clock of the 5/10 MHz lineage, Hz. */
#define RL_PC98_PIT_HZ_5_10 2457600u
/** @brief The clock of the 8 MHz lineage, Hz. */
#define RL_PC98_PIT_HZ_8 1996800u

typedef rl_i8253_ch rl_pc98_pit_ch;
typedef rl_i8253_bus rl_pc98_pit_bus;
typedef rl_i8253 rl_pc98_pit;

/** @brief Power on at hz: every channel unprogrammed (mode 0, output low, gates high). */
static inline void rl_pc98_pit_reset(rl_pc98_pit *p, uint32_t hz, const rl_pc98_pit_bus *bus)
{
    rl_i8253_reset(p, hz, RL_I8253_VARIANT_8253, bus);
}

static inline void rl_pc98_pit_run(rl_pc98_pit *p, uint64_t ns)
{
    rl_i8253_run(p, ns);
}

static inline void rl_pc98_pit_write_data(rl_pc98_pit *p, unsigned ch, uint8_t v, uint64_t ns)
{
    rl_i8253_write_data(p, ch, v, ns);
}

static inline void rl_pc98_pit_write_control(rl_pc98_pit *p, uint8_t v, uint64_t ns)
{
    rl_i8253_write_control(p, v, ns);
}

static inline uint8_t rl_pc98_pit_read_data(rl_pc98_pit *p, unsigned ch, uint64_t ns)
{
    return rl_i8253_read_data(p, ch, ns);
}

static inline void rl_pc98_pit_set_gate(rl_pc98_pit *p, unsigned ch, bool level, uint64_t ns)
{
    rl_i8253_set_gate(p, ch, level, ns);
}

static inline bool rl_pc98_pit_output(rl_pc98_pit *p, unsigned ch, uint64_t ns)
{
    return rl_i8253_output(p, ch, ns);
}

static inline uint16_t rl_pc98_pit_count(rl_pc98_pit *p, unsigned ch, uint64_t ns)
{
    return rl_i8253_count(p, ch, ns);
}

static inline bool rl_pc98_pit_ch_output(const rl_pc98_pit_ch *c, uint32_t hz, uint64_t ns)
{
    return rl_i8253_ch_output(c, hz, ns);
}

static inline uint64_t rl_pc98_pit_next_event(const rl_pc98_pit *p)
{
    return rl_i8253_next_event(p);
}

#endif
