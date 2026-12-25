#include "i8237.h"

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

void rl_i8237_reset(rl_i8237 *d, uint8_t page_mask, bool has_ext_pages, const rl_i8237_bus *bus)
{
    memset(d, 0, sizeof *d);
    d->mask = 0x0F;
    d->page_mask = page_mask;
    d->has_ext_pages = has_ext_pages;
    if (bus)
        d->bus = *bus;
}

void rl_i8237_attach(rl_i8237 *d, unsigned ch, const rl_i8237_dev *dev)
{
    d->dev[ch & 3] = *dev;
}

bool rl_i8237_unmasked(const rl_i8237 *d, unsigned ch)
{
    return !(d->mask & (1u << ch));
}

static uint8_t flip_read(rl_i8237 *d, uint16_t v)
{
    uint8_t r = d->flip_flop ? (uint8_t)(v >> 8) : (uint8_t)v;
    d->flip_flop = !d->flip_flop;
    return r;
}

static void flip_write(rl_i8237 *d, uint16_t *v, uint8_t b)
{
    *v = d->flip_flop ? (uint16_t)((*v & 0x00FFu) | (b << 8)) : (uint16_t)((*v & 0xFF00u) | b);
    d->flip_flop = !d->flip_flop;
}

uint8_t rl_i8237_read(rl_i8237 *d, unsigned reg)
{
    reg &= 15;
    if (reg < 8) {
        rl_i8237_ch *c = &d->ch[reg >> 1];
        return flip_read(d, (reg & 1) ? c->count : c->address);
    }
    if (reg == 8) {
        uint8_t s = d->status;
        d->status &= 0xF0;
        return s;
    }
    return 0xFF;
}

void rl_i8237_write(rl_i8237 *d, unsigned reg, uint8_t v)
{
    reg &= 15;
    if (reg < 8) {
        rl_i8237_ch *c = &d->ch[reg >> 1];
        if (reg & 1) {
            flip_write(d, &c->count, v);
            c->start_count = c->count;
        } else {
            flip_write(d, &c->address, v);
            c->start_address = c->address;
        }
        return;
    }
    switch (reg) {
    case 8:
        d->command = v;
        break;
    case 9:
        if (v & 4)
            d->request = (uint8_t)(d->request | (1u << (v & 3)));
        else
            d->request = (uint8_t)(d->request & ~(1u << (v & 3)));
        break;
    case 10:
        if (v & 4)
            d->mask = (uint8_t)(d->mask | (1u << (v & 3)));
        else
            d->mask = (uint8_t)(d->mask & ~(1u << (v & 3)));
        break;
    case 11:
        d->ch[v & 3].mode = v;
        break;
    case 12:
        d->flip_flop = false;
        break;
    case 13:
        d->flip_flop = false;
        d->command = 0;
        d->status = 0;
        d->request = 0;
        d->mask = 0x0F;
        break;
    case 14:
        d->mask = 0;
        break;
    default:
        d->mask = v & 0x0F;
        break;
    }
}

void rl_i8237_set_page(rl_i8237 *d, unsigned ch, uint8_t v)
{
    d->ch[ch & 3].page = (uint8_t)(v & d->page_mask);
}

void rl_i8237_set_ext_page(rl_i8237 *d, unsigned ch, uint8_t v)
{
    d->ch[ch & 3].ext_page = (uint8_t)(v & 0x7F);
}

void rl_i8237_set_bound(rl_i8237 *d, unsigned ch, uint8_t mode)
{
    d->ch[ch & 3].bound = mode & 3;
}

static uint32_t unit_address(const rl_i8237_ch *c)
{
    return ((uint32_t)c->ext_page << 24) | ((uint32_t)c->page << 16) | c->address;
}

static bool step(rl_i8237 *d, unsigned n)
{
    rl_i8237_ch *c = &d->ch[n];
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

unsigned rl_i8237_service(rl_i8237 *d, unsigned ch, unsigned max, bool *tc)
{
    unsigned n = ch & 3;
    unsigned moved = 0;
    *tc = false;
    if (d->command & CMD_DISABLE)
        return 0;
    const rl_i8237_dev *dev = &d->dev[n];
    while (moved < max) {
        rl_i8237_ch *c = &d->ch[n];
        unsigned kind = c->mode & MODE_KIND;
        if (kind == MODE_KIND)
            break;
        bool soft = (d->request & (1u << n)) && kind == KIND_BLOCK;
        if (!soft && !rl_i8237_unmasked(d, n))
            break;
        bool wanted = soft || !dev->drq || dev->drq(dev->user);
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
            d->request = (uint8_t)(d->request & ~(1u << n));
            if (dev->tc)
                dev->tc(dev->user);
            break;
        }
        if (kind == KIND_SINGLE)
            break;
    }
    return moved;
}

enum { STATE_BYTES = 56 };

size_t rl_i8237_state_size(void)
{
    return STATE_BYTES;
}

void rl_i8237_save(const rl_i8237 *d, uint8_t *out)
{
    uint8_t *o = out;
    for (unsigned i = 0; i < 4; i++) {
        const rl_i8237_ch *c = &d->ch[i];
        uint16_t w[4] = { c->address, c->count, c->start_address, c->start_count };
        for (unsigned k = 0; k < 4; k++) {
            *o++ = (uint8_t)w[k];
            *o++ = (uint8_t)(w[k] >> 8);
        }
        *o++ = c->page;
        *o++ = c->ext_page;
        *o++ = c->mode;
        *o++ = c->bound;
    }
    *o++ = d->flip_flop;
    *o++ = d->command;
    *o++ = d->mask;
    *o++ = d->status;
    *o++ = d->request;
    *o++ = d->page_mask;
    *o++ = d->has_ext_pages;
    *o = 0;
}

bool rl_i8237_load(rl_i8237 *d, const uint8_t *in, size_t len)
{
    if (len != STATE_BYTES)
        return false;
    const uint8_t *i = in;
    for (unsigned n = 0; n < 4; n++) {
        rl_i8237_ch *c = &d->ch[n];
        uint16_t *w[4] = { &c->address, &c->count, &c->start_address, &c->start_count };
        for (unsigned k = 0; k < 4; k++) {
            *w[k] = (uint16_t)(i[0] | (i[1] << 8));
            i += 2;
        }
        c->page = *i++;
        c->ext_page = *i++;
        c->mode = *i++;
        c->bound = *i++;
    }
    d->flip_flop = *i++ != 0;
    d->command = *i++;
    d->mask = *i++;
    d->status = *i++;
    d->request = *i++;
    d->page_mask = *i++;
    d->has_ext_pages = *i != 0;
    return true;
}
