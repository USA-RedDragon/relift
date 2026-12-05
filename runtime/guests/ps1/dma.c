/**
 * @file dma.c
 * @brief The DMA controller (ps1.h): seven channels with MADR, BCR and CHCR
 * at 0x1F801080 + 0x10 * n, DPCR and DICR. Channel 6 (OTC) clears an
 * ordering table in RAM; the other channels move words between RAM and the
 * device port a device layer installs (rl_ps1_set_dma_port). A transfer runs
 * whole when it starts; its cycles are not charged yet (a known gap, as for
 * memory timing).
 *
 * Facts: psx-spx "DMA Channels" and the hardware log of ps1-tests dma/otc-test
 * and dma/dpcr (MIT): OTC's CHCR keeps only bits 24, 28 and 30 with bit 1
 * read as 1, ignores the direction, step and sync mode, needs both start
 * bits (24 and 28), and does nothing while DPCR's enable bit for the
 * channel is clear.
 */
#include "ps1_int.h"

#include <string.h>

enum {
    CHCR_FROM_RAM = 1u << 0,
    CHCR_BACKWARD = 1u << 1,
    CHCR_SYNC_SHIFT = 9,
    CHCR_START = 1u << 24,
    CHCR_TRIGGER = 1u << 28,
    CHCR_MASK = 0x71770703u,
    CHCR_OTC_MASK = 0x51000000u,
    DPCR_RESET = 0x07654321u,
    DICR_FORCE = 1u << 15,
    DICR_MASTER = 1u << 23,
    DICR_FLAG = 1u << 31,
};

void ps1_dma_reset(rl_ps1 *m)
{
    memset(m->dma, 0, sizeof m->dma);
    m->dma[6].chcr = CHCR_BACKWARD;
    m->dpcr = DPCR_RESET;
    m->dicr = 0;
}

void rl_ps1_set_dma_port(rl_ps1 *m, uint32_t ch, const rl_ps1_dma_port *port)
{
    if (ch < 7)
        m->dma_port[ch] = port ? *port : (rl_ps1_dma_port){0};
}

/** @brief DICR with bit 31 computed: the force bit, or master enable with a flagged and enabled channel. */
static uint32_t dicr_read(const rl_ps1 *m)
{
    uint32_t d = m->dicr & ~(uint32_t)DICR_FLAG;
    bool on = (d & DICR_FORCE) || ((d & DICR_MASTER) && ((d >> 24) & (d >> 16) & 0x7Fu));
    return on ? d | DICR_FLAG : d;
}

/** @brief Raises the DMA interrupt when DICR bit 31 goes from 0 to 1. */
static void dicr_update(rl_ps1 *m, uint32_t before)
{
    if (!(before & DICR_FLAG) && (dicr_read(m) & DICR_FLAG))
        rl_ps1_irq_raise(m, RL_PS1_IRQ_DMA);
}

static uint32_t ram_word(rl_ps1 *m, uint32_t a)
{
    const uint8_t *p = m->ram + (a & (RL_PS1_RAM_SIZE - 4u));
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void ram_put(rl_ps1 *m, uint32_t a, uint32_t v)
{
    uint8_t *p = m->ram + (a & (RL_PS1_RAM_SIZE - 4u));
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/** @brief The end of a transfer: CHCR's start bits clear, DICR's flag for the channel when its enable is set. */
static void done(rl_ps1 *m, uint32_t ch)
{
    m->dma[ch].chcr &= ~(uint32_t)(CHCR_START | CHCR_TRIGGER);
    uint32_t before = dicr_read(m);
    if (m->dicr & (1u << (16 + ch)))
        m->dicr |= 1u << (24 + ch);
    dicr_update(m, before);
}

static void run_otc(rl_ps1 *m)
{
    ps1_dma *d = &m->dma[6];
    uint32_t n = d->bcr & 0xFFFFu;
    if (!n)
        n = 0x10000u;
    uint32_t a = d->madr & 0xFFFFFCu;
    for (uint32_t i = 0; i < n; i++, a -= 4u)
        ram_put(m, a, i + 1u == n ? 0xFFFFFFu : (a - 4u) & 0xFFFFFFu);
    d->madr = a & 0xFFFFFFu;
    done(m, 6);
}

/** @brief A block transfer (sync mode 0 or 1) through the channel's port. */
static void run_block(rl_ps1 *m, uint32_t ch)
{
    ps1_dma *d = &m->dma[ch];
    const rl_ps1_dma_port *p = &m->dma_port[ch];
    uint32_t sync = (d->chcr >> CHCR_SYNC_SHIFT) & 3u;
    uint32_t n = sync == 0 ? (d->bcr & 0xFFFFu ? d->bcr & 0xFFFFu : 0x10000u)
                           : (d->bcr & 0xFFFFu) * (d->bcr >> 16);
    int32_t step = (d->chcr & CHCR_BACKWARD) ? -4 : 4;
    uint32_t a = d->madr & 0xFFFFFCu;
    for (uint32_t i = 0; i < n; i++, a += (uint32_t)step) {
        if (d->chcr & CHCR_FROM_RAM)
            p->write(p->user, ram_word(m, a));
        else
            ram_put(m, a, p->read(p->user));
    }
    if (sync == 1) {
        d->madr = a & 0xFFFFFFu;
        d->bcr &= 0xFFFFu;
    }
    done(m, ch);
}

/** @brief A linked-list transfer (sync mode 2, the GPU's): each node's header gives the next node and the word count. */
static void run_list(rl_ps1 *m, uint32_t ch)
{
    ps1_dma *d = &m->dma[ch];
    const rl_ps1_dma_port *p = &m->dma_port[ch];
    uint32_t a = d->madr & 0xFFFFFCu;
    for (uint32_t guard = 0; guard < 0x100000u; guard++) {
        uint32_t head = ram_word(m, a);
        for (uint32_t i = 1; i <= head >> 24; i++)
            p->write(p->user, ram_word(m, a + 4u * i));
        if (head & 0x800000u)
            break;
        a = head & 0xFFFFFCu;
    }
    d->madr = 0xFFFFFFu;
    done(m, ch);
}

/** @brief Starts channel ch when its CHCR asks for it and DPCR enables it. */
static void try_start(rl_ps1 *m, uint32_t ch)
{
    ps1_dma *d = &m->dma[ch];
    if (!(d->chcr & CHCR_START) || !(m->dpcr & (8u << (4 * ch))))
        return;
    uint32_t sync = (d->chcr >> CHCR_SYNC_SHIFT) & 3u;
    if (ch == 6) {
        if (d->chcr & CHCR_TRIGGER)
            run_otc(m);
        return;
    }
    if (sync == 0 && !(d->chcr & CHCR_TRIGGER))
        return;
    const rl_ps1_dma_port *p = &m->dma_port[ch];
    if (!p->read || !p->write) {
        m->stats.dma_no_device++;
        return;
    }
    if (sync == 2)
        run_list(m, ch);
    else if (sync <= 1)
        run_block(m, ch);
}

bool ps1_dma_read(rl_ps1 *m, uint32_t paddr, uint32_t *value)
{
    uint32_t off = paddr - RL_PS1_DMA_BASE;
    if (off == 0x70) {
        *value = m->dpcr;
        return true;
    }
    if (off == 0x74) {
        *value = dicr_read(m);
        return true;
    }
    uint32_t ch = off >> 4;
    if (ch > 6)
        return false;
    ps1_dma *d = &m->dma[ch];
    switch (off & 0xCu) {
    case 0x0:
        *value = d->madr;
        break;
    case 0x4:
        *value = d->bcr;
        break;
    case 0x8:
        *value = d->chcr;
        break;
    default:
        *value = 0;
        break;
    }
    return true;
}

bool ps1_dma_write(rl_ps1 *m, uint32_t paddr, uint32_t value)
{
    uint32_t off = paddr - RL_PS1_DMA_BASE;
    if (off == 0x70) {
        m->dpcr = value;
        for (uint32_t ch = 0; ch < 7; ch++)
            try_start(m, ch);
        return true;
    }
    if (off == 0x74) {
        uint32_t before = dicr_read(m);
        uint32_t ack = value & 0x7F000000u;
        m->dicr = (value & 0x00FF803Fu) | ((m->dicr & 0x7F000000u) & ~ack);
        dicr_update(m, before);
        return true;
    }
    uint32_t ch = off >> 4;
    if (ch > 6)
        return false;
    ps1_dma *d = &m->dma[ch];
    switch (off & 0xCu) {
    case 0x0:
        d->madr = value & 0xFFFFFFu;
        break;
    case 0x4:
        d->bcr = value;
        break;
    case 0x8:
        d->chcr = ch == 6 ? (value & CHCR_OTC_MASK) | CHCR_BACKWARD : value & CHCR_MASK;
        try_start(m, ch);
        break;
    default:
        break;
    }
    return true;
}
