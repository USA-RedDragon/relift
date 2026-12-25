#include "dma.h"

#include <string.h>

enum {
    CMD_DISABLE = 0x04,
    MODE_DECREMENT = 0x20,
    MODE_AUTOINIT = 0x10,
    MODE_TYPE = 0x0C,
    MODE_VERIFY = 0x00,
    MODE_WRITE = 0x04,
    MODE_READ = 0x08,
    MODE_KIND = 0xC0,
    KIND_DEMAND = 0x00,
    KIND_SINGLE = 0x40,
    KIND_BLOCK = 0x80,
    BOUND_1MB = 1,
    BOUND_16MB = 3
};

void rl_pc98_dma_reset(rl_pc98_dma *d, uint8_t page_mask, bool has_ext_pages, const rl_pc98_dma_bus *bus)
{
    memset(d, 0, sizeof *d);
    d->mask = 0x0F;
    d->page_mask = page_mask;
    d->has_ext_pages = has_ext_pages;
    if (bus)
        d->bus = *bus;
}

void rl_pc98_dma_attach(rl_pc98_dma *d, unsigned ch, const rl_pc98_dma_dev *dev)
{
    d->dev[ch & 3] = *dev;
}

bool rl_pc98_dma_unmasked(const rl_pc98_dma *d, unsigned ch)
{
    return !(d->mask & (1u << ch));
}

static uint8_t flip_read(rl_pc98_dma *d, uint16_t v)
{
    uint8_t r = d->flip_flop ? (uint8_t)(v >> 8) : (uint8_t)v;
    d->flip_flop = !d->flip_flop;
    return r;
}

static void flip_write(rl_pc98_dma *d, uint16_t *v, uint8_t b)
{
    *v = d->flip_flop ? (uint16_t)((*v & 0x00FFu) | (b << 8)) : (uint16_t)((*v & 0xFF00u) | b);
    d->flip_flop = !d->flip_flop;
}

static int page_channel(uint16_t port)
{
    switch (port) {
    case 0x27:
        return 0;
    case 0x21:
        return 1;
    case 0x23:
        return 2;
    case 0x25:
        return 3;
    default:
        return -1;
    }
}

bool rl_pc98_dma_read(rl_pc98_dma *d, uint16_t port, uint8_t *value)
{
    if (port <= 0x0F && (port & 1)) {
        rl_pc98_dma_ch *c = &d->ch[(port >> 2) & 3];
        *value = flip_read(d, (port & 2) ? c->count : c->address);
        return true;
    }
    if (port == 0x11) {
        *value = d->status;
        d->status &= 0xF0;
        return true;
    }
    if ((port > 0x11 && port <= 0x1F && (port & 1)) || page_channel(port) >= 0 || port == 0x29) {
        *value = 0xFF;
        return true;
    }
    return false;
}

bool rl_pc98_dma_write(rl_pc98_dma *d, uint16_t port, uint8_t v)
{
    if (port <= 0x0F && (port & 1)) {
        unsigned n = (port >> 2) & 3;
        rl_pc98_dma_ch *c = &d->ch[n];
        if (port & 2) {
            flip_write(d, &c->count, v);
            c->start_count = c->count;
        } else {
            flip_write(d, &c->address, v);
            c->start_address = c->address;
        }
        return true;
    }
    int pc = page_channel(port);
    if (pc >= 0) {
        d->ch[pc].page = (uint8_t)(v & d->page_mask);
        return true;
    }
    if (d->has_ext_pages && port >= 0x0E05 && port <= 0x0E0B && (port & 1)) {
        d->ch[(port - 0x0E05) >> 1].ext_page = (uint8_t)(v & 0x7F);
        return true;
    }
    switch (port) {
    case 0x11:
        d->command = v;
        return true;
    case 0x13:
        if (v & 4)
            d->request = (uint8_t)(d->request | (1u << (v & 3)));
        else
            d->request = (uint8_t)(d->request & ~(1u << (v & 3)));
        return true;
    case 0x15:
        if (v & 4)
            d->mask = (uint8_t)(d->mask | (1u << (v & 3)));
        else
            d->mask = (uint8_t)(d->mask & ~(1u << (v & 3)));
        return true;
    case 0x17:
        d->ch[v & 3].mode = v;
        return true;
    case 0x19:
        d->flip_flop = false;
        return true;
    case 0x1B:
        d->flip_flop = false;
        d->command = 0;
        d->status = 0;
        d->request = 0;
        d->mask = 0x0F;
        return true;
    case 0x1D:
        d->mask = 0;
        return true;
    case 0x1F:
        d->mask = v & 0x0F;
        return true;
    case 0x29:
        d->ch[v & 3].bound = (v >> 2) & 3;
        return true;
    default:
        return false;
    }
}

static uint32_t unit_address(const rl_pc98_dma_ch *c)
{
    return ((uint32_t)c->ext_page << 24) | ((uint32_t)c->page << 16) | c->address;
}

static bool step(rl_pc98_dma *d, unsigned n)
{
    rl_pc98_dma_ch *c = &d->ch[n];
    bool inc = !(c->mode & MODE_DECREMENT);
    if (inc && c->address == 0xFFFF) {
        if (c->bound == BOUND_1MB)
            c->page = (uint8_t)(((c->page + 1) & 0x0F) | (c->page & 0xF0));
        else if (c->bound == BOUND_16MB)
            c->page = (uint8_t)(c->page + 1);
    }
    c->address = (uint16_t)(c->address + (inc ? 1 : -1));
    if (c->count == 0) {
        d->status |= (uint8_t)(1u << n);
        if (c->mode & MODE_AUTOINIT) {
            c->address = c->start_address;
            c->count = c->start_count;
        } else {
            c->count = 0xFFFF;
            d->mask |= (uint8_t)(1u << n);
        }
        return true;
    }
    c->count--;
    return false;
}

unsigned rl_pc98_dma_service(rl_pc98_dma *d, unsigned ch, unsigned max, bool *tc)
{
    unsigned n = ch & 3;
    unsigned moved = 0;
    *tc = false;
    if (d->command & CMD_DISABLE)
        return 0;
    const rl_pc98_dma_dev *dev = &d->dev[n];
    while (moved < max && rl_pc98_dma_unmasked(d, n)) {
        rl_pc98_dma_ch *c = &d->ch[n];
        unsigned kind = c->mode & MODE_KIND;
        if (kind == MODE_KIND)
            break;
        bool wanted = (d->request & (1u << n)) || !dev->drq || dev->drq(dev->user);
        if (!wanted)
            break;
        uint32_t addr = unit_address(c);
        unsigned type = c->mode & MODE_TYPE;
        if (type == MODE_WRITE) {
            uint8_t b = dev->read ? dev->read(dev->user) : 0xFF;
            if (d->bus.mem_write)
                d->bus.mem_write(d->bus.user, addr, b);
        } else if (type == MODE_READ) {
            uint8_t b = d->bus.mem_read ? d->bus.mem_read(d->bus.user, addr) : 0xFF;
            if (dev->write)
                dev->write(dev->user, b);
        }
        moved++;
        if (step(d, n)) {
            *tc = true;
            if (dev->tc)
                dev->tc(dev->user);
            break;
        }
        if (kind == KIND_SINGLE)
            break;
    }
    return moved;
}
