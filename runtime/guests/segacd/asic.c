/**
 * @file asic.c
 * @brief The Sega CD stamp renderer, ported from ares md/mcd/gpu.cpp and
 * md/mcd/io-internal.cpp (ISC; the notice is in asic.h).
 */
#include "asic.h"

#include <stddef.h>

#define NIBBLE_MASK 0x7FFFFu
#define WORD_MASK 0x1FFFFu
#define FIX_MASK 0xFFFFFFu

static uint16_t word_at(const segacd_asic *asic, uint32_t index) { return asic->wram[index & WORD_MASK]; }

static uint32_t nibble_shift(uint32_t n) { return 12u - ((n & 3u) << 2); }

uint8_t segacd_asic_peek(const segacd_asic *asic, uint32_t n)
{
    n &= NIBBLE_MASK;
    return (uint8_t)((asic->wram[n >> 2] >> nibble_shift(n)) & 0x0Fu);
}

void segacd_asic_poke(segacd_asic *asic, uint32_t n, uint8_t pixel)
{
    n &= NIBBLE_MASK;
    uint32_t s = nibble_shift(n);
    uint16_t *w = &asic->wram[n >> 2];
    *w = (uint16_t)((*w & ~(0x0Fu << s)) | (uint32_t)(pixel & 0x0Fu) << s);
}

void segacd_asic_init(segacd_asic *asic, uint16_t *wram, segacd_asic_irq_fn irq, void *user)
{
    *asic = (segacd_asic){0};
    asic->wram = wram;
    asic->irq = irq;
    asic->user = user;
}

void segacd_asic_set_memory_mode(segacd_asic *asic, uint16_t value)
{
    asic->mode_1m = (value >> 2) & 1;
    asic->priority = (uint8_t)((value >> 3) & 3);
}

static void read_vector(segacd_asic *asic)
{
    asic->x = (uint32_t)word_at(asic, asic->vector_addr++) << 8;
    asic->y = (uint32_t)word_at(asic, asic->vector_addr++) << 8;
    asic->xstep = (uint32_t)(int32_t)(int16_t)word_at(asic, asic->vector_addr++);
    asic->ystep = (uint32_t)(int32_t)(int16_t)word_at(asic, asic->vector_addr++);
    asic->vector_addr &= WORD_MASK;
    asic->dot = 0;
    asic->pixel_addr = asic->image_addr;
}

static void start(segacd_asic *asic)
{
    if (asic->mode_1m) {
        return;
    }
    asic->active = true;
    asic->lines = asic->vdots;
    asic->period = SEGACD_ASIC_CLOCKS_PER_DOT * asic->hdots;
    asic->counter = 0;
    asic->image_addr = ((asic->image_base << 1) + asic->offset) & NIBBLE_MASK;
    asic->vector_addr = asic->vector_base >> 1;
    uint32_t map = asic->map_base >> 1;
    static const uint32_t keep[2][2] = {{0x1FF00u, 0x1FFC0u}, {0x10000u, 0x1C000u}};
    asic->map_addr = map & keep[asic->map_size][asic->stamp_size];
    read_vector(asic);
}

static void draw_dot(segacd_asic *asic)
{
    uint32_t stamp_shift = 4;
    uint32_t map_shift = 4u << asic->map_size;
    uint32_t index_mask = 0x7FF;
    uint32_t pixel_mask = 0x0F;
    if (asic->stamp_size) {
        stamp_shift++;
        map_shift--;
        index_mask &= ~3u;
        pixel_mask |= 0x10;
    }
    uint32_t image_width = (uint32_t)(asic->vcells + 1) << 6;
    uint32_t map_mask = asic->map_size ? 0x7FFFFFu : 0x07FFFFu;
    uint32_t x = asic->x;
    uint32_t y = asic->y;
    if (asic->repeat) {
        x &= map_mask;
        y &= map_mask;
    }
    /// coverage: segacd/modes asic.priority.0 asic.priority.1 asic.priority.2 asic.priority.3 asic.rotate.90 asic.rotate.180 asic.rotate.270 asic.hflip asic.trace
    uint8_t output = 0;
    if (!((x | y) & ~map_mask & FIX_MASK)) {
        uint32_t xt = x >> 11;
        uint32_t yt = y >> 11;
        uint32_t entry = word_at(asic, asic->map_addr + ((yt >> stamp_shift) << map_shift) + (xt >> stamp_shift));
        uint32_t index = entry & index_mask;
        if (index) {
            if (entry & 0x8000) {
                xt = ~xt;
            }
            if (entry & 0x4000) {
                xt = ~xt;
                yt = ~yt;
            }
            if (entry & 0x2000) {
                uint32_t t = xt;
                xt = ~yt;
                yt = t;
            }
            uint32_t xp = xt & pixel_mask;
            uint32_t yp = yt & pixel_mask;
            output = segacd_asic_peek(asic, index << 8 | (xp & ~7u) << stamp_shift | yp << 3 | (xp & 7));
        }
    }
    uint32_t address = asic->pixel_addr;
    uint8_t input = segacd_asic_peek(asic, address);
    switch (asic->priority) {
    case SEGACD_ASIC_PM_UNDERWRITE:
        output = input ? input : output;
        break;
    case SEGACD_ASIC_PM_OVERWRITE:
        output = output ? output : input;
        break;
    case SEGACD_ASIC_PM_RESERVED:
        output = input;
        break;
    default:
        break;
    }
    segacd_asic_poke(asic, address, output);
    address = (address + 1) & NIBBLE_MASK;
    if (!(address & 7)) {
        address = (address + image_width - 8) & NIBBLE_MASK;
    }
    asic->pixel_addr = address;
    asic->x = (x + asic->xstep) & FIX_MASK;
    asic->y = (y + asic->ystep) & FIX_MASK;
}

void segacd_asic_run(segacd_asic *asic, uint32_t clocks)
{
    if (!asic->active) {
        return;
    }
    asic->counter += clocks;
    for (;;) {
        uint32_t next = SEGACD_ASIC_CLOCKS_PER_DOT * (asic->dot + 1u);
        if (next <= asic->period) {
            if (asic->counter < next) {
                break;
            }
            draw_dot(asic);
            asic->dot++;
            continue;
        }
        if (asic->counter < asic->period) {
            break;
        }
        asic->counter -= asic->period;
        asic->image_addr = (asic->image_addr + 8) & NIBBLE_MASK;
        if (!--asic->lines) {
            asic->active = false;
            if (asic->irq) {
                asic->irq(asic, asic->user);
            }
            break;
        }
        read_vector(asic);
    }
}

uint32_t segacd_asic_next(const segacd_asic *asic)
{
    if (!asic->active) {
        return 0;
    }
    return asic->counter >= asic->period ? 0 : asic->period - asic->counter;
}

/// coverage: segacd/registers 0xff8058 0xff805a 0xff805c 0xff805e 0xff8060 0xff8062 0xff8064 0xff8066
/// coverage: segacd/modes asic.stamp.16 asic.stamp.32 asic.map.1x1 asic.map.16x16 asic.repeat asic.image.offset asic.busy asic.1m-refused
void segacd_asic_write_reg(segacd_asic *asic, uint32_t reg, uint16_t value, unsigned lanes)
{
    switch (reg & 0xFF) {
    case SEGACD_ASIC_REG_STAMP_SIZE:
        if (lanes & SEGACD_ASIC_LOWER) {
            asic->repeat = value & 1;
            asic->stamp_size = (value >> 1) & 1;
            asic->map_size = (value >> 2) & 1;
        }
        break;
    case SEGACD_ASIC_REG_MAP_BASE:
        asic->map_base = (uint32_t)((value >> 5) & 0x7FF) << 7;
        break;
    case SEGACD_ASIC_REG_VCELLS:
        asic->vcells = value & 0x1F;
        break;
    case SEGACD_ASIC_REG_IMAGE_BASE:
        asic->image_base = (uint32_t)((value >> 3) & 0x1FFF) << 5;
        break;
    case SEGACD_ASIC_REG_OFFSET:
        asic->offset = value & 0x3F;
        break;
    case SEGACD_ASIC_REG_HDOTS:
        asic->hdots = value & 0x1FF;
        break;
    case SEGACD_ASIC_REG_VDOTS:
        asic->vdots = value & 0xFF;
        break;
    case SEGACD_ASIC_REG_VECTOR_BASE:
        asic->vector_base = (uint32_t)((value >> 1) & 0x7FFF) << 3;
        start(asic);
        break;
    default:
        break;
    }
}

uint16_t segacd_asic_read_reg(const segacd_asic *asic, uint32_t reg)
{
    switch (reg & 0xFF) {
    case SEGACD_ASIC_REG_STAMP_SIZE:
        return (uint16_t)((asic->active ? 0x8000 : 0) | asic->map_size << 2 | asic->stamp_size << 1 | asic->repeat);
    case SEGACD_ASIC_REG_MAP_BASE:
        return (uint16_t)(((asic->map_base >> 9) & 0x1FF) << 7);
    case SEGACD_ASIC_REG_VCELLS:
        return asic->vcells;
    case SEGACD_ASIC_REG_IMAGE_BASE:
        return (uint16_t)(((asic->image_base >> 5) & 0x1FFF) << 3);
    case SEGACD_ASIC_REG_OFFSET:
        return asic->offset;
    case SEGACD_ASIC_REG_HDOTS:
        return asic->hdots;
    case SEGACD_ASIC_REG_VDOTS:
        return asic->vdots;
    case SEGACD_ASIC_REG_VECTOR_BASE:
        return (uint16_t)(((asic->vector_base >> 3) & 0x7FFF) << 1);
    default:
        return 0;
    }
}
