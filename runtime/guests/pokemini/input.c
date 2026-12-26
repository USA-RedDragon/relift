/**
 * @file input.c
 * @brief The Pokémon Mini keys, shock sensor and battery sensor. Relift's own
 * code from pm-dev-docs; readable bits follow PokeMini, checked by
 * check/oracle/pokemini.
 */
#include "input.h"

uint8_t pm_input_key_irq(uint8_t bit)
{
    uint8_t irq = 0x1Cu;
    while (bit > 1u) {
        bit >>= 1;
        irq--;
    }
    return irq;
}

void pm_input_reset(pm_input *in, uint8_t batt)
{
    in->held = 0;
    in->shock = 0;
    in->batt = batt & 0x3Fu;
    in->presses = 0;
    in->shocks = 0;
}

int pm_input_owns(uint8_t reg) { return reg == 0x10u || reg == 0x52u; }

uint8_t pm_input_read(const pm_input *in, uint8_t reg)
{
    return reg == 0x52u ? (uint8_t)~in->held : in->batt;
}

void pm_input_write(pm_input *in, uint8_t reg, uint8_t value)
{
    if (reg == 0x10u)
        in->batt = (uint8_t)((in->batt & PM_BATT_LOW) | (value & 0x1Fu));
}

uint8_t pm_input_keys(pm_input *in, uint8_t held)
{
    uint8_t pressed = (uint8_t)(held & ~in->held);
    in->held = held;
    for (uint8_t b = pressed; b; b &= (uint8_t)(b - 1u))
        in->presses++;
    return pressed;
}

int pm_input_shock(pm_input *in, int level)
{
    uint8_t was = in->shock;
    in->shock = level != 0;
    if (was || !in->shock)
        return 0;
    in->shocks++;
    return 1;
}

void pm_input_battery(pm_input *in, int low)
{
    in->batt = (uint8_t)(low ? in->batt | PM_BATT_LOW : in->batt & 0x1Fu);
}
