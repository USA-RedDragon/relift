#ifndef RELIFT_TEAK_DMA_H
#define RELIFT_TEAK_DMA_H

#include <relift/teak/icu.h>
#include <stddef.h>

typedef bool (*rl_teak_memory_fn)(void *, bool, bool, uint32_t, uint16_t *);
typedef bool (*rl_teak_bus_fn)(void *, bool, uint32_t, unsigned, uint32_t *);

typedef struct {
    uint16_t config, direction, channels;
    unsigned used, head;
    uint32_t start, values[8];
} rl_teak_ahbm;

typedef struct {
    bool channel_status;
    uint16_t active, enable, pause, queued, ended, regs[8][16];
    uint16_t last[2], addresses[8][4];
    rl_teak_ahbm ports[3];
    uint16_t aux[3];
    rl_teak_bus_fn bus;
    const char *(*preflight)(void *, bool, uint32_t, unsigned, unsigned);
    rl_teak_memory_fn memory;
    void *opaque;
} rl_teak_dma;

static inline bool rl_teak_ahbm_mmio(rl_teak_dma *dma, unsigned offset, bool write, uint16_t *word)
{
    if (offset == 0xe0) {
        if (write) return false;
        *word = (dma->ports[0].used || dma->ports[1].used || dma->ports[2].used) ? 4 : 0;
        return true;
    }
    if (dma->channel_status && (offset == 0xf4 || offset == 0xfa || offset == 0xfc || offset == 0xfe)) {
        uint16_t *reg = &dma->aux[offset == 0xf4 ? 0 : offset == 0xfe ? 2 : 1];
        if (write) *reg = offset == 0xf4 ? *word & 0xfc00 : *word;
        else *word = *reg;
        return true;
    }
    if (offset < 0xe2 || offset > 0xf2 || (offset & 1)) return false;
    rl_teak_ahbm *port = &dma->ports[(offset - 0xe2) / 6];
    unsigned field = (offset - 0xe2) % 6;
    uint16_t *target = field == 0 ? &port->config : field == 2 ? &port->direction : &port->channels;
    if (!write) *word = *target;
    else {
        uint16_t bits = field == 4 && dma->channel_status ? *word & 255 : *word;
        if (port->used && *target != bits) return false;
        unsigned config = dma->channel_status ? 0x37 : 0x36;
        if (!field && ((bits & ~config) || (bits & 6) == 6 || (bits & 48) == 48)) return false;
        if (field == 2 && (bits & ~(dma->channel_status ? 0x300u : 0x100u))) return false;
        *target = bits;
    }
    return true;
}

static inline bool rl_teak_ahbm_store(rl_teak_dma *dma, uint32_t address, unsigned width, uint32_t value)
{
    if (width == 1 && (address & 1)) value >>= 8;
    unsigned remaining = width - (address & (width - 1));
    while (remaining) {
        unsigned n = remaining & (0u - remaining);
        uint32_t part = value >> (8 * (width - remaining));
        if (!dma->bus(dma->opaque, true, address, n, &part)) return false;
        remaining -= n;
        address += n;
    }
    return true;
}

static inline rl_teak_ahbm *rl_teak_dma_port(rl_teak_dma *dma)
{
    for (unsigned i = 0; i < 3; ++i) {
        if (dma->ports[i].channels & (1u << dma->active)) {
            return &dma->ports[i];
        }
    }
    return NULL;
}

static inline unsigned rl_teak_burst(const rl_teak_ahbm *port)
{
    return (port->config & 6) ? (port->config & 6) * 2u : 1;
}

static inline const char *rl_teak_ahbm_transfer(rl_teak_dma *dma, bool write, uint32_t address,
                                                 bool wide, uint32_t *value, unsigned remaining)
{
    rl_teak_ahbm *port = rl_teak_dma_port(dma);
    if (!dma->bus || !port || !!(port->direction & 0x100) != write) return "teak.dma.external";
    unsigned width = 1u << ((port->config >> 4) & 3);
    unsigned burst = rl_teak_burst(port);
    if (!port->used && dma->preflight) {
        const char *error = dma->preflight(dma->opaque, write, address, width, burst);
        if (error) return error;
    }
    if (write) {
        if (!port->used) port->start = address;
        port->values[port->used++] = wide && (address & 1) ? *value >> 16 : *value;
        if (port->used < burst) return NULL;
        port->used = 0;
        for (unsigned i = 0; i < burst; ++i) {
            if (!rl_teak_ahbm_store(dma, port->start + i * width, width, port->values[i]))
                return "teak.dma.external";
        }
    } else {
        if (!port->used) {
            port->start = address;
            for (unsigned i = 0; i < burst; ++i) {
                uint32_t addr = (address + i * width) & ~(width - 1u);
                uint32_t part = 0;
                if (address > UINT32_MAX - i * width || !dma->bus(dma->opaque, false, addr, width, &part))
                    return i >= remaining ? "teak.dma.prefetch-fault" : "teak.dma.external";
                port->values[i] = width == 1 && (addr & 1) ? part << 8 : part;
            }
            port->used = burst;
            port->head = 0;
        }
        *value = port->values[port->head++];
        --port->used;
        if (!wide) *value = (uint16_t)(*value >> (16 * (address & 1)));
    }
    return NULL;
}

static inline const char *rl_teak_dma_run(rl_teak_dma *dma, uint16_t *data, size_t words, rl_teak_icu *icu)
{
    const uint16_t *r = dma->regs[dma->active];
    uint32_t addr[2] = {r[0] | (uint32_t)r[1] << 16, r[2] | (uint32_t)r[3] << 16};
    unsigned space[2] = {r[13] & 15u, (r[13] >> 4) & 15u};
    bool wide = (r[13] & 0x400) != 0;
    unsigned size[3] = {((unsigned)r[4] + wide) >> wide, r[5], r[6]};
    unsigned count[3] = {0};
    uint64_t transfers = 1;
    for (unsigned i = 0; i < 3; ++i) transfers *= size[i] ? size[i] : 1;
    if (transfers > 0x100000) return "teak.dma.transfer-limit";
    if ((space[0] && space[0] != 7) || (space[1] && space[1] != 7)) return "teak.dma.space";
    if (space[0] == 7 || space[1] == 7) {
        rl_teak_ahbm *port = rl_teak_dma_port(dma);
        if (port && space[1] == 7 && (port->used || transfers % rl_teak_burst(port)))
            return "teak.dma.partial-burst";
        if (port && space[0] == 7 && port->used) {
            unsigned width = 1u << ((port->config >> 4) & 3);
            if (addr[0] != port->start + port->head * width) return "teak.dma.prefetch-discontinuity";
            unsigned period = 1;
            for (unsigned axis = 0; axis < 3 && period < port->used; ++axis) {
                if (size[axis] <= 1) continue;
                if (r[7 + 2 * axis] != width) return "teak.dma.prefetch-discontinuity";
                period *= size[axis];
            }
        }
    }
    for (;;) {
        uint32_t value = 0;
        for (unsigned i = 0; i < 2; ++i) {
            if (space[i] == 7) {
                const char *error = rl_teak_ahbm_transfer(dma, i != 0, addr[i], wide, &value, (unsigned)transfers);
                if (error) return error;
            } else {
                uint32_t base = addr[i] & ~(uint32_t)wide;
                if (dma->memory) {
                    for (unsigned j = 0; j <= (unsigned)wide; ++j) {
                        uint16_t part = (uint16_t)(value >> (16 * j));
                        if (!dma->memory(dma->opaque, false, i != 0, base + j, &part)) return "teak.dma.range";
                        if (!i) value |= (uint32_t)part << (16 * j);
                    }
                    continue;
                }
                if (!data || (base | (uint32_t)wide) >= words) return "teak.dma.range";
                if (i) {
                    data[base] = (uint16_t)value;
                    if (wide) data[base + 1] = (uint16_t)(value >> 16);
                } else {
                    value = data[base];
                    if (wide) value |= (uint32_t)data[base + 1] << 16;
                }
            }
        }
        --transfers;
        unsigned axis = 0;
        while (axis < 3 && ++count[axis] >= size[axis]) count[axis++] = 0;
        if (dma->channel_status && (r[15] & ((1u << axis) - 1))) rl_teak_icu_trigger(icu, 0x8000);
        if (axis == 3) break;
        addr[0] += r[7 + 2 * axis];
        addr[1] += r[8 + 2 * axis];
    }
    if (!dma->channel_status) {
        rl_teak_icu_trigger(icu, 0x8000);
        return NULL;
    }
    uint16_t bit = (uint16_t)(1u << dma->active);
    dma->ended |= bit;
    dma->enable &= (uint16_t)~bit;
    uint16_t *snapshot = dma->addresses[dma->active];
    dma->last[0] = snapshot[0] = r[0];
    dma->last[1] = snapshot[1] = r[2];
    snapshot[2] = r[1];
    snapshot[3] = r[3];
    return NULL;
}

static inline const char *rl_teak_dma_start(rl_teak_dma *dma, uint16_t *data, size_t words, rl_teak_icu *icu)
{
    uint16_t bit = (uint16_t)(1u << dma->active);
    dma->enable |= bit;
    dma->ended &= (uint16_t)~bit;
    if (dma->pause & bit) {
        dma->queued |= bit;
        return NULL;
    }
    dma->queued &= (uint16_t)~bit;
    return rl_teak_dma_run(dma, data, words, icu);
}

static inline bool rl_teak_dma_status(const rl_teak_dma *dma, unsigned offset, uint16_t *value)
{
    if (offset >= 0x188 && offset <= 0x18c) *value = dma->ended;
    else if (offset == 0x194 || offset == 0x196) *value = dma->last[(offset - 0x194) / 2];
    else if (offset >= 0x1e0 && offset <= 0x1e6) *value = dma->addresses[dma->active][(offset - 0x1e0) / 2];
    else if ((offset >= 0x198 && offset <= 0x1b4) || (offset >= 0x1e8 && offset <= 0x1fe)) *value = 0;
    else return false;
    return true;
}

#endif
