/**
 * @file irq.c
 * @brief The Pokémon Mini interrupt controller. See irq.h.
 */
#include "irq.h"

#include <string.h>

/** @brief Where a source lives: its flag register (0 to 3) and bit, and its group's priority register and shift. */
typedef struct source {
    uint8_t reg, bit, pri, shift;
} source;

#define NONE 0xFFu

static const source sources[PM_IRQ_LAST + 1u] = {
    [0x03] = {0, 7, 0, 6}, [0x04] = {0, 6, 0, 6}, [0x05] = {0, 5, 0, 4}, [0x06] = {0, 4, 0, 4},
    [0x07] = {0, 3, 0, 2}, [0x08] = {0, 2, 0, 2}, [0x09] = {0, 1, 0, 0}, [0x0A] = {0, 0, 0, 0},
    [0x0B] = {1, 5, 1, 6}, [0x0C] = {1, 4, 1, 6}, [0x0D] = {1, 3, 1, 6}, [0x0E] = {1, 2, 1, 6},
    [0x0F] = {3, 7, 2, 0}, [0x10] = {3, 6, 2, 0}, [0x11] = {3, 5, NONE, 0}, [0x12] = {3, 4, NONE, 0},
    [0x13] = {1, 1, 1, 4}, [0x14] = {1, 0, 1, 4}, [0x15] = {2, 7, 1, 2}, [0x16] = {2, 6, 1, 2},
    [0x17] = {2, 5, 1, 2}, [0x18] = {2, 4, 1, 2}, [0x19] = {2, 3, 1, 2}, [0x1A] = {2, 2, 1, 2},
    [0x1B] = {2, 1, 1, 2}, [0x1C] = {2, 0, 1, 2}, [0x1D] = {3, 2, 1, 0}, [0x1E] = {3, 1, 1, 0},
    [0x1F] = {3, 0, 1, 0},
};

static const uint8_t mask[4] = {0xFFu, 0x3Fu, 0xFFu, 0xF7u};

void pm_irq_reset(pm_irq *c)
{
    memset(c, 0, sizeof *c);
    c->pri[1] = 0x30u;
    c->pri[2] = 0x02u;
    c->ena[1] = 0x02u;
}

int pm_irq_owns(uint8_t reg) { return reg >= 0x20u && reg <= 0x2Au; }

uint8_t pm_irq_read(const pm_irq *c, uint8_t reg)
{
    if (reg <= 0x22u)
        return reg == 0x22u ? (uint8_t)(c->pri[2] & 0x03u) : c->pri[reg - 0x20u];
    if (reg <= 0x26u)
        return (uint8_t)(c->ena[reg - 0x23u] & mask[reg - 0x23u]);
    return (uint8_t)(c->act[reg - 0x27u] & mask[reg - 0x27u]);
}

void pm_irq_write(pm_irq *c, uint8_t reg, uint8_t value)
{
    if (reg <= 0x22u)
        c->pri[reg - 0x20u] = reg == 0x22u ? (uint8_t)(value & 0x03u) : value;
    else if (reg <= 0x26u)
        c->ena[reg - 0x23u] = value & mask[reg - 0x23u];
    else if (reg <= 0x2Au)
        c->act[reg - 0x27u] &= (uint8_t)~value;
}

void pm_irq_raise(pm_irq *c, uint8_t irq)
{
    if (irq < PM_IRQ_FIRST || irq > PM_IRQ_LAST)
        return;
    const source *s = &sources[irq];
    c->act[s->reg] |= (uint8_t)(1u << s->bit);
}

int pm_irq_active(const pm_irq *c, uint8_t irq)
{
    if (irq < PM_IRQ_FIRST || irq > PM_IRQ_LAST)
        return 0;
    const source *s = &sources[irq];
    return (c->act[s->reg] >> s->bit) & 1;
}

uint8_t pm_irq_pending(const pm_irq *c, uint8_t *irq)
{
    uint8_t best = 0, which = 0;
    for (uint8_t n = PM_IRQ_FIRST; n <= PM_IRQ_LAST; n++) {
        const source *s = &sources[n];
        if (s->pri == NONE || !((c->ena[s->reg] & c->act[s->reg]) >> s->bit & 1u))
            continue;
        uint8_t level = (uint8_t)((c->pri[s->pri] >> s->shift) & 3u);
        if (level > best) {
            best = level;
            which = n;
        }
    }
    if (irq)
        *irq = which;
    return best;
}
