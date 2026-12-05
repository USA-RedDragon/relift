/**
 * @file spu.c
 * @brief The SPU (ps1.h): its registers at 0x1F801C00 to 0x1F801FFF, its
 * 512 KiB sound RAM and the transfers into and out of it (the data FIFO
 * for manual writes, DMA channel 4 for DMA writes and reads), ATTR (SPUCNT)
 * and STATX (SPUSTAT), and IRQ9 on a transfer at the IRQ address.
 *
 * The SPU runs at 44100 Hz, one step every 768 system clock cycles
 * (33868800 / 44100). Steps are taken lazily: every access and every DMA
 * transfer first brings the SPU up to the current cycle (spu_sync). A
 * write to ATTR shows in STATX bits 0 to 5 at the next step, and a manual
 * write moves the FIFO into RAM at the first step in manual-write mode.
 *
 * Facts: psx-spx "SPU I/O Port Summary", "SPU Bus-Width", "SPU Control and
 * Status Register", "SPU Memory Access" and "SPU Interrupt"; the hardware
 * log of ps1-tests spu/memory-transfer (MIT).
 */
#include "ps1_int.h"

#include <string.h>

enum {
    /** @brief System clock cycles per SPU step (psx-spx: 44100 Hz, "300h clock cycles"). */
    STEP_CYCLES = 768,
    REG_TSA = 0x1A6,
    REG_FIFO = 0x1A8,
    REG_ATTR = 0x1AA,
    REG_RAM_CTRL = 0x1AC,
    REG_STATX = 0x1AE,
    REG_IRQA = 0x1A4,
    ATTR_ENABLE = 1u << 15,
    ATTR_IRQ = 1u << 6,
    STAT_IRQ = 1u << 6,
    STAT_BUSY = 1u << 10,
    FIFO_SIZE = 32,
};

static uint16_t reg(const ps1_spu *s, uint32_t off) { return s->regs[off >> 1]; }

/**
 * @brief An access to sound RAM at byte address a: IRQ9 when it is at the
 * IRQ address (psx-spx: "Data Transfers ... do also trap SPU interrupts").
 *
 * inferred: psx-spx gives the IRQ address in 8-byte units without saying
 * which bytes of a transfer match it; here a halfword access matches when
 * it falls in the 8 bytes the address names.
 */
static void touch(rl_ps1 *m, uint32_t a)
{
    ps1_spu *s = &m->spu;
    uint16_t attr = reg(s, REG_ATTR);
    if (!(attr & ATTR_ENABLE) || !(attr & ATTR_IRQ) || (s->statx & STAT_IRQ))
        return;
    if ((a & ~7u) == (uint32_t)reg(s, REG_IRQA) * 8u) {
        s->statx |= STAT_IRQ;
        rl_ps1_irq_raise(m, RL_PS1_IRQ_SPU);
    }
}

static void ram_put(rl_ps1 *m, uint16_t v)
{
    ps1_spu *s = &m->spu;
    uint32_t a = s->addr & (RL_PS1_SPU_RAM - 2u);
    s->ram[a] = (uint8_t)v;
    s->ram[a + 1] = (uint8_t)(v >> 8);
    touch(m, a);
    s->addr = (a + 2u) & (RL_PS1_SPU_RAM - 1u);
}

static uint16_t ram_get(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint32_t a = s->addr & (RL_PS1_SPU_RAM - 2u);
    uint16_t v = (uint16_t)(s->ram[a] | s->ram[a + 1] << 8);
    touch(m, a);
    s->addr = (a + 2u) & (RL_PS1_SPU_RAM - 1u);
    return v;
}

/** @brief One 44100 Hz step: ATTR's low bits reach STATX, a manual write empties the FIFO. */
static void post(rl_ps1 *m);

static void step(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint16_t attr = reg(s, REG_ATTR);
    s->statx = (uint16_t)((s->statx & ~0x3Fu) | (attr & 0x3Fu));
    uint32_t mode = (s->statx >> 4) & 3u;
    s->statx = (uint16_t)((s->statx & ~(0x7u << 7)) | ((attr & 0x20u) ? 1u << 7 : 0) | (mode == 2 ? 1u << 8 : 0) | (mode == 3 ? 1u << 9 : 0));
    if (mode == 1 && s->nfifo) {
        for (uint32_t i = 0; i < s->nfifo; i++)
            ram_put(m, s->fifo[i]);
        s->nfifo = 0;
    }
    s->statx = (uint16_t)((s->statx & ~STAT_BUSY) | (s->nfifo && mode == 1 ? STAT_BUSY : 0));
}

/** @brief Takes the steps due up to the current cycle. */
static void spu_sync(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint64_t due = ps1_now(m) / STEP_CYCLES;
    while (s->steps < due) {
        s->steps++;
        step(m);
    }
    post(m);
}

static void fire(rl_sched *sched, rl_event *e, uint64_t when)
{
    (void)sched;
    (void)when;
    spu_sync(e->opaque);
}

/**
 * @brief Posts a scheduler event at the next step when a step has work to
 * do (ATTR's low bits not yet in STATX, or FIFO data in manual-write
 * mode), so its effects (IRQ9 above all) come at their cycle even when the
 * program does not touch the SPU. Without a scheduler, steps run only on
 * access.
 */
static void post(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    if (!m->s)
        return;
    bool pending = (s->statx & 0x3Fu) != (reg(s, REG_ATTR) & 0x3Fu) || (s->nfifo && ((reg(s, REG_ATTR) >> 4) & 3u) == 1);
    if (!pending || rl_event_queued(&s->event))
        return;
    s->event.fire = fire;
    s->event.opaque = m;
    rl_sched_post(m->s, &s->event, (s->steps + 1u) * STEP_CYCLES);
}

void ps1_spu_reset(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    if (m->s && rl_event_queued(&s->event))
        rl_sched_cancel(m->s, &s->event);
    memset(s, 0, sizeof *s);
    s->steps = ps1_now(m) / STEP_CYCLES;
}

uint16_t ps1_spu_read16(rl_ps1 *m, uint32_t paddr)
{
    spu_sync(m);
    ps1_spu *s = &m->spu;
    uint32_t off = (paddr - RL_PS1_SPU_BASE) & 0x3FEu;
    switch (off) {
    case REG_STATX:
        return s->statx;
    default:
        return reg(s, off);
    }
}

static void spu_write(rl_ps1 *m, uint32_t paddr, uint16_t v)
{
    spu_sync(m);
    ps1_spu *s = &m->spu;
    uint32_t off = (paddr - RL_PS1_SPU_BASE) & 0x3FEu;
    switch (off) {
    case REG_STATX:
        return;
    case REG_TSA:
        s->regs[off >> 1] = v;
        s->addr = ((uint32_t)v * 8u) & (RL_PS1_SPU_RAM - 1u);
        return;
    case REG_FIFO:
        if (s->nfifo < FIFO_SIZE)
            s->fifo[s->nfifo++] = v;
        if (((s->statx >> 4) & 3u) == 1)
            s->statx |= STAT_BUSY;
        return;
    case REG_ATTR:
        s->regs[off >> 1] = v;
        if (!(v & ATTR_IRQ))
            s->statx &= (uint16_t)~STAT_IRQ;
        return;
    default:
        s->regs[off >> 1] = v;
        return;
    }
}

/** @brief A halfword write, then the event for any work it left. */
void ps1_spu_write16(rl_ps1 *m, uint32_t paddr, uint16_t v)
{
    spu_write(m, paddr, v);
    post(m);
}

static void port_write(void *user, uint32_t w)
{
    rl_ps1 *m = user;
    spu_sync(m);
    ram_put(m, (uint16_t)w);
    ram_put(m, (uint16_t)(w >> 16));
}

static uint32_t port_read(void *user)
{
    rl_ps1 *m = user;
    spu_sync(m);
    uint32_t lo = ram_get(m);
    return lo | (uint32_t)ram_get(m) << 16;
}

void ps1_spu_attach(rl_ps1 *m)
{
    rl_ps1_dma_port p = {port_write, port_read, m};
    rl_ps1_set_dma_port(m, 4, &p);
}

const uint8_t *rl_ps1_spu_ram(const rl_ps1 *m)
{
    return m->spu.ram;
}
