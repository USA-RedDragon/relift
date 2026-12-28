/**
 * @file vdp.c
 * @brief The 315-5313 VDP, slot by slot.
 *
 * Ported from ares (md/vdp/vdp.cpp, main.cpp, io.cpp, irq.cpp, dma.cpp,
 * fifo.cpp, prefetch.cpp, memory.cpp, layers.cpp, layer.cpp, window.cpp,
 * sprite.cpp, dac.cpp and color.cpp), with the cooperative thread replaced
 * by a slot table walked in catch-up form and the picture kept at its own
 * resolution. Two changes from ares: the sprite overflow status bit, which
 * ares never sets, is set when a line has an object in range past its
 * object limit, and register 0 bit 5 blanks the leftmost 8 pixels to the
 * backdrop colour, which ares keeps but does not draw. It carries this
 * notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "vdp.h"

#include <string.h>

enum {
    T_VRAM_WRITE = 1,
    T_CRAM_WRITE = 3,
    T_VSRAM_WRITE = 5,
    T_VRAM_READ = 0,
    T_VSRAM_READ = 4,
    T_CRAM_READ = 8,
    T_VRAM8_READ = 12,
};

enum {
    OP_NONE,
    OP_SLOT,
    OP_A_MAP,
    OP_A_PAT,
    OP_B_MAP,
    OP_B_PAT,
    OP_S_MAP,
    OP_S_PAT,
    OP_S_PAT_SCAN,
    OP_A_PAT_SCAN,
    OP_B_PAT_SCAN,
    OP_HSCROLL,
    OP_REFRESH,
};

static bool mode4(const md_vdp *v) { return v->io.mode4 && !v->io.mode5; }
static bool h40(const md_vdp *v) { return v->latch.width; }

/** @brief Kabuto, Address mapping: SMS A9 drives the second column bit; A1-A8 drive the row. */
static unsigned sms_word(unsigned a)
{
    return ((a & 0xFC00u) >> 1) | (a & 0x1FEu) | ((a >> 9) & 1u);
}

static uint8_t sms_byte(const md_vdp *v, unsigned a)
{
    return (uint8_t)(v->vram[sms_word(a)] >> ((a & 1u) * 8u));
}

static unsigned active_height(const md_vdp *v)
{
    return mode4(v) ? sms_vdp_vlines(&v->sms) : v->io.overscan ? 240u : 224u;
}
static bool display_enable(const md_vdp *v) { return v->latch.display && !v->st.vblank; }
static bool interlace2(const md_vdp *v) { return v->io.interlace == 3; }
static unsigned line_limit(const md_vdp *v) { return v->latch.width ? 20u : 16u; }
static unsigned frame_limit(const md_vdp *v) { return v->latch.width ? 80u : 64u; }

static uint32_t hflip32(uint32_t d)
{
    d = (d >> 16 & 0x0000FFFFu) | (d << 16 & 0xFFFF0000u);
    d = (d >> 8 & 0x00FF00FFu) | (d << 8 & 0xFF00FF00u);
    d = (d >> 4 & 0x0F0F0F0Fu) | (d << 4 & 0xF0F0F0F0u);
    return d;
}

static void push128(uint32_t r[4], uint32_t w)
{
    r[3] = r[2];
    r[2] = r[1];
    r[1] = r[0];
    r[0] = w;
}

static unsigned nibble128(const uint32_t r[4], unsigned shift)
{
    shift &= 127u;
    return (r[shift >> 5] >> (shift & 31u)) & 15u;
}

static bool px_solid(md_vdp_pixel p) { return p.color & 15u; }
static bool px_above(md_vdp_pixel p) { return p.priority == 1 && px_solid(p); }

static void sprite_cache_write(md_vdp *v, uint16_t address, uint16_t data)
{
    uint16_t base = v->spr.nametable;
    if (h40(v))
        base &= (uint16_t)~0x1FFu;
    address = (uint16_t)(address - base);
    if (address >= frame_limit(v) * 8u / 2u)
        return;
    md_vdp_object *o = &v->spr.cache[address >> 2];
    switch (address & 3u) {
    case 0:
        o->y = data & 0x3FFu;
        break;
    case 1:
        o->link = data & 0x7Fu;
        o->height = (data >> 8) & 3u;
        o->width = (data >> 10) & 3u;
        break;
    default:
        break;
    }
}

static uint16_t vram_index(const md_vdp *v, uint16_t address)
{
    if (!v->vram_mode)
        return address & 0x7FFFu;
    return (uint16_t)(((address >> 1) & 0x7E00u) | (address & 0x01FEu) | ((address >> 9) & 1u)) & 0x7FFFu;
}

static uint16_t vram_read(const md_vdp *v, uint16_t address)
{
    if (mode4(v))
        return v->vram[sms_word((address * 2u) & 0x3FFFu)];
    if (!v->vram_mode)
        return v->vram[address & 0x7FFFu];
    uint16_t w = v->vram[vram_index(v, address)];
    uint8_t d = (address & 1u) ? (uint8_t)(w >> 8) : (uint8_t)w;
    return (uint16_t)(d << 8 | d);
}

static void vram_write(md_vdp *v, uint16_t address, uint16_t data)
{
    if (mode4(v)) {
        unsigned a = (address * 2u) & 0x3FFFu;
        v->vram[sms_word(a)] = data;
        v->sms.vram[a] = (uint8_t)data;
        v->sms.vram[a + 1] = (uint8_t)(data >> 8);
        return;
    }
    if (!v->vram_mode) {
        v->vram[address & 0x7FFFu] = data;
    } else {
        uint16_t i = vram_index(v, address);
        if (address & 1u)
            v->vram[i] = (uint16_t)((v->vram[i] & 0x00FFu) | (data & 0xFFu) << 8);
        else
            v->vram[i] = (uint16_t)((v->vram[i] & 0xFF00u) | (data & 0xFFu));
    }
    v->sms_dirty = true;
    sprite_cache_write(v, address, data);
}

static uint8_t vram_read_byte(const md_vdp *v, uint32_t address)
{
    uint16_t w = vram_read(v, (uint16_t)((address & 0x1FFFFu) >> 1));
    return (address & 1u) ? (uint8_t)w : (uint8_t)(w >> 8);
}

static void vram_write_byte(md_vdp *v, uint32_t address, uint8_t data)
{
    uint16_t a = (uint16_t)((address & 0x1FFFFu) >> 1);
    uint16_t w = vram_read(v, a);
    if (address & 1u)
        w = (uint16_t)((w & 0xFF00u) | data);
    else
        w = (uint16_t)((w & 0x00FFu) | data << 8);
    vram_write(v, a, w);
}

static uint16_t vsram_read(const md_vdp *v, unsigned address)
{
    address &= 63u;
    if (address >= 40u)
        address = 0;
    return v->vsram[address];
}

static void vsram_write(md_vdp *v, unsigned address, uint16_t data)
{
    address &= 63u;
    if (address < 40u)
        v->vsram[address] = data & 0x7FFu;
}

static uint16_t cram_read(const md_vdp *v, unsigned address)
{
    uint16_t d = v->cram[address & 63u];
    if (mode4(v))
        return (uint16_t)((d & 7u) << 1 | (d & 56u) << 2);
    return (uint16_t)((d & 7u) << 1 | ((d >> 3) & 7u) << 5 | ((d >> 6) & 7u) << 9);
}

static void cram_write(md_vdp *v, unsigned address, uint16_t data)
{
    uint16_t d = (uint16_t)(((data >> 1) & 7u) | ((data >> 5) & 7u) << 3 | ((data >> 9) & 7u) << 6);
    if (mode4(v))
        d &= 63u;
    v->cram[address & 63u] = d;
    v->cram_bus_data = d;
    v->cram_bus_active = true;
}

static void irq_set_lines(md_vdp *v, uint8_t lines)
{
    if (lines == v->irq.lines)
        return;
    uint32_t before = md_vdp_irq_level(v);
    v->irq.lines = lines;
    uint32_t after = md_vdp_irq_level(v);
    if (before != after && v->on_irq)
        v->on_irq(v->user, after);
}

static uint8_t irq_wanted(const md_vdp *v)
{
    uint8_t l = 0;
    if (v->irq.ext_enable && v->irq.ext_pending)
        l |= 2u;
    if (v->irq.h_enable && v->irq.h_pending)
        l |= 4u;
    if (v->irq.v_enable && v->irq.v_pending)
        l |= 8u;
    return l;
}

static void irq_poll(md_vdp *v)
{
    if (v->irq.delay) {
        v->irq.delay--;
        return;
    }
    irq_set_lines(v, irq_wanted(v));
}

uint32_t md_vdp_irq_level(const md_vdp *v)
{
    if (v->irq.lines & 8u)
        return 6;
    if (v->irq.lines & 4u)
        return 4;
    if (v->irq.lines & 2u)
        return 2;
    return 0;
}

void md_vdp_ack(md_vdp *v, uint32_t level)
{
    if (level == 2)
        v->irq.ext_pending = false;
    if (level == 4) {
        if (v->irq.v_pending && v->irq.v_enable)
            v->irq.v_pending = false;
        else
            v->irq.h_pending = false;
    }
    if (level == 6 && v->irq.v_enable)
        v->irq.v_pending = false;
    irq_set_lines(v, (uint8_t)(v->irq.lines & irq_wanted(v)));
}

void md_vdp_external(md_vdp *v, bool pending) { v->irq.ext_pending = pending; }

static void dma_synchronize(md_vdp *v)
{
    v->dma.active = v->cmd.pending && !v->dma.wait && v->dma.mode <= 1;
}

static uint32_t dma_source_address(const md_vdp *v)
{
    return (uint32_t)(v->dma.mode & 1u) << 23 | (v->dma.source & 0x3FFFFFu) << 1;
}

static void dma_fetch(md_vdp *v)
{
    if (v->dma.active && !v->dma.read) {
        uint32_t a = dma_source_address(v) & 0xFFFFFFu;
        v->dma.data = v->dma_read ? v->dma_read(v->user, v->clock, a) : 0;
        v->dma.read = true;
    }
}

static void dma_step_source(md_vdp *v)
{
    v->dma.source = (v->dma.source & 0x3F0000u) | ((v->dma.source + 1u) & 0xFFFFu);
    v->cmd.address = (v->cmd.address + v->cmd.increment) & 0x1FFFFu;
}

static bool fifo_full(const md_vdp *v) { return v->fifo[3].upper || v->fifo[3].lower; }
static bool fifo_empty(const md_vdp *v) { return !v->fifo[0].upper && !v->fifo[0].lower; }
static bool slot_full(const md_vdp_slot *s) { return s->upper && s->lower; }

static void fifo_write(md_vdp *v, uint8_t target, uint32_t address, uint16_t data)
{
    for (unsigned i = 0; i < 4; i++) {
        md_vdp_slot *s = &v->fifo[i];
        if (!s->upper && !s->lower) {
            s->target = target;
            s->address = address & 0x1FFFFu;
            s->data = data;
            s->upper = s->lower = true;
            s->latency = 2;
            return;
        }
    }
}

static void dma_load(md_vdp *v)
{
    v->dma.read = false;
    fifo_write(v, v->cmd.target, v->cmd.address, v->dma.data);
    dma_step_source(v);
    if (--v->dma.length == 0) {
        v->cmd.pending = false;
        v->dma.wait = true;
        v->dma.preload = 0;
        dma_synchronize(v);
    }
}

static void dma_fill(md_vdp *v)
{
    switch (v->cmd.target) {
    case T_VRAM_WRITE:
        vram_write_byte(v, v->cmd.address ^ 1u, (uint8_t)(v->dma.data >> 8));
        break;
    case T_CRAM_WRITE:
        cram_write(v, v->cmd.address >> 1, v->dma.data);
        break;
    case T_VSRAM_WRITE:
        vsram_write(v, v->cmd.address >> 1, v->dma.data);
        break;
    default:
        break;
    }
    v->st.rambusy = true;
    dma_step_source(v);
    if (--v->dma.length == 0) {
        v->cmd.pending = false;
        v->dma.wait = true;
        dma_synchronize(v);
    }
}

static void dma_copy(md_vdp *v)
{
    if (!v->dma.read) {
        v->dma.read = true;
        v->dma.data = vram_read_byte(v, (v->dma.source ^ 1u) & 0x1FFFFu);
        v->st.rambusy = true;
        return;
    }
    v->dma.read = false;
    vram_write_byte(v, v->cmd.address ^ 1u, (uint8_t)v->dma.data);
    v->st.rambusy = true;
    dma_step_source(v);
    if (--v->dma.length == 0) {
        v->cmd.pending = false;
        v->dma.wait = true;
        dma_synchronize(v);
    }
}

static void dma_run(md_vdp *v)
{
    if (!v->cmd.pending || v->dma.wait)
        return;
    if (v->dma.mode <= 1 && !fifo_full(v) && v->dma.read)
        dma_load(v);
    else if (v->dma.mode == 2 && fifo_empty(v) && !v->st.rambusy)
        dma_fill(v);
    else if (v->dma.mode == 3 && !v->st.rambusy)
        dma_copy(v);
}

static void fifo_tick(md_vdp *v)
{
    for (unsigned i = 0; i < 4; i++) {
        md_vdp_slot *s = &v->fifo[i];
        if ((s->upper || s->lower) && s->latency > 0)
            s->latency--;
    }
}

static void fifo_advance(md_vdp *v)
{
    if (v->cmd.pending && v->dma.mode == 2) {
        v->dma.data = v->fifo[0].target == T_VRAM_WRITE ? v->fifo[0].data : v->fifo[1].data;
        v->dma.read = true;
        v->dma.wait = false;
    }
    md_vdp_slot first = v->fifo[0];
    v->fifo[0] = v->fifo[1];
    v->fifo[1] = v->fifo[2];
    v->fifo[2] = v->fifo[3];
    v->fifo[3] = first;
}

static bool fifo_run(md_vdp *v)
{
    md_vdp_slot *s = &v->fifo[0];
    if (fifo_empty(v) || s->latency > 0)
        return false;
    if (v->dma.active && v->dma.preload > 0)
        return false;
    if ((s->target == T_VRAM_WRITE || s->target == T_VRAM_READ) && !v->vram_mode) {
        if (s->lower) {
            s->lower = false;
            if (s->target == T_VRAM_WRITE)
                vram_write_byte(v, s->address ^ 1u, (uint8_t)s->data);
            return true;
        }
        if (s->upper) {
            s->upper = false;
            if (s->target == T_VRAM_WRITE)
                vram_write_byte(v, s->address, (uint8_t)(s->data >> 8));
            fifo_advance(v);
            return true;
        }
    }
    if (s->target == T_VRAM_WRITE && v->vram_mode)
        vram_write(v, (uint16_t)(s->address >> 1), s->data);
    else if (s->target == T_CRAM_WRITE)
        cram_write(v, s->address >> 1, s->data);
    else if (s->target == T_VSRAM_WRITE)
        vsram_write(v, s->address >> 1, s->data);
    s->lower = s->upper = false;
    fifo_advance(v);
    return true;
}

static bool prefetch_run(md_vdp *v)
{
    md_vdp_slot *p = &v->prefetch;
    if (slot_full(p))
        return false;
    uint32_t a = v->cmd.address;
    switch (v->cmd.target) {
    case T_VRAM_READ:
        if (!v->vram_mode) {
            if (!p->lower) {
                p->lower = true;
                p->data = (uint16_t)((p->data & 0xFF00u) | vram_read_byte(v, (a & ~1u) | 1u));
                return true;
            }
            if (!p->upper) {
                p->data = (uint16_t)((p->data & 0x00FFu) | vram_read_byte(v, a & ~1u) << 8);
                p->upper = true;
                v->cmd.ready = true;
                return true;
            }
            break;
        }
        p->lower = p->upper = true;
        p->data = (uint16_t)(vram_read_byte(v, a | 1u) * 0x0101u);
        v->cmd.ready = true;
        return true;
    case T_VSRAM_READ:
        p->lower = p->upper = true;
        p->data = (uint16_t)((vsram_read(v, a >> 1) & 0x07FFu) | (v->fifo[0].data & 0xF800u));
        v->cmd.ready = true;
        return true;
    case T_CRAM_READ:
        p->lower = p->upper = true;
        p->data = (uint16_t)((cram_read(v, a >> 1) & 0x0EEEu) | (v->fifo[0].data & ~0x0EEEu));
        v->cmd.ready = true;
        return true;
    case T_VRAM8_READ:
        p->lower = p->upper = true;
        p->data = (uint16_t)(vram_read_byte(v, a ^ 1u) | (v->fifo[0].data & 0xFF00u));
        v->cmd.ready = true;
        return true;
    default:
        break;
    }
    p->lower = p->upper = true;
    v->cmd.ready = true;
    return true;
}

static void prefetch_read(md_vdp *v, uint8_t target)
{
    if (target & 1u)
        return;
    v->prefetch.upper = v->prefetch.lower = false;
}

static void slot(md_vdp *v)
{
    v->st.rambusy = false;
    if (!(v->st.rambusy = fifo_run(v)))
        v->st.rambusy = prefetch_run(v);
}

static void hscroll_fetch(md_vdp *v)
{
    if (!display_enable(v)) {
        slot(v);
        return;
    }
    static const uint32_t mask[4] = {0u, 7u, ~7u, ~0u};
    uint16_t address = v->layers.hscroll_address;
    address = (uint16_t)(address + (((uint8_t)v->st.vcounter & mask[v->layers.hscroll_mode]) << 1));
    v->scroll_bus[0] = vram_read(v, address);
    v->scroll_bus[1] = vram_read(v, (uint16_t)(address + 1u));
    v->a.hscroll = v->scroll_bus[0] & 0x3FFu;
    v->b.hscroll = v->scroll_bus[1] & 0x3FFu;
}

static void vscroll_fetch_full(md_vdp *v)
{
    if (v->layers.vscroll_mode)
        return;
    v->a.vscroll = vsram_read(v, 0) & 0x3FFu;
    v->b.vscroll = vsram_read(v, 1) & 0x3FFu;
}

static void vscroll_fetch(md_vdp *v, int index)
{
    if (!v->layers.vscroll_mode)
        return;
    if (index == -1) {
        uint16_t val = h40(v) ? (uint16_t)(vsram_read(v, 38) & vsram_read(v, 39) & 0x3FFu) : 0;
        v->a.vscroll = v->b.vscroll = val;
    } else {
        unsigned address = (unsigned)index << 1;
        v->a.vscroll = vsram_read(v, address) & 0x3FFu;
        v->b.vscroll = vsram_read(v, address + 1u) & 0x3FFu;
    }
}

static void layer_begin(md_vdp_layer *l) { memset(l->pixels, 0, sizeof l->pixels); }

static void layer_attributes(md_vdp *v, md_vdp_layer *l)
{
    l->attr.address = l->nametable & 0x7FFFu;
    l->attr.hmask = (uint16_t)(32u * (1u + v->layers.width) - 1u);
    l->attr.vmask = (uint16_t)(32u * (1u + v->layers.height) - 1u);
    l->attr.hscroll = l->hscroll;
    l->attr.vscroll = l->vscroll;
    if (v->layers.height == 2)
        l->attr.vmask = (uint16_t)((32u * (1u + 3u) - 1u) & ~(1u << 6));
    if (v->layers.width == 2) {
        l->attr.hmask = 31;
        l->attr.vmask = 0;
    }
}

static void window_begin(md_vdp *v)
{
    v->window.l_hoffset = v->window.hoffset;
    v->window.l_hdir = v->window.hdir;
    v->window.l_voffset = v->window.voffset;
    v->window.l_vdir = v->window.vdir;
}

static void window_attributes(md_vdp *v, int index)
{
    if (index == -1) {
        v->a.windowed[0] = v->a.windowed[1] = false;
        return;
    }
    int32_t x = index << 4;
    int32_t y = (int32_t)v->st.vcounter;
    v->a.windowed[0] = v->a.windowed[1];
    v->a.windowed[1] = ((x < (int32_t)v->window.l_hoffset) ^ v->window.l_hdir) ||
                       ((y < (int32_t)v->window.l_voffset) ^ v->window.l_vdir);
    if (!v->a.windowed[1])
        return;
    v->a.attr.address = (uint16_t)((h40(v) ? v->window.nametable & ~0x400u : v->window.nametable) & 0x7FFFu);
    v->a.attr.hmask = h40(v) ? 63 : 31;
    v->a.attr.vmask = 31;
    v->a.attr.hscroll = 0;
    v->a.attr.vscroll = 0;
}

static void layer_mapping(md_vdp *v, md_vdp_layer *l, int index)
{
    if (!display_enable(v)) {
        slot(v);
        return;
    }
    unsigned il = interlace2(v);
    int64_t x = (int64_t)index * 16 - (int64_t)(l->attr.hscroll & 0x3F0u);
    uint64_t y = v->st.vcounter;
    if (il)
        y = y << 1 | v->st.field;
    y += l->attr.vscroll;
    uint64_t tile_x = (uint64_t)(x >> 3) & l->attr.hmask;
    uint64_t tile_y = (y >> (3 + il)) & l->attr.vmask;
    uint16_t address = (uint16_t)((l->attr.address + ((tile_y * (1u + l->attr.hmask) + tile_x) & 0xFFFu)) & 0x7FFFu);
    for (unsigned m = 0; m < 2; m++) {
        uint16_t data = vram_read(v, address);
        address = (uint16_t)((address + 1u) & 0x7FFFu);
        l->map[m].address = (uint16_t)(((data & 0x7FFu) << (4 + il)) & 0x7FFFu);
        l->map[m].hflip = (data >> 11) & 1u;
        l->map[m].palette = (data >> 13) & 3u;
        l->map[m].priority = (data >> 15) & 1u;
        unsigned py = (unsigned)(y & (7u + il * 8u));
        if (data & 0x1000u)
            py ^= 7u + il * 8u;
        l->map[m].address = (uint16_t)((l->map[m].address + (py << 1)) & 0x7FFFu);
        uint32_t extra = (uint32_t)l->map[m].priority << 2 | l->map[m].palette;
        extra |= extra << 4;
        extra |= extra << 8;
        extra |= extra << 16;
        push128(l->extras, extra);
    }
}

static void layer_pattern(md_vdp *v, md_vdp_layer *l, unsigned index)
{
    if (!display_enable(v)) {
        slot(v);
        return;
    }
    const unsigned m = index & 1u;
    uint16_t address = l->map[m].address;
    uint16_t hi = vram_read(v, (uint16_t)(l->generator | address));
    address = (uint16_t)((address + 1u) & 0x7FFFu);
    uint16_t lo = vram_read(v, (uint16_t)(l->generator | address));
    uint32_t data = (uint32_t)hi << 16 | lo;
    if (l->map[m].hflip)
        data = hflip32(data);
    push128(l->colors, data);
    if (index & 1u) {
        unsigned count = (index >> 1) << 4;
        for (int i = 15; i >= 0; i--) {
            unsigned shift = (((unsigned)i + (l->attr.hscroll & 15u)) * 4u) & 0xFFu;
            if (l->windowed[0] && !l->windowed[1] && (l->hscroll & 15u)) {
                if (15u - (unsigned)i < (l->hscroll & 15u))
                    shift = (shift + 64u) & 0xFFu;
            }
            unsigned color = nibble128(l->colors, shift);
            unsigned extra = nibble128(l->extras, shift);
            if (color)
                color |= (extra & 3u) << 4;
            if (count < 352u)
                l->pixels[count] = (md_vdp_pixel){(uint8_t)color, (uint8_t)((extra >> 2) & 1u), 0};
            count++;
        }
    }
}

static void sprite_begin(md_vdp *v)
{
    if (v->st.vblank)
        return;
    for (unsigned i = 0; i < 21; i++)
        v->spr.map[i].valid = false;
    v->spr.map_count = 0;
}

static void sprite_end(md_vdp *v)
{
    if (!v->st.vblank)
        for (unsigned i = 0; i < 512; i++)
            v->spr.pixels[i] = (md_vdp_pixel){0};
    v->spr.visible_link = 0;
    v->spr.visible_count = 0;
    v->spr.visible_stop = false;
    v->spr.visible_full = false;
    v->spr.fetch_index = 0;
    v->spr.pattern_index = 0;
    v->spr.pattern_slice = 0;
    v->spr.mask_active = false;
}

static int32_t sprite_line_y(const md_vdp *v)
{
    int32_t vc = (int32_t)(v->st.vcounter & 0x1FFu);
    if (vc & 0x100)
        vc -= 0x200;
    int32_t y = 129 + vc;
    if (interlace2(v))
        y = (int32_t)((uint32_t)y << 1 | v->st.field);
    return y;
}

static void sprite_mapping(md_vdp *v)
{
    if (!display_enable(v)) {
        slot(v);
        return;
    }
    if (v->test.disable_phase2)
        return;
    if (v->spr.visible_count++ < line_limit(v))
        return;
    unsigned il = interlace2(v);
    int32_t y = sprite_line_y(v);
    uint8_t id = v->spr.visible[v->spr.map_count % 20u];
    if (!h40(v))
        id &= 63u;
    const md_vdp_object *o = &v->spr.cache[id];
    int32_t height = (int32_t)((1u + o->height) << (3 + il));
    uint16_t base = v->spr.nametable;
    if (h40(v))
        base &= (uint16_t)~0x1FFu;
    md_vdp_sprite_map *m = &v->spr.map[v->spr.map_count++ % 21u];
    uint16_t address = (uint16_t)(base + id * 4u + 2u);
    uint16_t d2 = vram_read(v, address);
    uint16_t d3 = vram_read(v, (uint16_t)(address + 1u));
    m->valid = true;
    m->width = o->width;
    m->height = o->height;
    m->address = (uint16_t)(((d2 & 0x7FFu) << (4 + il)) & 0x7FFFu);
    m->hflip = (d2 >> 11) & 1u;
    m->palette = (d2 >> 13) & 3u;
    m->priority = (d2 >> 15) & 1u;
    m->x = d3 & 0x1FFu;
    y = y - (int32_t)(o->y & (il ? 1023u : 511u));
    if (d2 & 0x1000u)
        y = (height - 1) - y;
    y &= 31;
    m->address = (uint16_t)((m->address + (((unsigned)y >> (3 + il)) << (4 + il))) & 0x7FFFu);
    m->address = (uint16_t)((m->address + (((unsigned)y & (7u + il * 8u)) << 1)) & 0x7FFFu);
}

static unsigned blocks_per_line(bool wide) { return wide ? 20u : 16u; }

static void sprite_pattern(md_vdp *v, bool finish_line)
{
    unsigned slot_index = v->spr.fetch_index++;
    if (!display_enable(v) && !finish_line) {
        slot(v);
        return;
    }
    if (v->spr.pattern_index >= 21u)
        return;
    if (v->test.disable_phase3)
        v->spr.map[v->spr.pattern_index].valid = false;
    unsigned il = interlace2(v);
    md_vdp_sprite_map *o = &v->spr.map[v->spr.pattern_index];
    if (!o->valid) {
        v->spr.mask_check = false;
        return;
    }
    unsigned width = (1u + o->width) << 3;
    unsigned height = (1u + o->height) << (3 + il);
    if (!v->spr.mask_active) {
        if (v->spr.mask_check && !o->x) {
            v->spr.mask_active = true;
        } else {
            unsigned x = v->spr.pattern_slice * 8u;
            if (o->hflip)
                x = (width - 1u) - x;
            unsigned tile_x = x >> 3;
            unsigned tile_number = tile_x * (height >> (3 + il));
            uint16_t tile = (uint16_t)((o->address + (tile_number << (4 + il))) & 0x7FFFu);
            if (slot_index < 40)
                v->spr.fetch[slot_index] = (uint16_t)(v->spr.generator | tile);
            uint16_t hi = vram_read(v, (uint16_t)(v->spr.generator | tile));
            tile = (uint16_t)((tile + 1u) & 0x7FFFu);
            uint16_t lo = vram_read(v, (uint16_t)(v->spr.generator | tile));
            uint32_t data = (uint32_t)hi << 16 | lo;
            if (o->hflip)
                data = hflip32(data);
            for (unsigned i = 0; i < 8; i++) {
                unsigned px = (o->x + v->spr.pattern_slice * 8u + i - 128u) & 0x1FFu;
                uint8_t color = (uint8_t)(data >> 28);
                data <<= 4;
                if (px_solid(v->spr.pixels[px])) {
                    if (color)
                        v->spr.collision = true;
                } else {
                    color = (uint8_t)(color | o->palette << 4);
                    v->spr.pixels[px] = (md_vdp_pixel){color, o->priority, 0};
                }
            }
            if (o->x)
                v->spr.mask_check = true;
        }
    }
    if (++v->spr.pattern_slice >= 1u + o->width) {
        v->spr.pattern_slice = 0;
        v->spr.pattern_index++;
    }
}

static void sprite_scan(md_vdp *v)
{
    if (!display_enable(v))
        return;
    unsigned il = interlace2(v);
    int32_t y = sprite_line_y(v);
    if (v->test.disable_phase1)
        v->spr.visible_stop = true;
    for (unsigned n = 0; n < 2; n++) {
        if (v->spr.visible_stop)
            break;
        uint8_t id = v->spr.visible_link;
        const md_vdp_object *o = &v->spr.cache[id % 80u];
        v->spr.visible_link = o->link;
        if (!v->spr.visible_link || v->spr.visible_link >= 80u)
            v->spr.visible_stop = true;
        int32_t oy = (int32_t)(o->y & (il ? 1023u : 511u));
        int32_t height = (int32_t)((1u + o->height) << (3 + il));
        if (y < oy || y >= oy + height)
            continue;
        if (v->spr.visible_full) {
            v->spr.overflow = true;
            v->spr.visible_stop = true;
            break;
        }
        v->spr.visible[v->spr.visible_count++] = id;
        if (v->spr.visible_count >= line_limit(v))
            v->spr.visible_full = true;
    }
}

static void put(md_vdp *v, int32_t x, uint16_t word)
{
    if (v->row < 0 || x < 0 || x >= (int32_t)(h40(v) ? 320 : 256))
        return;
    v->pixels[(uint32_t)v->row * MD_VDP_W + (uint32_t)x] = word;
}

static void dac_dot(md_vdp *v, unsigned hpos, uint16_t color)
{
    int32_t x = h40(v) ? (int32_t)hpos - 0x0D - 13 : (int32_t)hpos - 0x0B - 13;
    put(v, x, (uint16_t)(0x5u << 9 | color));
}

static uint8_t sms_plane_b(const md_vdp *v, unsigned x, unsigned y)
{
    const sms_vdp *s = &v->sms;
    unsigned scroll = s->hscroll_lock && y < 16 ? 0 : s->latch_hscroll;
    unsigned u = (x - scroll) & 255u;
    unsigned col = (u - 8u) & 255u;
    bool second = ((x - (scroll & 7u)) & 8u) != 0;
    if (second)
        col = (col - 8u) & 255u;
    if (!s->vscroll_lock || col < 192)
        y += s->latch_vscroll;
    bool short_frame = sms_vdp_vlines(s) == 192;
    y %= short_frame ? 224u : 256u;
    unsigned base = short_frame ? (s->name_table & 14u) << 10 : ((s->name_table & 12u) << 10) | 0x700u;
    unsigned name = (base + (y >> 3) * 64u + (col >> 3) * 2u) & 0x3FFFu;
    unsigned tile = v->vram[sms_word(name)];
    unsigned attr = second ? v->vram[sms_word(name + 512u)] : tile;
    unsigned row = (tile & 0x1FFu) * 32u + ((y ^ (tile & 0x400u ? 7u : 0u)) & 7u) * 4u;
    row += second ? 2u : 0u;
    unsigned bit = (u & 7u) ^ (attr & (second ? 0x800u : 0x200u) ? 0u : 7u);
    unsigned color = second ? (attr >> 9) & 48u : (attr >> 7) & 16u;
    for (unsigned i = 0; i < 4; i++)
        color |= ((sms_byte(v, row + (i & 1u) + (i >> 1) * 512u) >> bit) & 1u) << i;
    return (uint8_t)color;
}

static void sms_pixel(md_vdp *v, unsigned x, bool draw)
{
    unsigned y = (unsigned)v->row;
    unsigned index = 16u | (v->io.background & 15u);
    const bool backdrop = !draw || (v->io.left_blank && x < 8);
    if (!backdrop) {
        uint8_t a, s;
        sms_vdp_mode4_dot(&v->sms, x, y, v->early_sprites, &a, &s);
        if (x >= 272 && x < 288 && v->line_h40 && v->prior_sprites[x - 272] != 0xff)
            s = v->prior_sprites[x - 272];
        v->spr.collision |= v->sms.collision;
        v->sms.collision = false;
        index = s && !(a & 32u) ? 16u | s : a & 31u;
        if (v->test.disable_layers)
            index = 16u | (v->io.background & 15u);
        if (v->test.force_layer) {
            unsigned f = v->test.force_layer == 1 ? 16u | s : v->test.force_layer == 2 ? a & 31u : sms_plane_b(v, x, y);
            index = v->test.disable_layers ? f : index & f;
        }
    }
    unsigned color = v->cram[index];
    unsigned word = (color & 3u) << 1 | (color & 12u) << 2 | (color & 48u) << 3;
    put(v, (int32_t)x, (uint16_t)(0x200u | (unsigned)backdrop << 11 | word));
}

static void dac_pixel(md_vdp *v, unsigned x, bool draw)
{
    if (mode4(v)) {
        sms_pixel(v, x, draw);
        return;
    }
    if (!draw || (v->io.left_blank && x < 8u)) {
        put(v, (int32_t)x, (uint16_t)(0x5u << 9 | v->cram[v->io.background & 63u]));
        return;
    }
    md_vdp_pixel g = {v->io.background, 0, 1};
    md_vdp_pixel a = v->a.pixels[16 + x];
    md_vdp_pixel b = v->b.pixels[16 + x];
    md_vdp_pixel s = v->spr.pixels[x & 511u];
    if (v->test.disable_layers) {
        if (v->test.force_layer == 1)
            g = s;
        if (v->test.force_layer == 2)
            g = a;
        if (v->test.force_layer == 3)
            g = b;
        a = b = s = (md_vdp_pixel){0, 0, 0};
    }
    md_vdp_pixel bg = px_above(a) || (px_solid(a) && !px_above(b)) ? a : px_solid(b) ? b : g;
    bool fg_s = px_above(s) || (px_solid(s) && !px_above(b) && !px_above(a));
    md_vdp_pixel pixel = fg_s ? s : bg;
    unsigned mode = 1;
    if (v->io.shadow_highlight) {
        mode = a.priority || b.priority || (v->test.force_layer == 1 && s.priority);
        if (fg_s) {
            switch (s.color) {
            case 0x0E:
            case 0x1E:
            case 0x2E:
                mode = 1;
                break;
            case 0x3E:
                mode += 1;
                pixel = bg;
                break;
            case 0x3F:
                mode = 0;
                pixel = bg;
                break;
            default:
                mode |= s.priority;
                break;
            }
        }
    }
    if (!v->test.disable_layers) {
        md_vdp_pixel f = v->test.force_layer == 1 ? s : v->test.force_layer == 2 ? a : b;
        if (v->test.force_layer) {
            if (pixel.backdrop)
                pixel = f;
            pixel.color &= f.color;
        }
    }
    put(v, (int32_t)x, (uint16_t)((pixel.backdrop & 1u) << 11 | (mode & 3u) << 9 | v->cram[pixel.color & 63u]));
}

static void update_screen_params(md_vdp *v)
{
    bool v30 = v->io.overscan;
    if (!v->pal && !v30) {
        v->st.topline = 0x1E5;
        v->st.bottomline = 0x0EA;
    }
    if (!v->pal && v30) {
        v->st.topline = 0x000;
        v->st.bottomline = 0x1FF;
    }
    if (v->pal && !v30) {
        v->st.topline = 0x1CA;
        v->st.bottomline = 0x102;
    }
    if (v->pal && v30) {
        v->st.topline = 0x1D2;
        v->st.bottomline = 0x10A;
    }
}

static void vblank_line(md_vdp *v, bool line)
{
    v->irq.v_transitioned |= v->st.vblank ^ line;
    if (v->st.vblank && !line)
        v->st.topline = v->st.vcounter;
    v->st.vblank = line;
}

static void vblank_check(md_vdp *v)
{
    unsigned first = active_height(v);
    if (v->st.vcounter == first)
        vblank_line(v, true);
    if (v->st.vcounter == 0x1FF)
        vblank_line(v, false);
}

static void vedge(md_vdp *v)
{
    if (v->on_z80_int)
        v->on_z80_int(v->user, false);
    if (!v->irq.v_transitioned)
        return;
    v->irq.v_transitioned = false;
    if (v->st.vblank) {
        if (v->on_z80_int)
            v->on_z80_int(v->user, true);
        v->irq.v_pending = true;
        v->irq.delay = h40(v) ? 3 : 2;
    }
}

static void vtick(md_vdp *v)
{
    if (v->st.vblank) {
        v->irq.h_counter = v->irq.h_frequency;
    } else if (v->irq.h_counter-- == 0) {
        v->irq.h_counter = v->irq.h_frequency;
        v->irq.h_pending = true;
        v->irq.delay = h40(v) ? 3 : 2;
    }
    if (v->st.vcounter == v->st.bottomline)
        v->st.vcounter = v->st.topline;
    else
        v->st.vcounter = (v->st.vcounter + 1u) & 0x1FFu;
    vblank_check(v);
}

static void htick(md_vdp *v)
{
    v->st.hcounter++;
    uint8_t h = v->st.hcounter;
    if (v->line_h40) {
        if (h == 0x00)
            vedge(v);
        else if (h == 0x05)
            v->st.hblank = false;
        else if (h == 0xA5)
            vtick(v);
        else if (h == 0xB3)
            v->st.hblank = true;
        else if (h == 0xB6)
            v->st.hcounter = 0xE4;
    } else {
        if (h == 0x00)
            vedge(v);
        else if (h == 0x05)
            v->st.hblank = false;
        else if (h == 0x85)
            vtick(v);
        else if (h == 0x93)
            v->st.hblank = true;
        else if (h == 0x94)
            v->st.hcounter = 0xE9;
    }
    irq_poll(v);
}

static uint32_t slot_clocks(md_vdp *v)
{
    static const uint8_t edclk[17] = {5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 4, 4};
    uint8_t h = v->st.hcounter;
    bool sync = v->line_h40 ? (h >= 0xE6 && h <= 0xF6) : (h >= 0xEC && h <= 0xFC);
    if (v->line_h40 && v->latch.clock_select && sync) {
        uint32_t c = 0;
        for (unsigned i = 0; i < 4; i++) {
            c += edclk[v->st.edclk_pos];
            v->st.edclk_pos = (uint8_t)((v->st.edclk_pos + 1u) % 17u);
        }
        return c;
    }
    return v->line_h40 || v->latch.clock_select ? 16u : 20u;
}

static unsigned ticks_per_line(bool wide) { return wide ? 210u : 171u; }

static uint8_t tick_op(const md_vdp *v, unsigned i, bool *refresh)
{
    bool wide = v->line_h40;
    unsigned nb = blocks_per_line(wide);
    *refresh = false;
    if (i < nb * 8u) {
        unsigned b = i >> 3, j = i & 7u;
        static const uint8_t ops[8] = {OP_A_MAP, OP_SLOT, OP_A_PAT, OP_A_PAT, OP_B_MAP, OP_S_MAP, OP_B_PAT, OP_B_PAT};
        if (j == 1 && (b & 3u) == 3u) {
            *refresh = true;
            return OP_REFRESH;
        }
        return ops[j];
    }
    unsigned t = i - nb * 8u;
    if (wide) {
        if (t <= 1 || t == 25)
            return OP_SLOT;
        if (t <= 5)
            return OP_S_PAT;
        if (t <= 36)
            return OP_S_PAT_SCAN;
        if (t == 37)
            return OP_HSCROLL;
        if (t <= 41)
            return OP_S_PAT_SCAN;
        if (t == 42)
            return OP_A_MAP;
        if (t == 43) {
            if (!display_enable(v)) {
                *refresh = true;
                return OP_REFRESH;
            }
            return OP_S_PAT_SCAN;
        }
        if (t <= 45)
            return OP_A_PAT_SCAN;
        if (t == 46)
            return OP_B_MAP;
        if (t == 47)
            return OP_S_PAT_SCAN;
        return OP_B_PAT_SCAN;
    }
    if (t <= 1 || t == 19 || t == 29)
        return OP_SLOT;
    if (t <= 5)
        return OP_S_PAT;
    if (t <= 28)
        return OP_S_PAT_SCAN;
    if (t == 30)
        return OP_HSCROLL;
    if (t <= 34)
        return OP_S_PAT_SCAN;
    if (t == 35)
        return OP_A_MAP;
    if (t == 36) {
        if (!display_enable(v)) {
            *refresh = true;
            return OP_REFRESH;
        }
        return OP_S_PAT_SCAN;
    }
    if (t <= 38)
        return OP_A_PAT_SCAN;
    if (t == 39)
        return OP_B_MAP;
    if (t == 40)
        return OP_S_PAT_SCAN;
    return OP_B_PAT_SCAN;
}

static int32_t picture_row(const md_vdp *v)
{
    uint32_t y = v->st.vcounter;
    unsigned top = (v->pal ? 38u : 11u) - (v->latch.overscan ? 8u : 0u);
    unsigned bottom = (v->pal ? 256u : 232u) + (v->latch.overscan ? 8u : 0u);
    if (mode4(v) || v->st.vblank) {
        if (y >= active_height(v))
            return -1;
    } else if (y >= 512u - top && v->st.topline != 511u) {
        y -= 512u - top;
    } else if (y >= bottom) {
        return -1;
    } else {
        y += v->upper_rows;
    }
    if (v->latch.interlace && v->io.interlace == 3)
        return (int32_t)(y * 2u + v->st.field);
    return (int32_t)y;
}

static void line_begin(md_vdp *v)
{
    v->latch.width = v->io.width;
    v->latch.clock_select = v->io.clock_select;
    v->line_h40 = v->latch.width;
    v->st.edclk_pos = 0;
    v->st.hcounter = 0;
    v->tick = 0;
    sprite_begin(v);
    if (v->st.vcounter == 0)
        v->upper_rows = v->rows_drawn <= 38 ? v->rows_drawn : 0;
    v->row = picture_row(v);
    if (v->row >= 0) {
        if (mode4(v)) {
            if (v->sms_dirty) {
                for (unsigned i = 0; i < sizeof v->sms.vram; i++)
                    v->sms.vram[i] = sms_byte(v, i);
                v->sms_dirty = false;
            }
            v->sms.overflow = false;
            sms_vdp_mode4_line(&v->sms, (unsigned)v->row, v->line_h40 ? v->prior_sprites : NULL);
            v->early_sprites = 0;
            if (v->line_h40)
                while (v->early_sprites < 4 && v->sms.objects[4 + v->early_sprites].y != SMS_VDP_NO_OBJECT)
                    v->early_sprites++;
            v->spr.overflow |= v->sms.overflow && v->io.display;
        }
        v->row_width[v->row] = v->line_h40 ? 320 : 256;
        v->rows_drawn++;
    }
    v->line_top = v->st.vcounter == v->st.topline;
}

static void line_end(md_vdp *v)
{
    if (v->st.vcounter != v->st.bottomline)
        return;
    v->latch.interlace = v->io.interlace & 1u;
    v->latch.overscan = v->io.overscan;
    unsigned height = active_height(v);
    if (v->rows_drawn > height && v->rows_drawn <= MD_VDP_H / 2u)
        height = v->rows_drawn;
    v->height = height * (v->io.interlace == 3 ? 2u : 1u);
    v->frames++;
    v->last_rows_drawn = v->rows_drawn;
    v->rows_drawn = 0;
    if (v->last_rows_drawn == 0)
        memset(v->pixels, 0, sizeof v->pixels);
    if (v->on_frame)
        v->on_frame(v->user);
    v->st.field ^= 1u;
    update_screen_params(v);
}

static void pre(md_vdp *v, unsigned i)
{
    unsigned nb = blocks_per_line(v->line_h40);
    if (i < nb * 8u) {
        unsigned b = i >> 3, j = i & 7u;
        if (j == 0) {
            vscroll_fetch(v, (int)b);
            layer_attributes(v, &v->a);
            layer_attributes(v, &v->b);
            window_attributes(v, (int)b);
        } else if (j == 2) {
            v->block_den = display_enable(v);
        }
        return;
    }
    unsigned t = i - nb * 8u;
    if (t == 2) {
        vscroll_fetch_full(v);
        sprite_end(v);
    }
    if (v->line_h40) {
        if (t == 37) {
            layer_begin(&v->a);
            layer_begin(&v->b);
            window_begin(v);
        }
    } else {
        if (t == 20)
            window_begin(v);
        if (t == 30) {
            layer_begin(&v->a);
            layer_begin(&v->b);
        }
    }
    if (t == (v->line_h40 ? 42u : 35u)) {
        vscroll_fetch(v, -1);
        layer_attributes(v, &v->a);
        layer_attributes(v, &v->b);
        window_attributes(v, -1);
    }
}

static void left_border(md_vdp *v)
{
    const md_vdp_layer *l = v->test.force_layer == 2 ? &v->a : &v->b;
    unsigned scroll = l->attr.hscroll & 15u;
    unsigned width = v->line_h40 ? 13u : 14u;
    for (unsigned x = 0; x < width; x++) {
        unsigned p = 16u - width + x;
        unsigned index;
        if (p >= scroll) {
            index = l->pixels[p].color;
        } else {
            unsigned pos = 16u + p - scroll;
            unsigned half = (pos >> 2) & 1u;
            uint16_t data;
            if (l == &v->a && pos >= 8) {
                data = v->scroll_bus[half];
            } else {
                unsigned first = v->line_h40 ? 36u : 28u;
                uint16_t address = l == &v->b ? v->spr.fetch[first + (pos >> 3)] :
                    v->line_h40 ? v->spr.fetch[33] : (uint16_t)(v->spr.fetch[25] + 512u);
                data = vram_read(v, (uint16_t)(address + half));
            }
            index = ((data >> ((3u - (pos & 3u)) * 4u)) & 15u) | v->border_palette[pos >> 3] << 4;
        }
        v->left_border[v->row][x] = (uint16_t)(0x200u | v->cram[index]);
    }
}

static void right_border(md_vdp *v)
{
    md_vdp_layer *l = v->test.force_layer == 2 ? &v->a : &v->b;
    unsigned scroll = l->attr.hscroll & 15u;
    unsigned first = l == &v->a ? 0u : 4u;
    for (unsigned x = 0; x < 14; x++) {
        unsigned index;
        if (x < scroll) {
            unsigned shift = (scroll - x - 1u) * 4u;
            index = nibble128(l->colors, shift) | (nibble128(l->extras, shift) & 3u) << 4;
        } else {
            unsigned p = x - scroll;
            uint16_t address = v->spr.fetch[first + (p >> 3)];
            uint16_t data = vram_read(v, (uint16_t)(address + ((p >> 2) & 1u)));
            index = ((data >> ((3u - (p & 3u)) * 4u)) & 15u) | v->b.map[p >> 3].palette << 4;
        }
        uint16_t color = (uint16_t)(0x200u | v->cram[index]);
        v->right_border[v->row][x] = color;
        if (!v->line_h40)
            v->pixels[(uint32_t)v->row * MD_VDP_W + 256 + x] = color;
    }
}

static void post(md_vdp *v, unsigned i, uint8_t op)
{
    unsigned nb = blocks_per_line(v->line_h40);
    bool block = i < nb * 8u;
    unsigned b = i >> 3, j = i & 7u;
    unsigned t = i - nb * 8u;
    if (mode4(v) && (op == OP_S_MAP || op == OP_S_PAT || op == OP_S_PAT_SCAN ||
                     op == OP_A_PAT_SCAN || op == OP_B_PAT_SCAN)) {
        if (!display_enable(v))
            slot(v);
        return;
    }
    switch (op) {
    case OP_SLOT:
        slot(v);
        break;
    case OP_A_MAP:
        layer_mapping(v, &v->a, block ? (int)b : -1);
        break;
    case OP_B_MAP:
        layer_mapping(v, &v->b, block ? (int)b : -1);
        break;
    case OP_A_PAT:
        layer_pattern(v, &v->a, b * 2u + j);
        break;
    case OP_B_PAT:
        layer_pattern(v, &v->b, b * 2u + j - 4u);
        break;
    case OP_S_MAP:
        sprite_mapping(v);
        break;
    case OP_S_PAT:
        if (v->row < 0 && v->st.vcounter == 511u && v->st.topline == 511u) {
            slot(v);
            break;
        }
        sprite_pattern(v, v->latch.display && v->row >= 0 && v->st.vcounter == active_height(v));
        if (t == 5 && v->st.vblank && v->st.vcounter == active_height(v))
            for (unsigned k = 0; k < (unsigned)v->spr.pattern_index + (v->spr.pattern_slice != 0); k++)
                v->spr.map[k].x = 0;
        break;
    case OP_S_PAT_SCAN:
        sprite_pattern(v, false);
        sprite_scan(v);
        break;
    case OP_A_PAT_SCAN:
        layer_pattern(v, &v->a, t - (v->line_h40 ? 44u : 37u));
        sprite_scan(v);
        break;
    case OP_B_PAT_SCAN:
        layer_pattern(v, &v->b, t - (v->line_h40 ? 48u : 41u));
        sprite_scan(v);
        break;
    case OP_HSCROLL:
        hscroll_fetch(v);
        break;
    default:
        break;
    }
    if (!mode4(v) && v->row >= 0) {
        if (i == 0) {
            memset(v->left_border[v->row], 0, sizeof v->left_border[0]);
            memset(v->right_border[v->row], 0, sizeof v->right_border[0]);
            if (v->test.force_layer >= 2)
                left_border(v);
        }
        if (t == 7) {
            v->border_palette[0] = v->b.map[0].palette;
            v->border_palette[1] = v->b.map[1].palette;
            if (v->test.force_layer >= 2)
                right_border(v);
        }
    }
    if (block && j == 7 && v->line_top && v->st.vcounter == 511u && !mode4(v)) {
        for (unsigned x = b * 16u; x < b * 16u + 16u; x++) {
            unsigned index = v->io.background;
            if (v->test.force_layer == 1)
                index = v->spr.pixels[x].color;
            if (v->test.force_layer == 2)
                index = v->a.pixels[16 + x].color;
            if (v->test.force_layer == 3)
                index = v->b.pixels[16 + x].color;
            v->top_border[x] = (uint16_t)(0x200u | v->cram[index & 63u]);
        }
    }
    if (block && j == 7 && v->row >= 0) {
        bool draw = v->block_den && !v->line_top;
        for (unsigned p = 0; p < 16; p++)
            dac_pixel(v, b * 16u + p, draw);
        if (!v->line_h40 && b == nb - 1u) {
            uint16_t border = (uint16_t)(0x5u << 9 | v->cram[v->io.background & 63u]);
            for (unsigned x = 256; x < MD_VDP_W; x++) {
                uint16_t word = border;
                if (!mode4(v) && x < 270 && v->test.force_layer == 1)
                    word = (uint16_t)(0x200u | v->cram[0]);
                v->pixels[(uint32_t)v->row * MD_VDP_W + x] = word;
            }
        }
    }
}

static void tick_work(md_vdp *v, bool refresh)
{
    htick(v);
    if (v->cram_bus_active) {
        dac_dot(v, v->st.hcounter * 2u + 1u, v->cram_bus_data);
        if (display_enable(v) || fifo_empty(v) || v->fifo[0].target != T_CRAM_WRITE) {
            v->cram_bus_active = false;
        } else {
            if (v->fifo[0].latency > 1 || v->refreshing)
                v->cram_bus_data = v->cram[v->io.background & 63u];
            dac_dot(v, v->st.hcounter * 2u + 2u, v->cram_bus_data);
        }
    }
    if (v->latch.display > v->io.display || fifo_empty(v))
        v->latch.display = v->io.display;
    if (refresh) {
        v->refreshing = true;
        if (v->dma.active && v->dma.preload > 0)
            v->dma.preload = h40(v) ? 6 : 4;
    } else {
        fifo_tick(v);
        if (v->dma.active && !v->refreshing)
            dma_fetch(v);
        v->refreshing = false;
        if (v->dma.active && v->dma.preload > 0)
            v->dma.preload--;
    }
    v->st.rambusy = true;
}

static void begin_tick(md_vdp *v)
{
    pre(v, v->tick);
    v->op = tick_op(v, v->tick, &v->op_refresh);
    dma_run(v);
    v->next_end = v->clock + slot_clocks(v);
}

void md_vdp_run(md_vdp *v, uint64_t until)
{
    while (v->next_end <= until) {
        v->clock = v->next_end;
        tick_work(v, v->op_refresh);
        post(v, v->tick, v->op);
        if (++v->tick >= ticks_per_line(v->line_h40)) {
            line_end(v);
            line_begin(v);
        }
        begin_tick(v);
    }
}

void md_vdp_reset(md_vdp *v, bool pal)
{
    md_vdp_frame_fn *on_frame = v->on_frame;
    md_vdp_irq_fn *on_irq = v->on_irq;
    md_vdp_z80_int_fn *on_z80_int = v->on_z80_int;
    md_vdp_dma_read_fn *dma_read = v->dma_read;
    const md_vdp_underlay *underlay = v->underlay;
    void *user = v->user;
    memset(v, 0, sizeof *v);
    v->on_frame = on_frame;
    v->on_irq = on_irq;
    v->on_z80_int = on_z80_int;
    v->dma_read = dma_read;
    v->underlay = underlay;
    v->user = user;
    v->pal = pal;
    sms_vdp_reset(&v->sms, SMS_VDP_MS, 2, pal);
    v->sms_dirty = true;
    v->prefetch.upper = v->prefetch.lower = true;
    v->dma.wait = true;
    v->height = 224;
    update_screen_params(v);
    line_begin(v);
    begin_tick(v);
}

uint16_t md_vdp_hv(const md_vdp *v)
{
    if (v->io.counter_latch)
        return v->st.counter_latch;
    uint16_t vc = v->st.vcounter;
    if (v->io.interlace & 1u) {
        if (v->io.interlace & 2u)
            vc = (uint16_t)((vc << 1) & 0x1FFu);
        vc = (uint16_t)((vc & ~1u) | ((vc >> 8) & 1u));
    }
    return (uint16_t)((vc & 0xFFu) << 8 | v->st.hcounter);
}

static uint16_t status(md_vdp *v, uint16_t open)
{
    v->cmd.latch = false;
    uint16_t r = (uint16_t)(open & 0xFC00u);
    r |= v->pal ? 1u : 0u;
    r |= v->cmd.pending ? 2u : 0u;
    r |= v->st.hblank ? 4u : 0u;
    r |= (v->st.vblank || !display_enable(v)) ? 8u : 0u;
    r |= ((v->io.interlace & 1u) && v->st.field) ? 0x10u : 0u;
    r |= v->spr.collision ? 0x20u : 0u;
    r |= v->spr.overflow ? 0x40u : 0u;
    r |= v->irq.v_pending ? 0x80u : 0u;
    r |= fifo_full(v) ? 0x100u : 0u;
    r |= fifo_empty(v) ? 0x200u : 0u;
    v->spr.collision = false;
    v->spr.overflow = false;
    return r;
}

static void wait_until(md_vdp *v, uint64_t *now, bool (*done)(const md_vdp *))
{
    md_vdp_run(v, *now);
    while (!done(v)) {
        *now += 7u;
        md_vdp_run(v, *now);
    }
}

static bool prefetch_ready(const md_vdp *v) { return slot_full(&v->prefetch); }
static bool fifo_room(const md_vdp *v) { return !fifo_full(v); }
static bool dma_released(const md_vdp *v) { return !v->dma.active; }

uint16_t md_vdp_read(md_vdp *v, uint64_t *now, uint32_t port, uint16_t open)
{
    md_vdp_run(v, *now);
    port &= 0x1Fu;
    if (port < 4) {
        v->cmd.latch = false;
        v->cmd.ready = false;
        wait_until(v, now, prefetch_ready);
        v->cmd.address = (v->cmd.address + v->cmd.increment) & 0x1FFFFu;
        v->cmd.ready = false;
        prefetch_read(v, v->cmd.target);
        return v->prefetch.data;
    }
    if (port < 8)
        return status(v, open);
    if (port < 0x10)
        return md_vdp_hv(v);
    return open;
}

static void write_register(md_vdp *v, uint16_t data)
{
    unsigned reg = (data >> 8) & 0x1Fu;
    uint8_t d = (uint8_t)data;
    if (!v->io.mode5 && reg > 0xA)
        return;
    if (reg <= 10) {
        v->sms.latch_control = false;
        sms_vdp_control(&v->sms, reg == 1 ? (uint8_t)(d & 0xfeu) : d);
        sms_vdp_control(&v->sms, (uint8_t)(0x80u | reg));
    }
    switch (reg) {
    case 0x00:
        v->io.overlay = d & 1u;
        if (!v->io.counter_latch && (d & 2u))
            v->st.counter_latch = md_vdp_hv(v);
        v->io.counter_latch = (d >> 1) & 1u;
        v->io.mode4 = (d >> 2) & 1u;
        v->irq.h_enable = (d >> 4) & 1u;
        v->irq.delay = h40(v) ? 3 : 2;
        v->io.left_blank = (d >> 5) & 1u;
        break;
    case 0x01:
        v->io.mode5 = (d >> 2) & 1u;
        if (v->io.overscan != ((d >> 3) & 1u)) {
            v->io.overscan = (d >> 3) & 1u;
            vblank_check(v);
        }
        v->dma.enable = (d >> 4) & 1u;
        v->irq.v_enable = (d >> 5) & 1u;
        v->irq.delay = h40(v) ? 3 : 2;
        v->io.display = (d >> 6) & 1u;
        v->vram_mode = (d >> 7) & 1u;
        break;
    case 0x02:
        v->a.nametable = (uint16_t)((v->a.nametable & 0x0FFFu) | ((d >> 3) & 15u) << 12);
        break;
    case 0x03:
        v->window.nametable = (uint16_t)((v->window.nametable & 0x03FFu) | ((d >> 1) & 63u) << 10);
        break;
    case 0x04:
        v->b.nametable = (uint16_t)((v->b.nametable & 0x0FFFu) | (d & 15u) << 12);
        break;
    case 0x05:
        v->spr.nametable = (uint16_t)((v->spr.nametable & 0x00FFu) | (uint16_t)d << 8);
        break;
    case 0x06:
        v->spr.generator = (uint16_t)((v->spr.generator & 0x7FFFu) | ((d >> 5) & 1u) << 15);
        break;
    case 0x07:
        v->io.background = d & 63u;
        break;
    case 0x0A:
        v->irq.h_frequency = d;
        break;
    case 0x0B:
        v->layers.hscroll_mode = d & 3u;
        v->layers.vscroll_mode = (d >> 2) & 1u;
        v->irq.ext_enable = (d >> 3) & 1u;
        break;
    case 0x0C:
        v->io.width = d & 1u;
        v->io.interlace = (d >> 1) & 3u;
        v->io.shadow_highlight = (d >> 3) & 1u;
        v->io.external_color = (d >> 4) & 1u;
        v->io.hsync = (d >> 5) & 1u;
        v->io.vsync = (d >> 6) & 1u;
        v->io.clock_select = (d >> 7) & 1u;
        break;
    case 0x0D:
        v->layers.hscroll_address = (uint16_t)((d & 0x7Fu) << 9);
        break;
    case 0x0E:
        v->a.generator = (uint16_t)((v->a.generator & 0x7FFFu) | (d & 1u) << 15);
        v->b.generator = (uint16_t)((v->b.generator & 0x7FFFu) | (((d >> 4) & 1u) && (d & 1u)) << 15);
        break;
    case 0x0F:
        v->cmd.increment = d;
        break;
    case 0x10:
        v->layers.width = d & 3u;
        v->layers.height = (d >> 4) & 3u;
        break;
    case 0x11:
        v->window.hoffset = (uint16_t)((d & 31u) << 4);
        v->window.hdir = (d >> 7) & 1u;
        break;
    case 0x12:
        v->window.voffset = (uint16_t)((d & 31u) << 3);
        v->window.vdir = (d >> 7) & 1u;
        break;
    case 0x13:
        v->dma.length = (uint16_t)((v->dma.length & 0xFF00u) | d);
        break;
    case 0x14:
        v->dma.length = (uint16_t)((v->dma.length & 0x00FFu) | d << 8);
        break;
    case 0x15:
        v->dma.source = (v->dma.source & 0x3FFF00u) | d;
        break;
    case 0x16:
        v->dma.source = (v->dma.source & 0x3F00FFu) | (uint32_t)d << 8;
        break;
    case 0x17:
        v->dma.source = (v->dma.source & 0x00FFFFu) | (uint32_t)(d & 63u) << 16;
        v->dma.mode = (d >> 6) & 3u;
        break;
    default:
        break;
    }
}

static void control_write(md_vdp *v, uint16_t data)
{
    if (v->cmd.latch) {
        v->cmd.latch = false;
        v->cmd.address = (v->cmd.address & 0x3FFFu) | (uint32_t)(data & 7u) << 14;
        v->cmd.target = (uint8_t)((v->cmd.target & 3u) | ((data >> 4) & 3u) << 2);
        v->cmd.ready = ((data >> 6) & 1u) | (v->cmd.target & 1u);
        v->cmd.pending |= ((data >> 7) & 1u) && v->dma.enable;
        prefetch_read(v, v->cmd.target);
        if (v->cmd.pending && v->dma.mode != 2) {
            if (v->dma.mode < 2)
                v->dma.preload = 7;
            v->dma.read = false;
            v->dma.wait = false;
        }
        dma_synchronize(v);
        return;
    }
    v->cmd.target = (uint8_t)((v->cmd.target & 0xCu) | (data >> 14));
    v->cmd.ready = true;
    if ((data >> 14) != 2) {
        v->cmd.address = (v->cmd.address & 0x1C000u) | (data & 0x3FFFu);
        v->cmd.latch = true;
        return;
    }
    write_register(v, data);
}

void md_vdp_write(md_vdp *v, uint64_t *now, uint32_t port, uint16_t data)
{
    md_vdp_run(v, *now);
    port &= 0x1Fu;
    if (port < 4) {
        v->cmd.latch = false;
        v->cmd.ready = true;
        wait_until(v, now, fifo_room);
        fifo_write(v, v->cmd.target, v->cmd.address, data);
        v->cmd.address = (v->cmd.address + v->cmd.increment) & 0x1FFFFu;
        return;
    }
    if (port < 8) {
        control_write(v, data);
        if (v->dma.active)
            wait_until(v, now, dma_released);
        return;
    }
    if (port >= 0x18 && port < 0x1C) {
        v->test_address = (data >> 8) & 15u;
        return;
    }
    if (port >= 0x1C && v->test_address == 0) {
        v->test.disable_layers = (data >> 6) & 1u;
        v->test.force_layer = (data >> 7) & 3u;
        v->test.disable_phase1 = (data >> 12) & 1u;
        v->test.disable_phase2 = (data >> 13) & 1u;
        v->test.disable_phase3 = (data >> 14) & 1u;
    }
}

uint64_t md_vdp_next_event(const md_vdp *v)
{
    if (v->irq.delay || irq_wanted(v) != v->irq.lines)
        return v->next_end;
    unsigned vt = v->line_h40 ? 0xA4u : 0x84u;
    unsigned e = v->tick <= vt ? vt : ticks_per_line(v->line_h40) - 1u;
    return v->next_end + (uint64_t)(e - v->tick) * 16u;
}

uint32_t md_vdp_rgb(uint16_t pixel)
{
    static const uint8_t lookup[3][8] = {
        {0, 29, 52, 70, 87, 101, 116, 130},
        {0, 52, 87, 116, 144, 172, 206, 255},
        {130, 144, 158, 172, 187, 206, 228, 255},
    };
    unsigned m = (pixel >> 9) & 3u;
    if (m > 2)
        m = 1;
    unsigned r = pixel & 7u, g = (pixel >> 3) & 7u, b = (pixel >> 6) & 7u;
    return (uint32_t)lookup[m][r] << 16 | (uint32_t)lookup[m][g] << 8 | lookup[m][b];
}
