#include "ppi.h"

#include <string.h>

enum { B_SELECT = 0x80, B_8MHZ = 0x20, B_GFX_EXT = 0x08, B_V30 = 0x02, C_RESET = 0xF9, ALL_OUTPUT = 0x80 };

static void chip_out(void *user, unsigned port, uint8_t value, uint8_t old, uint64_t ns)
{
    rl_pc98_ppi *p = user;
    if (port == RL_I8255_C && p->bus.port_c)
        p->bus.port_c(p->bus.user, value, old, ns);
}

void rl_pc98_ppi_reset(rl_pc98_ppi *p, bool lineage_8mhz, uint8_t dip2, const rl_pc98_ppi_bus *bus)
{
    memset(p, 0, sizeof *p);
    p->port_b = (uint8_t)(B_SELECT | (lineage_8mhz ? B_8MHZ : 0));
    p->dip2 = dip2;
    p->modem = 0xE0;
    p->crtt = true;
    if (bus)
        p->bus = *bus;
    rl_i8255_bus cb = { p, NULL, chip_out };
    rl_i8255_reset(&p->chip, ALL_OUTPUT, 0, 0, C_RESET, &cb);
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
        *value = rl_i8255_read(&p->chip, RL_I8255_C);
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

bool rl_pc98_ppi_write(rl_pc98_ppi *p, uint16_t port, uint8_t v, uint64_t ns)
{
    if (port == 0x35) {
        rl_i8255_write(&p->chip, RL_I8255_C, v, ns);
        return true;
    }
    if (port != 0x37)
        return false;
    rl_i8255_write_control(&p->chip, v, ns);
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
    return !(p->chip.latch[RL_I8255_C] & RL_PC98_PPI_C_BUZ_STOP);
}
