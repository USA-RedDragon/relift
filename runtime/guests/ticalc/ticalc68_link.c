/**
 * @file ticalc68_link.c
 * @brief The 68000 link port; see ticalc68_link.h.
 */
#include "ticalc68_link.h"

void ticalc68_link_init(ticalc68_link *k)
{
    ticalc_link_init(&k->wires, TICALC_84P);
    k->s = (ticalc68_link_state){0};
    k->s.ctl = 0x8D;
}

bool ticalc68_link_irq(const ticalc68_link *k)
{
    const ticalc68_link_state *s = &k->s;
    if (s->ctl & 0x40)
        return false;
    return ((s->ctl & 1) && s->rx_full) || ((s->ctl & 2) && !s->tx_full) || ((s->ctl & 4) && s->activity) ||
           ((s->ctl & 8) && s->error);
}

/// coverage: ticalc/m68k-registers 0x60000C
uint8_t ticalc68_link_ctl_read(ticalc68_link *k)
{
    uint8_t v = k->s.ctl;
    k->s.activity = false;
    k->s.external = false;
    return v;
}

void ticalc68_link_ctl_write(ticalc68_link *k, uint8_t value)
{
    ticalc68_link_state *s = &k->s;
    if (value == 0x8D && s->ctl == 0xE0) {
        s->error = false;
        s->rx_full = false;
        s->tx_full = false;
        s->activity = false;
        s->external = false;
    }
    s->ctl = value;
}

/// coverage: ticalc/m68k-registers 0x60000D
uint8_t ticalc68_link_status_read(const ticalc68_link *k)
{
    const ticalc68_link_state *s = &k->s;
    uint8_t v = 0x02;
    if (s->error)
        v |= 0x80;
    if (!s->tx_full)
        v |= 0x40;
    if (s->rx_full)
        v |= 0x20;
    if (ticalc68_link_irq(k))
        v |= 0x10;
    if (s->activity)
        v |= 0x08;
    if (s->external)
        v |= 0x04;
    return v;
}

/// coverage: ticalc/m68k-registers 0x60000E
uint8_t ticalc68_link_direct_read(const ticalc68_link *k)
{
    uint8_t low = (uint8_t)(~ticalc_link_read(&k->wires) & 3);
    return (uint8_t)(low << 2 | k->wires.s.held);
}

void ticalc68_link_direct_write(ticalc68_link *k, uint8_t value)
{
    ticalc_link_write(&k->wires, value & 3);
}

/// coverage: ticalc/m68k-registers 0x60000F
uint8_t ticalc68_link_data_read(ticalc68_link *k)
{
    k->s.rx_full = false;
    return k->s.rx_byte;
}

void ticalc68_link_data_write(ticalc68_link *k, uint8_t value)
{
    if (k->s.tx_full)
        return;
    k->s.tx_byte = value;
    k->s.tx_full = true;
}

void ticalc68_link_set_remote(ticalc68_link *k, uint8_t low)
{
    if (ticalc_link_set_remote(&k->wires, low)) {
        k->s.activity = true;
        k->s.external = true;
    }
}

bool ticalc68_link_deliver(ticalc68_link *k, uint8_t value)
{
    if ((k->s.ctl & 0x40) || k->s.rx_full)
        return false;
    k->s.rx_byte = value;
    k->s.rx_full = true;
    k->s.activity = true;
    k->s.external = true;
    return true;
}

bool ticalc68_link_take_tx(ticalc68_link *k, uint8_t *value)
{
    if (!k->s.tx_full)
        return false;
    *value = k->s.tx_byte;
    k->s.tx_full = false;
    k->s.activity = true;
    return true;
}

void ticalc68_link_set_error(ticalc68_link *k)
{
    k->s.error = true;
    k->s.activity = true;
}
