#include "ppi.h"

#include <string.h>

enum { B_SELECT = 0x80, B_8MHZ = 0x20, B_GFX_EXT = 0x08, B_V30 = 0x02, C_RESET = 0xF9 };

void rl_pc98_ppi_reset(rl_pc98_ppi *p, bool lineage_8mhz, uint8_t dip2, const rl_pc98_ppi_bus *bus)
{
    memset(p, 0, sizeof *p);
    p->port_b = (uint8_t)(B_SELECT | (lineage_8mhz ? B_8MHZ : 0));
    p->port_c = C_RESET;
    p->dip2 = dip2;
    p->modem = 0xE0;
    p->crtt = true;
    if (bus)
        p->bus = *bus;
}

bool rl_pc98_ppi_read(const rl_pc98_ppi *p, uint16_t port, bool cdat, uint8_t *value)
{
    switch (port) {
    case 0x31:
        *value = p->dip2;
        return true;
    case 0x33:
        *value = (uint8_t)((p->modem & 0xE0) | (p->crtt ? 0x08 : 0) | (cdat ? 1 : 0));
        return true;
    case 0x35:
        *value = p->port_c;
        return true;
    case 0x37:
        *value = 0xFF;
        return true;
    case 0x42:
        *value = p->port_b;
        return true;
    default:
        return false;
    }
}

static void set_c(rl_pc98_ppi *p, uint8_t v, uint64_t ns)
{
    uint8_t old = p->port_c;
    p->port_c = v;
    if (p->bus.port_c)
        p->bus.port_c(p->bus.user, v, old, ns);
}

bool rl_pc98_ppi_write(rl_pc98_ppi *p, uint16_t port, uint8_t v, uint64_t ns)
{
    if (port == 0x35) {
        set_c(p, v, ns);
        return true;
    }
    if (port != 0x37)
        return false;
    if (v & 0x80) {
        set_c(p, 0, ns);
    } else {
        uint8_t bit = (uint8_t)(1u << ((v >> 1) & 7));
        set_c(p, (v & 1) ? (uint8_t)(p->port_c | bit) : (uint8_t)(p->port_c & ~bit), ns);
    }
    return true;
}

void rl_pc98_ppi_set_v30(rl_pc98_ppi *p, bool v30)
{
    p->port_b = v30 ? (uint8_t)(p->port_b | B_V30) : (uint8_t)(p->port_b & ~B_V30);
}

void rl_pc98_ppi_set_graphics_ext(rl_pc98_ppi *p, bool present)
{
    p->port_b = present ? (uint8_t)(p->port_b & ~B_GFX_EXT) : (uint8_t)(p->port_b | B_GFX_EXT);
}

bool rl_pc98_ppi_buzzer_on(const rl_pc98_ppi *p)
{
    return !(p->port_c & RL_PC98_PPI_C_BUZ_STOP);
}
