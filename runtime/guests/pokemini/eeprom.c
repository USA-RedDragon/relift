/**
 * @file eeprom.c
 * @brief The 24LC64-class I2C EEPROM on the Pokémon Mini's I/O port. Relift's
 * own code from the Microchip 24AA64/24LC64 datasheet (DS21189); PokeMini's
 * simpler chip as rules, checked by check/oracle/pokemini.
 */
#include "eeprom.h"

#include <string.h>

void pm_eeprom_reset(pm_eeprom *e, uint8_t rules)
{
    memset(e, 0, sizeof *e);
    memset(e->mem, 0xFF, sizeof e->mem);
    e->state = PM_EEPROM_STANDBY;
    e->out = 1;
    e->scl = 1;
    e->sda = 1;
    e->cpu_sda = 1;
    e->rules = rules;
}

int pm_eeprom_busy(const pm_eeprom *e, uint64_t now)
{
    return !(e->rules & PM_EEPROM_PM_NOWAIT) && now < e->busy_until;
}

int pm_eeprom_sda(const pm_eeprom *e) { return e->out; }

void pm_eeprom_load(pm_eeprom *e, const uint8_t *src, size_t len)
{
    memcpy(e->mem, src, len < PM_EEPROM_SIZE ? len : PM_EEPROM_SIZE);
}

const uint8_t *pm_eeprom_bytes(const pm_eeprom *e) { return e->mem; }

static void start(pm_eeprom *e)
{
    e->state = PM_EEPROM_CONTROL;
    e->clk = 0;
    e->shift = 0;
    e->loaded = 0;
    e->out = (e->rules & PM_EEPROM_PM_PINS) ? 0u : 1u;
}

static void stop(pm_eeprom *e, uint64_t now)
{
    if (e->state == PM_EEPROM_WRITE && e->clk == 1u && e->loaded) {
        uint16_t base = (uint16_t)(e->addr & ~(PM_EEPROM_PAGE - 1u));
        for (unsigned i = 0; i < PM_EEPROM_PAGE; i++)
            if (e->loaded & (1u << i))
                e->mem[base + i] = e->page[i];
        e->busy_until = now + PM_EEPROM_TWC;
        e->cycles++;
    }
    e->loaded = 0;
    e->state = PM_EEPROM_STANDBY;
    e->out = 1;
}

static int accepts(pm_eeprom *e, uint8_t b, uint64_t now)
{
    if (e->state != PM_EEPROM_CONTROL)
        return 1;
    if (e->rules & PM_EEPROM_PM_ANYCHIP)
        return 1;
    if ((b & 0xF0u) != 0xA0u || ((b >> 1) & 7u) != PM_EEPROM_CHIP)
        return 0;
    if (pm_eeprom_busy(e, now)) {
        e->refused++;
        return 0;
    }
    return 1;
}

static void take(pm_eeprom *e, uint8_t b)
{
    switch (e->state) {
    case PM_EEPROM_CONTROL:
        if ((b & 0xF0u) != 0xA0u)
            return;
        e->state = (b & 1u) ? PM_EEPROM_READ : PM_EEPROM_ADDR_HI;
        e->master_ack = 1;
        return;
    case PM_EEPROM_ADDR_HI:
        e->addr = (uint16_t)((b & 0x1Fu) << 8 | (e->addr & 0xFFu));
        e->state = PM_EEPROM_ADDR_LO;
        return;
    case PM_EEPROM_ADDR_LO:
        e->addr = (uint16_t)((e->addr & 0x1F00u) | b);
        e->state = PM_EEPROM_WRITE;
        e->loaded = 0;
        return;
    case PM_EEPROM_WRITE:
        if (e->rules & PM_EEPROM_PM_LINEAR) {
            e->mem[e->addr] = b;
            e->addr = (uint16_t)((e->addr + 1u) & (PM_EEPROM_SIZE - 1u));
            return;
        }
        e->page[e->addr & (PM_EEPROM_PAGE - 1u)] = b;
        e->loaded |= 1u << (e->addr & (PM_EEPROM_PAGE - 1u));
        e->addr = (uint16_t)((e->addr & ~(PM_EEPROM_PAGE - 1u)) | ((e->addr + 1u) & (PM_EEPROM_PAGE - 1u)));
        return;
    default:
        return;
    }
}

static void rise(pm_eeprom *e, int sda)
{
    if (e->state == PM_EEPROM_STANDBY || e->clk >= 9u)
        return;
    e->clk++;
    if (e->state == PM_EEPROM_READ) {
        if (e->clk == 9u) {
            e->addr = (uint16_t)((e->addr + 1u) & (PM_EEPROM_SIZE - 1u));
            e->master_ack = !sda || (e->rules & PM_EEPROM_PM_NONACK);
        }
        return;
    }
    if (e->clk <= 8u)
        e->shift = (uint8_t)(e->shift << 1 | (sda ? 1u : 0u));
    else if (e->ack)
        take(e, e->shift);
}

static void fall(pm_eeprom *e, uint64_t now)
{
    if (e->state == PM_EEPROM_STANDBY)
        return;
    if (e->state == PM_EEPROM_READ) {
        if (e->clk < 8u) {
            e->out = (e->data >> (7u - e->clk)) & 1u;
        } else if (e->clk == 8u) {
            e->out = (e->rules & PM_EEPROM_PM_PINS) ? 0u : 1u;
        } else {
            e->clk = 0;
            if (!e->master_ack) {
                e->state = PM_EEPROM_STANDBY;
                e->out = 1;
                return;
            }
            e->data = e->mem[e->addr];
            e->out = e->data >> 7;
        }
        return;
    }
    if (e->clk < 8u) {
        e->out = 1;
    } else if (e->clk == 8u) {
        e->ack = (uint8_t)accepts(e, e->shift, now);
        e->out = e->ack ? 0u : 1u;
    } else {
        e->clk = 0;
        e->shift = 0;
        e->out = 1;
        if (!e->ack)
            e->state = PM_EEPROM_STANDBY;
    }
}

void pm_eeprom_pins(pm_eeprom *e, int scl, int sda_out, int sda, uint64_t now)
{
    uint8_t pins = (e->rules & PM_EEPROM_PM_PINS) != 0;
    e->cpu_sda = sda_out ? (sda != 0) : (uint8_t)!pins;
    uint8_t line = pins ? e->cpu_sda : (uint8_t)(e->cpu_sda & e->out);
    uint8_t c = scl != 0;
    uint8_t was_scl = e->scl, was_sda = e->sda;
    e->scl = c;
    e->sda = line;
    if (c && was_sda && !line)
        start(e);
    else if (c && !was_sda && line)
        stop(e, now);
    else if (c && !was_scl)
        rise(e, line);
    else if (!c && was_scl)
        fall(e, now);
    e->sda = pins ? e->cpu_sda : (uint8_t)(e->cpu_sda & e->out);
}
