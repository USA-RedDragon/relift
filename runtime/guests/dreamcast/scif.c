/**
 * @file scif.c
 * @brief The SH-4 serial port with FIFO, SCIF (dc.h): its registers, a
 * transmit path that hands each byte to the capture buffer and the sink,
 * a 16-byte receive FIFO fed by rl_dc_scif_receive, loopback, and the
 * ERI, RXI, BRI and TXI requests.
 *
 * Facts: SH7750 manual section 15. SCFSR2 flags clear only by writing 0
 * where they read 1; RDF sets when the receive count reaches the SCFCR2.RTRG
 * trigger (1, 4, 8 or 14), TDFE while the transmit count is at or below
 * the TTRG trigger (8, 4, 2 or 1). Transmission takes no time here: a
 * written byte leaves at once, so the transmit FIFO is always empty and
 * TDFE and TEND read 1 while TE is set. The receive timeout (SCFSR2.DR)
 * and the frame and parity checks are not modeled.
 */
#include "dc_int.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t rx_trigger[4] = { 1, 4, 8, 14 };

enum {
    FSR_DR = 1u << 0,
    FSR_RDF = 1u << 1,
    FSR_BRK = 1u << 4,
    FSR_TDFE = 1u << 5,
    FSR_TEND = 1u << 6,
    FSR_ER = 1u << 7,
    SCR_REIE = 1u << 3,
    SCR_RE = 1u << 4,
    SCR_TE = 1u << 5,
    SCR_RIE = 1u << 6,
    SCR_TIE = 1u << 7,
};

/// coverage: dreamcast/registers 0xFFE80000 0xFFE80004 0xFFE80008 0xFFE8000C 0xFFE80010 0xFFE80014 0xFFE80018 0xFFE8001C 0xFFE80020 0xFFE80024
uint8_t dc_scif_sizes(uint32_t addr)
{
    switch (addr) {
    case RL_DC_SCBRR2:
    case RL_DC_SCFTDR2:
    case RL_DC_SCFRDR2:
        return 1u;
    case RL_DC_SCSMR2:
    case RL_DC_SCSCR2:
    case RL_DC_SCFSR2:
    case RL_DC_SCFCR2:
    case RL_DC_SCFDR2:
    case RL_DC_SCSPTR2:
    case RL_DC_SCLSR2:
        return 2u;
    default:
        return 0;
    }
}

static void update(rl_dc *m)
{
    if (m->scscr & SCR_TE)
        m->scfsr |= FSR_TDFE | FSR_TEND;
    if (m->rx_count >= rx_trigger[m->scfcr >> 6 & 3u])
        m->scfsr |= FSR_RDF;
    bool rie = m->scscr & SCR_RIE;
    bool eie = rie || (m->scscr & SCR_REIE);
    rl_dc_intc_set(m, RL_DC_IRQ_SCIF_TXI, (m->scscr & SCR_TIE) && (m->scfsr & FSR_TDFE));
    rl_dc_intc_set(m, RL_DC_IRQ_SCIF_RXI, rie && (m->scfsr & (FSR_RDF | FSR_DR)));
    rl_dc_intc_set(m, RL_DC_IRQ_SCIF_ERI, eie && (m->scfsr & FSR_ER));
    rl_dc_intc_set(m, RL_DC_IRQ_SCIF_BRI, eie && ((m->scfsr & FSR_BRK) || (m->sclsr & 1u)));
}

void dc_scif_reset(rl_dc *m)
{
    m->scsmr = 0;
    m->scbrr = 0xFF;
    m->scscr = 0;
    m->scfsr = FSR_TDFE | FSR_TEND;
    m->scfcr = 0;
    m->scsptr = 0;
    m->sclsr = 0;
    m->rx_head = 0;
    m->rx_count = 0;
}

static bool rx_push(rl_dc *m, uint8_t byte)
{
    if (!(m->scscr & SCR_RE))
        return false;
    if (m->rx_count == sizeof m->rx) {
        m->sclsr |= 1u;
        update(m);
        return false;
    }
    m->rx[(m->rx_head + m->rx_count) % sizeof m->rx] = byte;
    m->rx_count++;
    update(m);
    return true;
}

static void transmit(rl_dc *m, uint8_t byte)
{
    if (!(m->scscr & SCR_TE))
        return;
    if (m->tx_len == m->tx_cap) {
        size_t cap = m->tx_cap ? m->tx_cap * 2u : 256u;
        uint8_t *p = realloc(m->tx_log, cap);
        if (!p) {
            dc_stop(m, "dreamcast-out-of-memory", "SCIF capture buffer of %zu bytes", cap);
            return;
        }
        m->tx_log = p;
        m->tx_cap = cap;
    }
    m->tx_log[m->tx_len++] = byte;
    if (m->scif_sink)
        m->scif_sink(m->scif_user, byte);
    if (m->scfcr & 1u)
        (void)rx_push(m, byte);
}

uint32_t dc_scif_read(rl_dc *m, uint32_t addr)
{
    switch (addr) {
    case RL_DC_SCSMR2:
        return m->scsmr;
    case RL_DC_SCBRR2:
        return m->scbrr;
    case RL_DC_SCSCR2:
        return m->scscr;
    case RL_DC_SCFTDR2:
        return 0;
    case RL_DC_SCFSR2:
        return m->scfsr;
    case RL_DC_SCFRDR2: {
        if (!m->rx_count)
            return 0;
        uint8_t b = m->rx[m->rx_head];
        m->rx_head = (m->rx_head + 1u) % sizeof m->rx;
        m->rx_count--;
        update(m);
        return b;
    }
    case RL_DC_SCFCR2:
        return m->scfcr;
    case RL_DC_SCFDR2:
        return m->rx_count;
    case RL_DC_SCSPTR2:
        return m->scsptr;
    default:
        return m->sclsr;
    }
}

void dc_scif_write(rl_dc *m, uint32_t addr, uint32_t v)
{
    switch (addr) {
    case RL_DC_SCSMR2:
        m->scsmr = (uint16_t)(v & 0x7Bu);
        break;
    case RL_DC_SCBRR2:
        m->scbrr = (uint8_t)v;
        break;
    case RL_DC_SCSCR2:
        m->scscr = (uint16_t)(v & 0xFAu);
        break;
    case RL_DC_SCFTDR2:
        transmit(m, (uint8_t)v);
        break;
    case RL_DC_SCFSR2: {
        uint16_t flags = FSR_DR | FSR_RDF | FSR_BRK | FSR_TDFE | FSR_TEND | FSR_ER | 0x0Cu;
        m->scfsr = (uint16_t)(m->scfsr & ~(flags & ~v));
        break;
    }
    case RL_DC_SCFRDR2:
    case RL_DC_SCFDR2:
        break;
    case RL_DC_SCFCR2:
        m->scfcr = (uint16_t)(v & 0xFFu);
        if (v & 2u) {
            m->rx_head = 0;
            m->rx_count = 0;
            m->scfsr &= (uint16_t)~(FSR_RDF | FSR_DR);
        }
        break;
    case RL_DC_SCSPTR2:
        m->scsptr = (uint16_t)(v & 0xF3u);
        break;
    default:
        m->sclsr = (uint16_t)(m->sclsr & (v | ~1u));
        break;
    }
    update(m);
}

void rl_dc_set_scif_sink(rl_dc *m, rl_dc_scif_sink *fn, void *user)
{
    m->scif_sink = fn;
    m->scif_user = user;
}

const uint8_t *rl_dc_scif_output(const rl_dc *m, size_t *len)
{
    *len = m->tx_len;
    return m->tx_log;
}

bool rl_dc_scif_receive(rl_dc *m, uint8_t byte) { return rx_push(m, byte); }
