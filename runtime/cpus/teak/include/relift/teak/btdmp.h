/** @file Buffered time division multiplexing transmit port. Register offsets
 * are words relative to 0x280 or 0x300 (Teakra BTDMP notes). The guest clocks
 * complete stereo pairs and raises the empty interrupt on the last pair.
 */
#ifndef RELIFT_TEAK_BTDMP_H
#define RELIFT_TEAK_BTDMP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t fifo[16], clock_config, enable;
    unsigned head, count;
    bool external, first_clock;
    uint16_t control, setup[7], fifo_control;
} rl_teak_btdmp;

static inline bool rl_teak_btdmp_read(const rl_teak_btdmp *p, uint16_t offset, uint16_t *value)
{
    switch (offset) {
    case 0x20: *value = p->control; break;
    case 0x24: case 0x26: case 0x28: case 0x2a:
        *value = p->setup[(offset - 0x24) / 2];
        break;
    case 0x22: *value = p->clock_config; break;
    case 0x3e: *value = p->enable; break;
    case 0x42: *value = !p->count ? 16 : p->count == 16 ? 8 : 0; break;
    case 0x4a: *value = 0; break;
    default: return false;
    }
    return true;
}

static inline bool rl_teak_btdmp_write(rl_teak_btdmp *p, uint16_t offset, uint16_t value)
{
    switch (offset) {
    case 0x20: p->control = value; break;
    case 0x24: case 0x26: case 0x28: case 0x2a:
        p->setup[(offset - 0x24) / 2] = offset == 0x26 ? value & 3 : value;
        break;
    case 0x22: p->clock_config = value; break;
    case 0x3e:
        if (!p->external && value > 1) return false;
        if (p->external && !p->enable && (value & 0x8000)) p->first_clock = true;
        p->enable = p->external ? value & 0x8000 : value;
        break;
    case 0x46:
        if (p->count == 16) return false;
        p->fifo[(p->head + p->count) % 16] = value;
        ++p->count;
        break;
    case 0x4a:
        if (!p->external || (value & 4)) p->head = p->count = 0;
        break;
    default: return false;
    }
    return true;
}

static inline void rl_teak_btdmp_external(rl_teak_btdmp *tx, rl_teak_btdmp *rx)
{
    for (unsigned i = 0; i < 2; ++i) {
        tx[i].external = rx[i].external = true;
        tx[i].setup[2] = rx[i].setup[2] = 0x1fff;
    }
}

static inline bool rl_teak_btdmp_port(rl_teak_btdmp *tx, rl_teak_btdmp *rx, uint16_t offset, bool write, uint16_t *value)
{
    if (offset & 1) return false;
    if (!tx->external)
        return write ? rl_teak_btdmp_write(tx, offset, *value) : rl_teak_btdmp_read(tx, offset, value);
    if (offset < 0x40) {
        rl_teak_btdmp *port = offset < 0x20 ? rx : tx;
        unsigned reg = offset & 31;
        if (reg >= 4 && reg <= 16) {
            static const uint16_t masks[] = {0xfe7, 3, 0x1fff, 0xfff, 0x3fff, 0xffff, 0xffff};
            unsigned i = (reg - 4) / 2;
            if (write) port->setup[i] = *value & masks[i];
            else *value = port->setup[i];
            return true;
        }
        if (!write) return rl_teak_btdmp_read(port, 0x20 + reg, value);
        return rl_teak_btdmp_write(port, 0x20 + reg, reg == 2 ? *value & 0x7fe7 : *value);
    }
    if (offset == 0x48 || offset == 0x4a) {
        rl_teak_btdmp *port = offset == 0x48 ? rx : tx;
        if (!write) *value = port->fifo_control;
        else {
            port->fifo_control = *value & 3;
            if (*value & 4) port->head = port->count = 0;
        }
        return true;
    }
    if (offset == 0x40 && !write) return rl_teak_btdmp_read(rx, 0x42, value);
    if (offset == 0x44 && !write && rx->count) {
        *value = rx->fifo[rx->head];
        rx->head = (rx->head + 1) % 16;
        --rx->count;
        return true;
    }
    if (offset == 0x42 && !write) return rl_teak_btdmp_read(tx, offset, value);
    return offset == 0x46 && write && rl_teak_btdmp_write(tx, offset, *value);
}

static inline bool rl_teak_btdmp_pop(rl_teak_btdmp *p, int16_t stereo[2])
{
    if (!p->enable || p->count < 2) return false;
    for (unsigned i = 0; i < 2; ++i) {
        int32_t sample = p->fifo[p->head];
        stereo[i] = (int16_t)(sample < 32768 ? sample : sample - 65536);
        p->head = (p->head + 1) % 16;
    }
    p->count -= 2;
    return true;
}

#endif
