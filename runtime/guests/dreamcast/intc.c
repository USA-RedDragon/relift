/**
 * @file intc.c
 * @brief The SH-4 interrupt controller (dc.h): ICR, IPRA to IPRC, the
 * on-chip requests, the level-encoded IRL input Holly drives, and the
 * choice of the interrupt the CPU takes.
 *
 * Facts: SH7750 manual section 19. IRL3-0 at value n below 15 requests
 * level 15 - n with INTEVT 0x200 + 0x20 * n (table 19.3, ICR.IRLM 0). An
 * on-chip source takes the level of its IPR field (table 19.5); a level of
 * 0 masks it. Among requests of one level, the order is IRL, then the
 * order of rl_dc_irq (the default priority column of table 19.5).
 */
#include "dc_int.h"

/** @brief ICR bits a write changes: MAI, NMIB, NMIE, IRLM. */
#define ICR_MASK 0x4380u

/** @brief INTEVT codes of the on-chip sources, in rl_dc_irq order (table 19.5). */
static const uint16_t intevt[RL_DC_IRQ_COUNT] = {
    0x600, 0x620, 0x640, 0x660, 0x680, 0x6A0, 0x6C0, 0x400, 0x420, 0x440, 0x460, 0x480, 0x4A0,
    0x4C0, 0x4E0, 0x500, 0x520, 0x540, 0x700, 0x720, 0x740, 0x760, 0x560, 0x580, 0x5A0,
};

/** @brief The IPR register (0 to 2 for A to C) and nibble (3 for bits 15:12) of each source. */
static const uint8_t ipr_of[RL_DC_IRQ_COUNT][2] = {
    { 2, 0 }, { 2, 3 }, { 2, 2 }, { 2, 2 }, { 2, 2 }, { 2, 2 }, { 2, 2 }, { 0, 3 }, { 0, 2 },
    { 0, 1 }, { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 },
    { 2, 1 }, { 2, 1 }, { 2, 1 }, { 2, 1 }, { 1, 3 }, { 1, 2 }, { 1, 2 },
};

static uint32_t level_of(const rl_dc *m, uint32_t src)
{
    return (uint32_t)m->ipr[ipr_of[src][0]] >> (4u * ipr_of[src][1]) & 0xFu;
}

/// coverage: dreamcast/registers 0xFFD00000 0xFFD00004 0xFFD00008 0xFFD0000C
void dc_intc_reset(rl_dc *m)
{
    m->icr = 0;
    m->ipr[0] = m->ipr[1] = m->ipr[2] = 0;
    m->irq_on = 0;
    m->intc_line = false;
}

void dc_intc_update(rl_dc *m)
{
    uint32_t level = 0;
    bool on = rl_dc_intc_next(m, 0, &level) != 0;
    if (on == m->intc_line || !m->s) {
        m->intc_line = on && m->s;
        return;
    }
    m->intc_line = on;
    if (on)
        rl_sched_raise(m->s, RL_DC_LINE_INTC);
    else
        rl_sched_lower(m->s, RL_DC_LINE_INTC);
}

uint32_t dc_intc_read(rl_dc *m, uint32_t addr)
{
    if (addr == RL_DC_ICR)
        return m->icr;
    return m->ipr[(addr - RL_DC_IPRA) / 4u];
}

void dc_intc_write(rl_dc *m, uint32_t addr, uint32_t v)
{
    if (addr == RL_DC_ICR) {
        m->icr = (uint16_t)(v & ICR_MASK);
        if (v & 0x80u)
            dc_stop(m, "dreamcast-unimplemented", "ICR.IRLM set: IRL as four independent lines");
    } else {
        m->ipr[(addr - RL_DC_IPRA) / 4u] = (uint16_t)(addr == RL_DC_IPRB ? v & 0xFFF0u : v);
    }
    dc_intc_update(m);
}

void rl_dc_intc_set(rl_dc *m, rl_dc_irq src, bool on)
{
    if ((uint32_t)src >= RL_DC_IRQ_COUNT)
        return;
    uint32_t bit = 1u << src;
    uint32_t was = m->irq_on;
    m->irq_on = on ? was | bit : was & ~bit;
    if (m->irq_on != was)
        dc_intc_update(m);
}

uint32_t rl_dc_intc_next(const rl_dc *m, uint32_t imask, uint32_t *level)
{
    uint32_t best = 0, code = 0;
    uint32_t irl = rl_dc_irl(m);
    if (irl < 15u) {
        best = 15u - irl;
        code = 0x200u + 0x20u * irl;
    }
    for (uint32_t i = 0; i < RL_DC_IRQ_COUNT; i++) {
        if (!(m->irq_on >> i & 1u))
            continue;
        uint32_t l = level_of(m, i);
        if (l > best) {
            best = l;
            code = intevt[i];
        }
    }
    if (best <= (imask & 0xFu))
        return 0;
    if (level)
        *level = best;
    return code;
}

void rl_dc_intc_accept(rl_dc *m, uint32_t code) { dc_reg_poke(m, RL_DC_INTEVT, code); }
