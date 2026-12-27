/**
 * @file si.c
 * @brief SI: the registers, the 64-byte DMA between RDRAM and PIF RAM with
 * the time the joybus block takes, the status bits, the interrupt at the
 * end, and a CPU word access to the PIF's address space (busy for a while
 * after a write).
 *
 * A PIF to RDRAM DMA runs the joybus commands at its end, so the
 * controller state the game reads is the state at that moment; an RDRAM
 * to PIF DMA copies RDRAM at its end. The 4-byte register commands use
 * the current PIF bus word address and the shared data latch, not RDRAM.
 * See https://n64brew.dev/wiki/Serial_Interface#Registers.
 *
 * The register rules, the DMA durations and the bus write window are
 * ported from ares (n64/si/io.cpp and dma.cpp), which carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "n64_int.h"

enum {
    DMA_READ_STATE = 1,
    DMA_WRITE_STATE = 4,
    BUS_WRITE_STATE = 9,
    DMA_READ_PCH = 4,
    DMA_WRITE_PCH = 1,
    BUS_WRITE_PCH = 0xB,
    DMA_WRITE_CYCLES = 4065,
    BUS_WRITE_CYCLES = 2150,
};

/** @brief RCP cycles of ares' clock (three per RCP cycle at 187.5 MHz) to CPU ticks (93.75 MHz). */
static uint64_t ticks(uint32_t cycles) { return (uint64_t)cycles * 3u / 2u; }

static void finished(rl_n64 *m)
{
    m->si.dma_busy = false;
    m->si.pch_state = 0;
    m->si.dma_state = 0;
    m->si.interrupt = true;
    /* coverage: n64/modes si.interrupt */
    rl_n64_mi_raise(m, RL_N64_IRQ_SI);
}

/* coverage: n64/modes si.dma.pif-to-ram */
static void dma_read_done(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    rl_n64_pif_dma_read(m, m->si.rd_addr, m->si.dram);
    finished(m);
}

/* coverage: n64/modes si.dma.ram-to-pif */
static void dma_write_done(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    rl_n64_pif_dma_write(m, m->si.wr_addr, m->si.dram);
    finished(m);
}

static void bus_write_done(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    m->si.io_busy = false;
    finished(m);
}

static void short_done(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    m->si.short_busy = false;
    if (m->si.short_read) {
        m->si.latch = rl_n64_pif_read(m, m->si.short_addr);
        m->si.dma_busy = false;
        m->si.pch_state = 0;
        m->si.dma_state = 0;
    } else {
        rl_n64_pif_write(m, m->si.short_addr, m->si.short_data);
        finished(m);
    }
}

static void short_start(rl_n64 *m, bool read, uint32_t data)
{
    if (m->si.dma_busy)
        return;
    m->si.short_busy = true;
    m->si.short_read = read;
    m->si.short_addr = m->si.word_addr;
    m->si.short_data = data;
    m->si.latch = data;
    m->si.dma_busy = true;
    m->si.dma_state = read ? DMA_READ_STATE : BUS_WRITE_STATE;
    m->si.pch_state = read ? DMA_READ_PCH : BUS_WRITE_PCH;
    rl_sched_post(m->s, &m->si.short_done, rl_n64_now(m) + ticks(BUS_WRITE_CYCLES));
}

void rl_n64_si_attach(rl_n64 *m)
{
    m->si.dma_read.fire = dma_read_done;
    m->si.dma_read.opaque = m;
    m->si.dma_write.fire = dma_write_done;
    m->si.dma_write.opaque = m;
    m->si.bus_write.fire = bus_write_done;
    m->si.bus_write.opaque = m;
    m->si.short_done.fire = short_done;
    m->si.short_done.opaque = m;
}

void rl_n64_si_detach(rl_n64 *m)
{
    if (!m->s)
        return;
    rl_sched_cancel(m->s, &m->si.dma_read);
    rl_sched_cancel(m->s, &m->si.dma_write);
    rl_sched_cancel(m->s, &m->si.bus_write);
    rl_sched_cancel(m->s, &m->si.short_done);
}

uint32_t rl_n64_si_read(rl_n64 *m, uint32_t a)
{
    switch ((a & 0x1Fu) >> 2) {
    case 0:
        return m->si.dram;
    case 1:
        return m->si.rd_addr;
    case 2:
    case 5:
        return m->si.latch;
    case 4:
        return m->si.wr_addr;
    case 6:
        return (uint32_t)m->si.dma_busy | (uint32_t)m->si.io_busy << 1 | (uint32_t)m->si.pch_state << 4 |
               (uint32_t)m->si.dma_state << 8 | (uint32_t)m->si.interrupt << 12;
    default:
        return 0;
    }
}

void rl_n64_si_write(rl_n64 *m, uint32_t a, uint32_t v)
{
    switch ((a & 0x1Fu) >> 2) {
    case 0:
        /* coverage: n64/registers 0x04800000 */
        m->si.dram = v & 0xFFFFF8u;
        break;
    case 1:
        if (m->si.short_busy)
            break;
        /* coverage: n64/registers 0x04800004 */
        m->si.rd_addr = v & ~1u;
        m->si.dma_busy = true;
        m->si.dma_state = DMA_READ_STATE;
        m->si.pch_state = DMA_READ_PCH;
        rl_sched_post(m->s, &m->si.dma_read, rl_n64_now(m) + ticks(rl_n64_pif_estimate(m)));
        break;
    case 2:
        short_start(m, false, v);
        break;
    case 4:
        if (m->si.short_busy)
            break;
        /* coverage: n64/registers 0x04800010 */
        m->si.wr_addr = v & ~1u;
        m->si.dma_busy = true;
        m->si.dma_state = DMA_WRITE_STATE;
        m->si.pch_state = DMA_WRITE_PCH;
        rl_sched_post(m->s, &m->si.dma_write, rl_n64_now(m) + ticks(DMA_WRITE_CYCLES));
        break;
    case 5:
        short_start(m, true, v);
        break;
    case 6:
        /* coverage: n64/registers 0x04800018 */
        m->si.interrupt = false;
        rl_n64_mi_lower(m, RL_N64_IRQ_SI);
        break;
    default:
        break;
    }
}

/* coverage: n64/modes si.bus-access */
uint32_t rl_n64_si_bus_read(rl_n64 *m, uint32_t a)
{
    if (m->si.io_busy) {
        rl_sched_cancel(m->s, &m->si.bus_write);
        m->si.io_busy = false;
        return m->si.latch;
    }
    m->si.word_addr = a & 0x7FCu;
    m->si.latch = rl_n64_pif_read(m, m->si.word_addr);
    return m->si.latch;
}

void rl_n64_si_bus_write(rl_n64 *m, uint32_t a, uint32_t v)
{
    if (m->si.io_busy || m->si.short_busy)
        return;
    m->si.word_addr = a & 0x7FCu;
    m->si.io_busy = true;
    m->si.dma_busy = true;
    m->si.pch_state = BUS_WRITE_PCH;
    m->si.dma_state = BUS_WRITE_STATE;
    m->si.latch = v;
    rl_sched_post(m->s, &m->si.bus_write, rl_n64_now(m) + ticks(BUS_WRITE_CYCLES));
    rl_n64_pif_write(m, a, v);
}
