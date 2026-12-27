/**
 * @file irq.c
 * @brief The interrupt controller of each CPU: IME, IE and IF (acknowledged
 * by writing 1), the IRQ input that rises NDS_IRQ_DELAY ticks after a
 * request meets IME and IE, and the wake condition IE & IF (the scheduler
 * line that ends a halt, order.c).
 *
 * Fresh C from GBATEK ("DS Interrupts"). The delay of the IRQ input is the
 * spike's two ticks, not measured on a console yet.
 */
#include "nds_int.h"

void nds_irq_reset(rl_nds *m)
{
    for (unsigned cpu = 0; cpu < 2; cpu++)
        m->irq[cpu] = (nds_irq){.line_at = NDS_NEVER, .wake_at = NDS_NEVER};
}

void nds_irq_update(rl_nds *m, unsigned cpu, uint64_t tick)
{
    nds_irq *q = &m->irq[cpu];
    uint32_t hit = (q->ie & q->iflag) | (q->ie2 & q->if2);
    bool woke = q->wake_at != NDS_NEVER;
    if (q->ime && hit) {
        if (q->line_at == NDS_NEVER)
            q->line_at = tick + NDS_IRQ_DELAY;
    } else {
        q->line_at = NDS_NEVER;
    }
    if (hit) {
        if (q->wake_at == NDS_NEVER)
            q->wake_at = tick + NDS_IRQ_DELAY;
    } else {
        q->wake_at = NDS_NEVER;
    }
    if (woke != (q->wake_at != NDS_NEVER))
        nds_wake_line(m, cpu);
}

void nds_irq_set(rl_nds *m, unsigned cpu, uint32_t bits, uint64_t tick)
{
    /**
     * @brief GBATEK DSi GBA Slot and DS Interrupts: IE retains its latch, but no external pin can drive IF13.
     * coverage: nds/dsi memory.gba.irq irq.ie.gba.removed
     */
    if (m->dsi.on)
        bits &= ~RL_NDS_IRQ_SLOT;
    m->irq[cpu].iflag |= bits;
    nds_irq_update(m, cpu, tick);
}

void nds_irq2_set(rl_nds *m, uint32_t bits, uint64_t tick)
{
    if (!m->dsi.on || !(m->dsi.ext7 & NDS_EXT7_IRQ))
        return;
    m->irq[RL_NDS_ARM7].if2 |= bits & NDS_IE2_BITS;
    nds_irq_update(m, RL_NDS_ARM7, tick);
}

void rl_nds_request_irq2(rl_nds *m, uint32_t sources) { nds_irq2_set(m, sources, nds_now(m, RL_NDS_ARM7)); }

uint32_t nds_irq_read(rl_nds *m, unsigned cpu, uint32_t off)
{
    nds_irq *q = &m->irq[cpu];
    switch (off) {
    case 0x218:
        return m->dsi.ext7 & NDS_EXT7_IRQ ? q->ie2 : 0;
    case 0x21C:
        return m->dsi.ext7 & NDS_EXT7_IRQ ? q->if2 : 0;
    case 0x208:
        return q->ime;
    case 0x210:
        return q->ie;
    case 0x214:
        return q->iflag;
    default:
        return 0;
    }
}

/**
 * coverage: nds/dsi irq.ie2.settable irq.ie2.ack irq.ie2.gpio18 irq.ie2.gpio330 irq.ie2.headphone irq.ie2.powerbutton
 * coverage: nds/dsi irq.ie2.soundenable irq.ie2.sdmmc irq.ie2.sddata1 irq.ie2.sdio irq.ie2.sdiodata1 irq.ie2.aes
 * coverage: nds/dsi irq.ie2.i2c irq.ie2.mic irq.ie.settable irq.ie.extended.arm7
 * coverage: nds/registers arm7:0x04000218 arm7:0x0400021C
 * coverage: nds/registers arm9:0x04000208 arm9:0x04000210 arm9:0x04000214 arm7:0x04000208
 * coverage: nds/registers arm7:0x04000210 arm7:0x04000214
 */
void nds_irq_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_irq *q = &m->irq[cpu];
    switch (off) {
    case 0x208:
        if (mask & 1)
            q->ime = v & 1;
        break;
    case 0x210:
        if (m->dsi.on && cpu == RL_NDS_ARM9)
            mask &= NDS_IE9_DSI;
        q->ie = (q->ie & ~mask) | (v & mask);
        break;
    case 0x218:
        if (!(m->dsi.ext7 & NDS_EXT7_IRQ))
            return;
        mask &= NDS_IE2_BITS;
        q->ie2 = (q->ie2 & ~mask) | (v & mask);
        break;
    case 0x21C:
        q->if2 &= ~(v & mask);
        break;
    case 0x214:
        q->iflag &= ~(v & mask);
        if (cpu == RL_NDS_ARM9)
            q->iflag |= nds_gx_irq_hold(m, now);
        break;
    default:
        return;
    }
    nds_irq_update(m, cpu, now);
}

void rl_nds_request_irq(rl_nds *m, unsigned cpu, uint32_t sources)
{
    if (cpu < 2)
        nds_irq_set(m, cpu, sources, nds_now(m, cpu));
}

bool rl_nds_irq_line(const rl_nds *m, unsigned cpu)
{
    return cpu < 2 && m->irq[cpu].line_at <= nds_now(m, cpu);
}

uint64_t rl_nds_irq_at(const rl_nds *m, unsigned cpu) { return cpu < 2 ? m->irq[cpu].line_at : NDS_NEVER; }

const uint64_t *rl_nds_irq_at_ref(const rl_nds *m, unsigned cpu) { return &m->irq[cpu & 1u].line_at; }
