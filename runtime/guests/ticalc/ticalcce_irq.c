/**
 * @file ticalcce_irq.c
 * @brief The TI-84 Plus CE interrupt controller; see ticalcce_irq.h.
 */
#include "ticalcce_irq.h"

#include "ticalcce_reg.h"

static uint32_t signal(const ticalcce_irq *q, unsigned b)
{
    return (q->lines ^ q->bank[b].invert) & TICALCCE_IRQ_MASK;
}

static uint32_t status(const ticalcce_irq *q, unsigned b)
{
    const ticalcce_irq_bank *k = &q->bank[b];
    return ((signal(q, b) & ~k->latch_select) | (k->latched & k->latch_select)) & TICALCCE_IRQ_MASK;
}

void ticalcce_irq_init(ticalcce_irq *q)
{
    *q = (ticalcce_irq){0};
    for (unsigned b = 0; b < 2; b++) {
        q->bank[b].enable = 0x3011;
        q->bank[b].latch_select = 0x19;
    }
}

void ticalcce_irq_set_line(ticalcce_irq *q, unsigned source, bool level)
{
    uint32_t bit = 1u << source;
    uint32_t before[2] = {signal(q, 0), signal(q, 1)};
    q->lines = level ? (q->lines | bit) : (q->lines & ~bit);
    for (unsigned b = 0; b < 2; b++) {
        uint32_t rose = signal(q, b) & ~before[b] & bit;
        q->bank[b].latched |= rose;
    }
}

void ticalcce_irq_pulse(ticalcce_irq *q, unsigned source)
{
    q->bank[0].latched |= 1u << source;
    q->bank[1].latched |= 1u << source;
}

/// coverage: ticalc/ce-registers 0x5000
uint8_t ticalcce_irq_read(const ticalcce_irq *q, unsigned offset)
{
    unsigned b = (offset >> 5) & 1;
    unsigned reg = offset & 0x1F;
    unsigned byte = offset & 3;
    if (offset == 0x54 || offset == 0x55)
        return 22;
    if (offset >= 0x50 && offset < 0x54)
        return ticalcce_get8(0x00010900u, byte);
    if (offset >= 0x40)
        return 0;
    if (reg >= 0x18)
        return 0;
    const ticalcce_irq_bank *k = &q->bank[b];
    switch (reg & ~3u) {
    case 0x00:
        return ticalcce_get8(status(q, b), byte);
    case 0x04:
        return ticalcce_get8(k->enable, byte);
    case 0x0C:
        return ticalcce_get8(k->latch_select, byte);
    case 0x10:
        return ticalcce_get8(k->invert, byte);
    case 0x14:
        return ticalcce_get8(status(q, b) & k->enable, byte);
    default:
        return 0;
    }
}

void ticalcce_irq_write(ticalcce_irq *q, unsigned offset, uint8_t value)
{
    if (offset >= 0x40)
        return;
    unsigned b = (offset >> 5) & 1;
    unsigned reg = offset & 0x1F;
    unsigned byte = offset & 3;
    ticalcce_irq_bank *k = &q->bank[b];
    switch (reg & ~3u) {
    case 0x04:
        k->enable = ticalcce_put8(k->enable, byte, value) & TICALCCE_IRQ_MASK;
        break;
    case 0x08:
        k->latched &= ~((uint32_t)value << (8 * byte));
        break;
    case 0x0C:
        k->latch_select = ticalcce_put8(k->latch_select, byte, value) & TICALCCE_IRQ_MASK;
        break;
    case 0x10: {
        uint32_t before = signal(q, b);
        k->invert = ticalcce_put8(k->invert, byte, value) & TICALCCE_IRQ_MASK;
        k->latched |= signal(q, b) & ~before;
        break;
    }
    default:
        break;
    }
}

bool ticalcce_irq_line(const ticalcce_irq *q)
{
    return (status(q, 0) & q->bank[0].enable) != 0;
}
