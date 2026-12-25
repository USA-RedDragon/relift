/**
 * @file ticalc_link.c
 * @brief The link port and link assist; see ticalc_link.h.
 *
 * Portions follow z80e (libz80e/src/ti/hardware/link.c), MIT license,
 * Copyright (c) 2014-2020 The KnightOS Group; the notice is in NOTICE.
 */
#include "ticalc_link.h"

void ticalc_link_init(ticalc_link *k, ticalc_model model)
{
    k->model = model;
    k->s = (ticalc_link_state){0};
    k->s.status = TICALC_ASSIST_TX_READY | TICALC_ASSIST_INT_TX;
}

/// coverage: ticalc/ports 0x00
uint8_t ticalc_link_read(const ticalc_link *k)
{
    const ticalc_link_state *s = &k->s;
    uint8_t v = (uint8_t)(~(s->held | s->remote) & 3) | (uint8_t)(s->held << 4);
    if (ticalc_basic(k->model)) {
        if (s->assist83_on)
            v |= 0x04;
        if (s->assist83_ready)
            v |= 0x08;
        if (s->assist83_receiving)
            v |= 0x40;
    }
    return v;
}

void ticalc_link_write(ticalc_link *k, uint8_t value)
{
    k->s.held = value & 3;
    if (ticalc_basic(k->model))
        k->s.assist83_on = (value & 4) != 0;
}

bool ticalc_link_set_remote(ticalc_link *k, uint8_t low)
{
    uint8_t before = ticalc_link_read(k) & 3;
    k->s.remote = low & 3;
    return before != (ticalc_link_read(k) & 3);
}

uint8_t ticalc_link_lines(const ticalc_link *k)
{
    return (uint8_t)(~k->s.held & 3);
}

uint8_t ticalc_link_read_assist83(ticalc_link *k)
{
    k->s.assist83_ready = false;
    return k->s.assist83_byte;
}

bool ticalc_link_deliver83(ticalc_link *k, uint8_t value)
{
    if (!k->s.assist83_on || k->s.assist83_ready)
        return false;
    k->s.assist83_ready = true;
    k->s.assist83_byte = value;
    return true;
}

bool ticalc_link_assist_irq(const ticalc_link *k)
{
    const ticalc_link_state *s = &k->s;
    if (s->enable & 0x80)
        return false;
    return (s->status & s->enable & 0x07) != 0;
}

/// coverage: ticalc/ports 0x08 0x09 0x0A 0x0B 0x0C
uint8_t ticalc_link_assist_read(ticalc_link *k, uint8_t port)
{
    ticalc_link_state *s = &k->s;
    switch (port) {
    case 0x08:
        return s->enable;
    case 0x09: {
        uint8_t v = (uint8_t)(s->status & (s->enable | ~7));
        s->status &= (uint8_t)~TICALC_ASSIST_INT_ERR;
        return v;
    }
    case 0x0A:
        if (!(s->status & TICALC_ASSIST_RX_READY))
            return 0;
        s->status &= (uint8_t)~(TICALC_ASSIST_RX_READY | TICALC_ASSIST_INT_RX);
        return s->rx_byte;
    default:
        return 0;
    }
}

/// coverage: ticalc/ports 0x0D
void ticalc_link_assist_write(ticalc_link *k, uint8_t port, uint8_t value)
{
    ticalc_link_state *s = &k->s;
    switch (port) {
    case 0x08:
        s->enable = value & 0xC7;
        break;
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x0C:
        s->rate[port == 0x09 ? 0 : port == 0x0A ? 1 : port == 0x0B ? 2 : 3] = value;
        break;
    case 0x0D:
        if (!(s->status & TICALC_ASSIST_TX_READY))
            break;
        s->status &= (uint8_t)~(TICALC_ASSIST_TX_READY | TICALC_ASSIST_INT_TX);
        s->status |= TICALC_ASSIST_SENDING;
        s->tx_byte = value;
        break;
    default:
        break;
    }
}

bool ticalc_link_deliver(ticalc_link *k, uint8_t value)
{
    ticalc_link_state *s = &k->s;
    if ((s->enable & 0x80) || (s->status & TICALC_ASSIST_RX_READY))
        return false;
    s->status |= TICALC_ASSIST_RX_READY | TICALC_ASSIST_INT_RX;
    s->rx_byte = value;
    return true;
}

bool ticalc_link_take_tx(ticalc_link *k, uint8_t *value)
{
    ticalc_link_state *s = &k->s;
    if (!(s->status & TICALC_ASSIST_SENDING))
        return false;
    s->status &= (uint8_t)~TICALC_ASSIST_SENDING;
    s->status |= TICALC_ASSIST_TX_READY | TICALC_ASSIST_INT_TX;
    *value = s->tx_byte;
    return true;
}
