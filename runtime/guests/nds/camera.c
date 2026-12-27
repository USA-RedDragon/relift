/** @file camera.c
 * @brief DSi dual MT9V113 sensors and camera port. GBATEK: DSi I2C Devices, Aptina Camera Initialization,
 * SYSCTL, XDMA, MODE and Camera Interface. The source is two vertical grey bars, never a host camera.
 */
#include "nds_int.h"

#include <string.h>

enum { FRAME = RL_NDS_TICK_HZ / 30, ENABLE = 0x8000, CTRL_ERROR = 16, EXT_CAMERA = 1u << 17 };

static void scan(rl_sched *sched, rl_event *event, uint64_t when);

static uint16_t get(const nds_sensor *s, unsigned a)
{
    return (uint16_t)(s->mcu[a & 0x7FFF] << 8 | s->mcu[(a + 1) & 0x7FFF]);
}

static void put(nds_sensor *s, unsigned a, uint16_t word)
{
    s->mcu[a & 0x7FFF] = (uint8_t)(word >> 8);
    s->mcu[(a + 1) & 0x7FFF] = (uint8_t)word;
}

void nds_camera_reset(rl_nds *m)
{
    nds_camera *c = &m->dd.camera;
    if (m->sched && c->event.fire)
        rl_sched_cancel(m->sched, &c->event);
    memset(c, 0, sizeof *c);
    c->event = (rl_event){.fire = scan, .opaque = m};
    for (unsigned i = 0; i < 2; i++) {
        nds_sensor *s = &c->sensor[i];
        s->reg[0] = 0x2280;
        s->reg[8] = 0x366;
        s->reg[9] = 0xF5;
        s->reg[10] = 0x21F9;
        s->reg[12] = 0x4029;
        s->reg[13] = 0x50;
        put(s, 0x2703, 256);
        put(s, 0x2705, 192);
        put(s, 0x2707, 640);
        put(s, 0x2709, 480);
        s->mcu[0x2104] = 3;
    }
}

/**
 * coverage: nds/dsi i2c.camera.inner i2c.camera.outer i2c.camera.detect i2c.camera.standby camera.clock
 */
bool nds_camera_select(rl_nds *m, uint8_t device)
{
    nds_camera *c = &m->dd.camera;
    c->device = 0;
    if ((device & 0xFC) != 0x78 || !(c->module & 32) || !(m->dsi.clk9 & 0x100))
        return false;
    c->device = device;
    c->sensor[(device >> 1) & 1].phase = 0;
    return true;
}

static bool accessible(const nds_sensor *s, unsigned a)
{
    return a < 0x4000 && !(a & 1) && (!(s->reg[12] & 1) || a < 0x52 || (a >= 0x3000 && a < 0x3200));
}

/**
 * coverage: nds/dsi i2c.camera.sysctl i2c.camera.core i2c.camera.xdma i2c.camera.mcu i2c.camera.init
 */
static uint16_t access_word(nds_sensor *s, bool write, uint16_t v)
{
    unsigned a = s->addr;
    if (!accessible(s, a))
        return 0xFFFF;
    if (a >= 0x990 && a <= 0x99E) {
        unsigned base = s->reg[0x98C / 2], index = (base + a - 0x990) & 0x7FFF;
        if (!write)
            return base & 0x8000 ? s->mcu[index] : get(s, index);
        if (base & 0x8000)
            s->mcu[index] = (uint8_t)v;
        else
            put(s, index, v);
        if (index == 0x2103) {
            uint8_t cmd = s->mcu[index];
            if (cmd >= 1 && cmd <= 3)
                s->mcu[0x2104] = cmd == 1 ? 3 : cmd == 2 ? 7 : 9;
            s->mcu[index] = 0;
        }
        return 0;
    }
    if (write && a) {
        if (a == 0x18) {
            v = (uint16_t)((v & 0x3F) | ((v & 1) << 14));
            s->reg[0x301A / 2] = (uint16_t)((s->reg[0x301A / 2] & ~4) | (v & 1 ? 0 : 4));
        }
        if (a == 0x14)
            v = (uint16_t)((v & 0x3FFF) | (v & 2 ? 0x8000 : 0));
        s->reg[a / 2] = v;
    }
    return s->reg[a / 2];
}

uint8_t nds_camera_byte(rl_nds *m, bool read, uint8_t data)
{
    nds_camera *c = &m->dd.camera;
    nds_sensor *s = &c->sensor[c->device >> 1 & 1];
    if (!(m->dsi.clk9 & 0x100) || !(c->module & 32))
        return 0xFF;
    if (read) {
        if (!s->phase) {
            s->word = access_word(s, false, 0);
            s->phase = 1;
            return (uint8_t)(s->word >> 8);
        }
        s->phase = 0;
        s->addr += 2;
        return (uint8_t)s->word;
    }
    s->word = (uint16_t)(s->word << 8 | data);
    if (++s->phase == 2)
        s->addr = s->word;
    else if (s->phase == 4) {
        access_word(s, true, s->word);
        s->addr += 2;
        s->phase = 2;
    }
    return data;
}

static bool begin_frame(nds_camera *c)
{
    for (unsigned i = 0; i < 2; i++) {
        nds_sensor *s = &c->sensor[i];
        if ((s->reg[12] & 5) || !(s->reg[13] & 0x200) || s->mcu[0x2104] == 9)
            continue;
        bool capture = s->mcu[0x2104] == 7;
        unsigned width = get(s, capture ? 0x2707 : 0x2703) & ~1u;
        unsigned height = get(s, capture ? 0x2709 : 0x2705);
        if (!width || width > 640 || !height || height > 480)
            return false;
        c->width = width;
        c->mirror = get(s, capture ? 0x272D : 0x2717) & 1;
        c->first = 0;
        c->last = width - 2;
        c->rows = height;
        if (c->ctrl & 0x4000) {
            c->first = c->start & 0x3FE;
            c->last = c->end & 0x3FE;
            unsigned y = c->start >> 16, bottom = c->end >> 16;
            if (c->last < c->first || c->last >= width || bottom < y || bottom >= height)
                return false;
            c->rows = bottom + 1 - y;
        }
        return true;
    }
    return false;
}

/**
 * @brief One DMA request per group of scanlines. The virtual sensor runs at 30 frames per second.
 * coverage: nds/dsi camera.sensor.inner camera.sensor.outer camera.cnt.lines camera.cnt.irq camera.ndma camera.irq
 * coverage: nds/dsi ndma.start.arm9.camera irq.ie.camera camera.cnt.error camera.cnt.trim
 */
static void scan(rl_sched *sched, rl_event *event, uint64_t when)
{
    rl_nds *m = event->opaque;
    nds_camera *c = &m->dd.camera;
    if (!(c->ctrl & ENABLE))
        return;
    unsigned delay = FRAME;
    if ((m->dsi.clk9 & 0x104) == 0x104 && (c->module & 0x22) == 0x22 && (c->line || begin_frame(c))) {
        if (!c->line && (c->ctrl & 0x800))
            nds_irq_set(m, RL_NDS_ARM9, 1u << 25, when);
        if (c->words != c->pos)
            c->ctrl |= CTRL_ERROR;
        unsigned lines = (c->ctrl & 15u) + 1;
        if (lines > c->rows - c->line)
            lines = c->rows - c->line;
        c->words = lines * ((c->last - c->first) / 2 + 1);
        c->pos = 0;
        unsigned before = FRAME * c->line / c->rows;
        c->line += lines;
        delay = FRAME * c->line / c->rows - before;
        if (c->line == c->rows)
            c->line = 0;
        nds_ndma_start(m, RL_NDS_ARM9, 0xB, when);
    }
    rl_sched_post(sched, event, when + delay);
}

/**
 * coverage: nds/dsi camera.dat.yuv camera.dat.rgb camera.cnt.format camera.source.test camera.mirror
 * coverage: nds/registers arm9:0x04004200 arm9:0x04004202 arm9:0x04004204 arm9:0x04004210 arm9:0x04004214
 */
uint32_t nds_camera_read(rl_nds *m, uint32_t off, bool peek)
{
    nds_camera *c = &m->dd.camera;
    if (!(m->dsi.ext9 & EXT_CAMERA))
        return 0;
    if (off == 0x4200)
        return c->module | (uint32_t)c->ctrl << 16;
    if (off == 0x4210 || off == 0x4214)
        return off == 0x4210 ? c->start : c->end;
    if (off != 0x4204)
        return 0;
    if (c->pos == c->words) {
        if (!peek && (c->ctrl & ENABLE))
            c->ctrl |= CTRL_ERROR;
        return 0;
    }
    unsigned x = c->first + 2 * (c->pos % ((c->last - c->first) / 2 + 1));
    if (!peek)
        c->pos++;
    uint32_t out = 0;
    for (unsigned i = 0; i < 2; i++) {
        unsigned y = ((x + i >= c->width / 2) != c->mirror) ? 192 : 64;
        unsigned pixel = (c->ctrl & 0x2000) ? 0x8000 | (y >> 3) * 0x421 : 0x8000 | y;
        out |= pixel << (16 * i);
    }
    return out;
}

/**
 * coverage: nds/dsi camera.mcnt camera.cnt.enable camera.cnt.flush camera.writeprotect camera.trim.sofs camera.trim.eofs
 */
void nds_camera_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_camera *c = &m->dd.camera;
    if (!(m->dsi.ext9 & EXT_CAMERA))
        return;
    bool on = (c->ctrl & ENABLE) != 0;
    if (off == 0x4210 || off == 0x4214) {
        uint32_t *reg = off == 0x4210 ? &c->start : &c->end;
        if (!on)
            *reg = (*reg & ~mask) | (v & mask & 0x01FF03FE);
        return;
    }
    if (off != 0x4200)
        return;
    if (!on && (mask & 0xFF)) {
        if (!(v & 32))
            nds_camera_reset(m);
        c->module = (uint16_t)(v & 0x7F);
    }
    unsigned bits = (mask >> 16) & (on ? 0x8F00 : 0xEF0F);
    c->ctrl = (uint16_t)((c->ctrl & ~bits) | ((v >> 16) & bits));
    if (v & mask & (32u << 16)) {
        c->ctrl &= (uint16_t)~CTRL_ERROR;
        c->words = c->pos = 0;
    }
    if (on != ((c->ctrl & ENABLE) != 0)) {
        c->line = 0;
        if (m->sched) {
            if (on)
                rl_sched_cancel(m->sched, &c->event);
            else
                rl_sched_post(m->sched, &c->event, now + FRAME);
        }
    }
}
