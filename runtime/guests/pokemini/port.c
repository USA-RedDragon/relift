/**
 * @file port.c
 * @brief The Pokémon Mini I/O port: IR transceiver, EEPROM bus and rumble.
 * Relift's own code from pm-dev-docs; readable bits follow PokeMini, checked
 * by check/oracle/pokemini.
 */
#include "port.h"

int pm_port_owns(uint8_t reg) { return reg >= 0x60u && reg <= 0x62u; }

int pm_port_driven(const pm_port *p, uint8_t bit) { return (p->dir & p->data & bit) != 0; }

static int receiver_on(const pm_port *p) { return !pm_port_driven(p, PM_PORT_IR_OFF); }

static uint8_t rx_pin(const pm_port *p) { return receiver_on(p) && p->ir_rx; }

static void update(pm_port *p, uint64_t now)
{
    uint8_t tx = (uint8_t)pm_port_driven(p, PM_PORT_IR_TX);
    if (tx != p->ir_tx) {
        p->ir_tx = tx;
        p->tx_edges++;
        if (p->tx)
            p->tx(p->tx_opaque, tx, now);
    }
    uint8_t motor = (uint8_t)pm_port_driven(p, PM_PORT_RUMBLE);
    if (motor != p->rumble) {
        p->rumble = motor;
        p->rumble_changes++;
        p->rumble_since = now;
    }
    pm_eeprom_pins(&p->eeprom, pm_port_driven(p, PM_PORT_SCL), (p->dir & PM_PORT_SDA) != 0,
                   (p->data & PM_PORT_SDA) != 0, now);
}

void pm_port_reset(pm_port *p, uint8_t dir, uint8_t data, uint8_t reg62, uint8_t rules)
{
    p->dir = dir;
    p->data = data;
    p->reg62 = reg62 & 0xF0u;
    p->ir_rx = 0;
    p->rumble_changes = 0;
    p->rumble_since = 0;
    p->tx_edges = 0;
    p->tx = 0;
    p->tx_opaque = 0;
    pm_eeprom_reset(&p->eeprom, rules);
    p->ir_tx = (uint8_t)pm_port_driven(p, PM_PORT_IR_TX);
    p->rumble = (uint8_t)pm_port_driven(p, PM_PORT_RUMBLE);
    pm_eeprom_pins(&p->eeprom, pm_port_driven(p, PM_PORT_SCL), (p->dir & PM_PORT_SDA) != 0,
                   (p->data & PM_PORT_SDA) != 0, 0);
}

uint8_t pm_port_read(const pm_port *p, uint8_t reg)
{
    switch (reg) {
    case 0x60u:
        return p->dir;
    case 0x61u: {
        uint8_t pins = (uint8_t)(rx_pin(p) ? PM_PORT_IR_RX : 0u);
        if (pm_eeprom_sda(&p->eeprom))
            pins |= PM_PORT_SDA;
        return (uint8_t)((p->data & p->dir) | (pins & ~p->dir));
    }
    default:
        return p->reg62;
    }
}

int pm_port_write(pm_port *p, uint8_t reg, uint8_t value, uint64_t now)
{
    uint8_t rx = rx_pin(p);
    switch (reg) {
    case 0x60u:
        p->dir = value;
        break;
    case 0x61u:
        p->data = value;
        break;
    default:
        p->reg62 = value & 0xF0u;
        return 0;
    }
    update(p, now);
    return !rx && rx_pin(p);
}

int pm_port_ir_rx(pm_port *p, int level)
{
    uint8_t was = rx_pin(p);
    p->ir_rx = level != 0;
    return !was && rx_pin(p);
}
