/**
 * @file ticalcce_keypad.c
 * @brief The TI-84 Plus CE keypad scanner; see ticalcce_keypad.h.
 */
#include "ticalcce_keypad.h"

#include "ticalcce_reg.h"

enum { APB_HZ = 6000000 };

void ticalcce_keypad_init(ticalcce_keypad *k)
{
    *k = (ticalcce_keypad){0};
    k->control = 0x0F000F00;
    k->size = 0x00FF0808;
}

static unsigned mode(const ticalcce_keypad *k)
{
    return k->control & 3;
}

static unsigned rows(const ticalcce_keypad *k)
{
    unsigned r = k->size & 0xFF;
    return r > 8 ? 8 : r;
}

static uint16_t column_mask(const ticalcce_keypad *k)
{
    unsigned c = (k->size >> 8) & 0xFF;
    return (uint16_t)(c >= 16 ? 0xFFFF : (1u << c) - 1u);
}

static void refresh_detect(ticalcce_keypad *k)
{
    uint8_t rowmask = (uint8_t)(k->size >> 16);
    unsigned any = 0;
    for (unsigned r = 0; r < 8; r++)
        if (rowmask & (1u << r))
            any |= k->down[r];
    for (unsigned r = 0; r < 8; r++)
        if (rowmask & (1u << r))
            k->data[r] = (uint16_t)any;
    if (any)
        k->status |= 4;
    else
        k->status &= (uint8_t)~4;
}

static void scan(ticalcce_keypad *k)
{
    bool changed = false;
    for (unsigned r = 0; r < rows(k); r++) {
        uint16_t v = (uint16_t)(k->down[r] & column_mask(k));
        if (v != k->data[r])
            changed = true;
        k->data[r] = v;
    }
    k->status |= changed ? 3 : 1;
}

static uint64_t scan_cycles(const ticalcce_keypad *k, uint32_t cpu_hz)
{
    uint64_t apb = (uint64_t)rows(k) * (((k->control >> 2) & 0x3FFFu) + 1);
    return (apb * cpu_hz + APB_HZ - 1) / APB_HZ;
}

static uint64_t gap_cycles(const ticalcce_keypad *k, uint32_t cpu_hz)
{
    return ((uint64_t)(k->control >> 16) * cpu_hz + APB_HZ - 1) / APB_HZ;
}

void ticalcce_keypad_set(ticalcce_keypad *k, uint8_t code, bool pressed)
{
    unsigned r = (code >> 4) & 7, c = code & 7;
    if (pressed)
        k->down[r] = (uint8_t)(k->down[r] | (1u << c));
    else
        k->down[r] = (uint8_t)(k->down[r] & ~(1u << c));
    if (mode(k) == 1)
        refresh_detect(k);
}

void ticalcce_keypad_advance(ticalcce_keypad *k, uint64_t cycles, uint32_t cpu_hz)
{
    unsigned m = mode(k);
    if (m < 2) {
        k->scanning = false;
        return;
    }
    while (cycles) {
        if (!k->scanning) {
            k->scanning = true;
            k->wait = scan_cycles(k, cpu_hz);
        }
        if (cycles < k->wait) {
            k->wait -= cycles;
            return;
        }
        cycles -= k->wait;
        scan(k);
        if (m == 2) {
            k->control &= ~3u;
            k->scanning = false;
            return;
        }
        uint64_t gap = gap_cycles(k, cpu_hz);
        k->scanning = false;
        if (cycles < gap) {
            k->scanning = true;
            k->wait = scan_cycles(k, cpu_hz) + (gap - cycles);
            return;
        }
        cycles -= gap;
        if (!gap && !scan_cycles(k, cpu_hz))
            return;
    }
}

/// coverage: ticalc/ce-registers 0xA000
uint8_t ticalcce_keypad_read(const ticalcce_keypad *k, unsigned offset)
{
    offset &= 0x7F;
    unsigned b = offset & 3;
    if (offset >= 0x10 && offset < 0x30)
        return ticalcce_get8(k->data[(offset - 0x10) >> 1], offset & 1);
    if (offset >= 0x30 && offset < 0x40)
        return ticalcce_get8(k->gpio[(offset - 0x30) >> 2], b);
    switch (offset & ~3u) {
    case 0x00:
        return ticalcce_get8(k->control, b);
    case 0x04:
        return ticalcce_get8(k->size, b);
    case 0x08:
        return b ? 0 : k->status;
    case 0x0C:
        return b ? 0 : k->mask;
    default:
        return 0;
    }
}

void ticalcce_keypad_write(ticalcce_keypad *k, unsigned offset, uint8_t value)
{
    offset &= 0x7F;
    unsigned b = offset & 3;
    if (offset >= 0x30 && offset < 0x40) {
        unsigned i = (offset - 0x30) >> 2;
        k->gpio[i] = ticalcce_put8(k->gpio[i], b, value) & 0xFFFFF;
        return;
    }
    switch (offset & ~3u) {
    case 0x00:
        k->control = ticalcce_put8(k->control, b, value);
        k->scanning = false;
        if (mode(k) == 1)
            refresh_detect(k);
        break;
    case 0x04:
        k->size = ticalcce_put8(k->size, b, value);
        break;
    case 0x08:
        if (!b) {
            uint8_t keep = 0;
            if (mode(k) == 1 && (k->status & 4)) {
                uint8_t rowmask = (uint8_t)(k->size >> 16);
                for (unsigned r = 0; r < 8; r++)
                    if ((rowmask & (1u << r)) && k->down[r])
                        keep = 4;
            }
            k->status = (uint8_t)((k->status & ~(value & 7)) | keep);
        }
        break;
    case 0x0C:
        if (!b)
            k->mask = value & 7;
        break;
    default:
        break;
    }
}

bool ticalcce_keypad_line(const ticalcce_keypad *k)
{
    return (k->status & k->mask) != 0;
}
