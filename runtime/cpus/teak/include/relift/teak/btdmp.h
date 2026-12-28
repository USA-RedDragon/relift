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
    bool external;
    uint16_t control, setup[4];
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
