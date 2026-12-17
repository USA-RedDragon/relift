/**
 * @file spu.c
 * @brief The SPU (ps1.h): its registers at 0x1F801C00 to 0x1F801FFF, its
 * 512 KiB sound RAM and the transfers into and out of it (the data FIFO
 * for manual writes, DMA channel 4 for DMA writes and reads), ATTR (SPUCNT)
 * and STATX (SPUSTAT), and IRQ9 on a transfer at the IRQ address.
 *
 * The SPU runs at 44100 Hz, one step every 768 system clock cycles
 * (33868800 / 44100). A write to ATTR shows in STATX bits 0 to 5 at the
 * next step. Transfers go through a 32-halfword FIFO: in manual-write and
 * DMA-write mode it drains into sound RAM, in DMA-read mode it fills from
 * it, one halfword per XFER_CYCLES on the voice-slot grid; the DMA request (channel 4's ready)
 * is up while the FIFO is empty for a write or full for a read, so a
 * SyncMode 1 transfer moves one block per request and the CPU runs in
 * between. Work is done lazily on access and by a scheduler event at the
 * next cycle something happens (spu_sync, post).
 *
 * The voices and the mixer are spu_voice.c; each step runs them once and
 * appends one stereo frame to the output stream (rl_ps1_spu_samples).
 * While IRQ9 is armed the SPU steps on a scheduler event every 768 cycles,
 * since any voice may read the IRQ address at any step.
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
    /* coverage: ps1/registers 0x1F801DA6 */
    REG_TSA = 0x1A6,
    /* coverage: ps1/registers 0x1F801DA8 */
    /* coverage: ps1/modes spu.mode.manual */
    REG_FIFO = 0x1A8,
    /* coverage: ps1/registers 0x1F801DAA */
    REG_ATTR = 0x1AA,
    /* coverage: ps1/registers 0x1F801DAC */
    REG_RAM_CTRL = 0x1AC,
    /* coverage: ps1/registers 0x1F801DAE */
    REG_STATX = 0x1AE,
    /* coverage: ps1/registers 0x1F801DA4 */
    REG_IRQA = 0x1A4,
    /* coverage: ps1/modes spu.cnt.mute */
    ATTR_ENABLE = 1u << 15,
    ATTR_IRQ = 1u << 6,
    STAT_IRQ = 1u << 6,
    STAT_BUSY = 1u << 10,
    FIFO_SIZE = 32,
    /**
     * @brief Cycles per halfword the transfer engine moves between its
     * FIFO and sound RAM: one halfword per voice slot, on the 32-cycle grid
     * from the step boundary (24 per step).
     *
     * inferred: psx-spx "SPU Internal State Machine from SPU RAM Timing"
     * (a logic-analyzer capture of SPU RAM) finds each of the 24 voice
     * slots doing one read unrelated to its voice, "probably used for
     * transfer from [CPU->SPU RAM] or [SPU RAM->CPU]". 1 KiB then takes
     * 16384 cycles, the value the ps1-tests spu/memory-transfer test
     * expects and inside its console-passed window (1638 to 18022);
     * psx-spx's DMA table gives 4 cycles per word, which fails that test.
     * A console run that prints the cycle count would settle it (GAPS.md).
     */
    XFER_CYCLES = 32,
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
    if ((a & ~7u) == (uint32_t)reg(s, REG_IRQA) * 8u)
        /* coverage: ps1/modes spu.irq */
        ps1_spu_irq(m);
}

void ps1_spu_touch(rl_ps1 *m, uint32_t a)
{
    touch(m, a);
}

void ps1_spu_irq(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint16_t attr = reg(s, REG_ATTR);
    if (!(attr & ATTR_ENABLE) || !(attr & ATTR_IRQ) || (s->statx & STAT_IRQ))
        return;
    s->statx |= STAT_IRQ;
    rl_ps1_irq_raise(m, RL_PS1_IRQ_SPU);
}

/* coverage: ps1/modes spu.out */
void rl_ps1_set_spu_sink(rl_ps1 *m, void (*sink)(void *user, int16_t l, int16_t r), void *user)
{
    m->spu.sink = sink;
    m->spu.sink_user = user;
}

void ps1_spu_output(ps1_spu *s, int16_t l, int16_t r)
{
    if (s->sink) {
        s->sink(s->sink_user, l, r);
        return;
    }
    if (s->out_n == RL_PS1_SPU_OUT) {
        s->out_head = (s->out_head + 1u) % RL_PS1_SPU_OUT;
        s->out_n--;
        s->out_dropped++;
    }
    uint32_t i = (s->out_head + s->out_n) % RL_PS1_SPU_OUT;
    s->out[i][0] = l;
    s->out[i][1] = r;
    s->out_n++;
}

/* coverage: ps1/modes spu.mode.stop */
static uint32_t mode_of(const ps1_spu *s) { return (s->statx >> 4) & 3u; }

/** @brief Whether the transfer engine has a halfword to move: the FIFO to RAM in a write mode, RAM to the FIFO in DMA-read mode. */
static bool moving(const ps1_spu *s)
{
    uint32_t mode = mode_of(s);
    return ((mode == 1 || mode == 2) && s->nfifo) || (mode == 3 && s->nfifo < FIFO_SIZE);
}

/** @brief Moves one halfword between the FIFO and sound RAM at the current transfer address. */
static void move_one(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint32_t a = s->addr & (RL_PS1_SPU_RAM - 2u);
    if (mode_of(s) == 3) {
        s->fifo[(s->fhead + s->nfifo) % FIFO_SIZE] = (uint16_t)(s->ram[a] | s->ram[a + 1] << 8);
        s->nfifo++;
    } else {
        uint16_t v = s->fifo[s->fhead];
        s->fhead = (s->fhead + 1u) % FIFO_SIZE;
        s->nfifo--;
        s->ram[a] = (uint8_t)v;
        s->ram[a + 1] = (uint8_t)(v >> 8);
    }
    touch(m, a);
    s->addr = (a + 2u) & (RL_PS1_SPU_RAM - 1u);
}

/** @brief The DMA request: in DMA-write mode the FIFO is empty, in DMA-read mode it is full. */
static bool dreq(const ps1_spu *s)
{
    uint32_t mode = mode_of(s);
    return (mode == 2 && s->nfifo == 0) || (mode == 3 && s->nfifo == FIFO_SIZE);
}

/**
 * @brief Runs the transfer engine up to cycle until: one halfword per
 * XFER_CYCLES while it has one to move; idle time is not saved up. Raises
 * the DMA request when it goes up. When the request is up and a DMA
 * transfer is waiting on it but did not move its block yet (it is in the
 * middle of one), the engine stops at the request's cycle, so the block
 * moves then and not at the CPU's later cycle.
 */
static void xfer_run(rl_ps1 *m, uint64_t until)
{
    ps1_spu *s = &m->spu;
    for (;;) {
        while (moving(s) && s->xfer_at + XFER_CYCLES <= until) {
            s->xfer_at += XFER_CYCLES;
            move_one(m);
        }
        bool r = dreq(s);
        if (r && !s->dreq) {
            s->dreq = true;
            ps1_dma_request(m, 4);
            s->dreq = dreq(s);
            if (moving(s) && s->xfer_at + XFER_CYCLES <= until)
                continue;
        }
        s->dreq = dreq(s);
        if (s->dreq && ps1_dma_waiting(m, 4))
            break;
        if (!moving(s) && s->xfer_at + XFER_CYCLES <= until)
            s->xfer_at = until / XFER_CYCLES * XFER_CYCLES;
        break;
    }
}

static void post(rl_ps1 *m);

/** @brief One 44100 Hz step: ATTR's low bits reach STATX. */
static void step(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint16_t attr = reg(s, REG_ATTR);
    uint32_t before = mode_of(s);
    s->statx = (uint16_t)((s->statx & ~0x3Fu) | (attr & 0x3Fu));
    if (mode_of(s) != before && (before == 3 || mode_of(s) == 3)) {
        s->nfifo = 0;
        s->fhead = 0;
    }
    ps1_spu_voices_step(m);
}

/** @brief STATX's request and busy bits from the engine's state. */
static uint16_t statx(const ps1_spu *s)
{
    uint32_t mode = mode_of(s);
    uint16_t v = (uint16_t)(s->statx & ~(0xFu << 7));
    if (s->regs[REG_ATTR >> 1] & 0x20u)
        v |= 1u << 7;
    if (mode == 2 && dreq(s))
        v |= 1u << 8;
    if (mode == 3 && dreq(s))
        v |= 1u << 9;
    if (moving(s) && mode != 3)
        v |= STAT_BUSY;
    /* coverage: ps1/modes spu.capture */
    if ((s->regs[REG_RAM_CTRL >> 1] & 0xCu) && (s->capture_pos & 0x100u))
        v |= 1u << 11;
    return v;
}

/**
 * @brief Brings the SPU up to the requested cycle: each step at its cycle,
 * the transfer engine between them. A DMA block the engine requests on the
 * way moves at the engine's cycle; its port calls come back here and must
 * not move the engine to the CPU's cycle, so a sync inside a sync does
 * nothing.
 */
void ps1_spu_catch_up(rl_ps1 *m, uint64_t now)
{
    ps1_spu *s = &m->spu;
    if (s->syncing)
        return;
    s->syncing = true;
    while ((s->steps + 1u) * STEP_CYCLES <= now) {
        s->steps++;
        xfer_run(m, s->steps * STEP_CYCLES);
        step(m);
    }
    xfer_run(m, now);
    s->syncing = false;
    post(m);
}

static void spu_sync(rl_ps1 *m)
{
    ps1_spu_catch_up(m, ps1_now(m));
}

static void fire(rl_sched *sched, rl_event *e, uint64_t when)
{
    (void)sched;
    ps1_spu_catch_up(e->opaque, when);
}

/**
 * @brief Posts a scheduler event at the next cycle something happens
 * without a CPU access: a step with ATTR bits to apply, the transfer
 * engine's halfword at the IRQ address, or the DMA request going up. So
 * IRQ9 and the request come at their cycle. Without a scheduler they come
 * at the next access.
 */
static void post(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    if (!m->s || s->syncing)
        return;
    uint64_t when = UINT64_MAX;
    uint16_t armed = reg(s, REG_ATTR);
    if ((s->statx & 0x3Fu) != (armed & 0x3Fu) || ((armed & ATTR_ENABLE) && (armed & ATTR_IRQ) && !(s->statx & STAT_IRQ)))
        when = (s->steps + 1u) * STEP_CYCLES;
    if (moving(s)) {
        uint32_t mode = mode_of(s);
        uint32_t left = mode == 3 ? FIFO_SIZE - s->nfifo : s->nfifo;
        uint64_t end = s->xfer_at + (uint64_t)left * XFER_CYCLES;
        uint16_t attr = reg(s, REG_ATTR);
        if ((attr & ATTR_ENABLE) && (attr & ATTR_IRQ) && !(s->statx & STAT_IRQ))
            for (uint32_t i = 0; i < left; i++)
                if ((((s->addr + 2u * i) & (RL_PS1_SPU_RAM - 2u)) & ~7u) == (uint32_t)reg(s, REG_IRQA) * 8u) {
                    end = s->xfer_at + (uint64_t)(i + 1u) * XFER_CYCLES;
                    break;
                }
        if (end < when)
            when = end;
    }
    if (when == UINT64_MAX) {
        if (rl_event_queued(&s->event))
            rl_sched_cancel(m->s, &s->event);
        return;
    }
    s->event.fire = fire;
    s->event.opaque = m;
    rl_sched_post(m->s, &s->event, when);
}

void ps1_spu_reset(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    if (m->s && rl_event_queued(&s->event))
        rl_sched_cancel(m->s, &s->event);
    memset(s, 0, sizeof *s);
    s->steps = ps1_now(m) / STEP_CYCLES;
    s->xfer_at = ps1_now(m) / XFER_CYCLES * XFER_CYCLES;
}

uint16_t ps1_spu_read16(rl_ps1 *m, uint32_t paddr)
{
    spu_sync(m);
    ps1_spu *s = &m->spu;
    uint32_t off = (paddr - RL_PS1_SPU_BASE) & 0x3FEu;
    switch (off) {
    case REG_STATX:
        return statx(s);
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
    /* coverage: ps1/registers 0x1F801DA2 */
    case 0x1A2:
        s->regs[off >> 1] = v;
        ps1_spu_reverb_esa(s);
        return;
    case REG_TSA:
        s->regs[off >> 1] = v;
        s->addr = ((uint32_t)v * 8u) & (RL_PS1_SPU_RAM - 1u);
        return;
    case REG_FIFO:
        if (s->nfifo < FIFO_SIZE) {
            s->fifo[(s->fhead + s->nfifo) % FIFO_SIZE] = v;
            s->nfifo++;
        }
        return;
    case REG_ATTR:
        s->regs[off >> 1] = v;
        if (!(v & ATTR_IRQ))
            s->statx &= (uint16_t)~STAT_IRQ;
        return;
    /* coverage: ps1/registers 0x1F801D88 */
    case 0x188:
    /* coverage: ps1/registers 0x1F801D8A */
    case 0x18A:
    /* coverage: ps1/registers 0x1F801D8C */
    case 0x18C:
    /* coverage: ps1/registers 0x1F801D8E */
    case 0x18E:
        s->regs[off >> 1] = v;
        ps1_spu_key(s, off, v);
        return;
    case 0x19C:
    case 0x19E:
        return;
    default:
        if (off < 0x180 && (off & 0xFu) == 0xC)
            s->voice[off >> 4].env = (int16_t)v;
        if (off < 0x180 && (off & 0xFu) == 0xE) {
            s->voice[off >> 4].loop = ((uint32_t)v * 8u) & (RL_PS1_SPU_RAM - 2u);
            s->voice[off >> 4].loop_written = true;
        }
        s->regs[off >> 1] = v;
        return;
    }
}

uint32_t rl_ps1_spu_samples(rl_ps1 *m, int16_t *out, uint32_t max)
{
    spu_sync(m);
    ps1_spu *s = &m->spu;
    uint32_t n = s->out_n < max ? s->out_n : max;
    for (uint32_t i = 0; i < n; i++) {
        out[2 * i] = s->out[s->out_head][0];
        out[2 * i + 1] = s->out[s->out_head][1];
        s->out_head = (s->out_head + 1u) % RL_PS1_SPU_OUT;
    }
    s->out_n -= n;
    return n;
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
    ps1_spu *s = &m->spu;
    spu_sync(m);
    for (uint32_t i = 0; i < 2; i++)
        if (s->nfifo < FIFO_SIZE) {
            s->fifo[(s->fhead + s->nfifo) % FIFO_SIZE] = (uint16_t)(w >> (16u * i));
            s->nfifo++;
        }
    s->dreq = dreq(s);
    post(m);
}

static uint32_t port_read(void *user)
{
    rl_ps1 *m = user;
    ps1_spu *s = &m->spu;
    spu_sync(m);
    uint32_t w = 0;
    for (uint32_t i = 0; i < 2; i++)
        if (s->nfifo) {
            w |= (uint32_t)s->fifo[s->fhead] << (16u * i);
            s->fhead = (s->fhead + 1u) % FIFO_SIZE;
            s->nfifo--;
        }
    s->dreq = dreq(s);
    post(m);
    return w;
}

static bool port_ready(void *user)
{
    rl_ps1 *m = user;
    spu_sync(m);
    return dreq(&m->spu);
}

void ps1_spu_attach(rl_ps1 *m)
{
    rl_ps1_dma_port p = {port_write, port_read, m, port_ready, NULL};
    /* coverage: ps1/modes spu.mode.dmaw spu.mode.dmar */
    rl_ps1_set_dma_port(m, 4, &p);
}

const uint8_t *rl_ps1_spu_ram(const rl_ps1 *m)
{
    return m->spu.ram;
}
