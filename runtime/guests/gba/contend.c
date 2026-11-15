/**
 * @file contend.c
 * @brief LCD memory reservations for CPU and DMA accesses.
 *
 * Project each bank to the requested slot. Preserve the shared text bus,
 * affine origins and the OBJ words actually fetched between accesses.
 * No per-clock scheduler events.
 */
#include "gba_int.h"

#include <string.h>

enum { LINE = 1232, ROWS = 228, START = 40, OAM_READ = 1, TILE_READ = 2 };

void gba_contend_reset(rl_gba *g)
{
    g->ct = (gba_contend){.sample = START, .io = {[33] = 1, [39] = 1, [49] = 1, [55] = 1}, .reload = 15};
}

void gba_contend_resync(rl_gba *g)
{
    uint64_t now = gba_now(g);
    unsigned pos = (unsigned)gba_lcd_pos(g, now);
    unsigned dot = pos % LINE;
    gba_contend fresh = {.obj_time = now, .sample = now + (START + LINE - dot) % LINE};

    memcpy(fresh.io, g->ct.io, sizeof(fresh.io));
    fresh.reload = 15;
    fresh.short_scan = (fresh.io[0] & 32) != 0;
    g->ct = fresh;
}

/* At time 40 the slot just completed is 39. Early groups of that line
 * continue using the previous decision, even if their data beats are late. */
static void sample_layers(gba_contend *c, uint64_t now)
{
    if (now < c->sample)
        return;
    uint64_t n = 1 + (now - c->sample) / LINE;
    c->sample += n * LINE;
    c->short_scan = (c->io[0] & 32) != 0;
    uint8_t layers = c->io[1] & 15;
    unsigned blank = c->io[0] >> 7;
    if (n >= 4) {
        c->blank = blank ? 15 : 0;
        c->early = c->active = c->older = c->recent = layers;
        return;
    }
    while (n--) {
        c->blank = ((c->blank << 1) | blank) & 15;
        c->early = c->active;
        c->active = c->older;
        c->older = c->recent;
        c->recent = layers;
    }
}

/* Screen blocks are consecutive 32x32 tile pages, not a wrapping bank.
 * A missing map decodes the halfword held on the shared BG bus. */
static bool screen(rl_gba *g, unsigned i, unsigned line, unsigned ordinal, bool load, bool blank)
{
    gba_contend *c = &g->ct;
    unsigned layout = c->io[9 + 2 * i];
    const uint8_t *scroll = c->io + 16 + 4 * i;
    unsigned x = (scroll[0] + 256u * scroll[1]) / 8 + ordinal;
    unsigned control = c->io[8 + 2 * i];
    unsigned row = line + scroll[2] + 256u * scroll[3];
    if (control & 64)
        row -= c->bg_hold;
    unsigned y = row / 8;
    unsigned page = layout & 31;
    if ((layout & 64) && (x & 32))
        ++page;
    if ((layout & 128) && (y & 32))
        page += (layout & 64) ? 2 : 1;
    if (!blank && page < 32) {
        unsigned addr = 2048 * page + 64 * (y & 31) + 2 * (x & 31);
        c->bus = g->vram[addr] + 256 * g->vram[addr + 1];
    }
    if (!load)
        return page < 32;
    unsigned bytes = control & 128 ? 8 : 4;
    /* A blanked map starts a group with entry zero, not open bus. */
    unsigned entry = blank ? 0 : c->bus;
    unsigned offset = (row & 7) ^ (entry & 2048 ? 7 : 0);
    c->character[i] = (control & 12) * 4096 + ((entry & 1023) * 8 + offset) * bytes;
    c->step[i] = entry & 1024 ? -2 : 2;
    if (c->step[i] < 0)
        c->character[i] += bytes - 2;
    c->pending[i] = 2 * bytes;
    return page < 32;
}

/* The bus is shared by all layers. Preserve an aligned halfword even on
 * a byte fetch so an invalid text map can decode the last driven value. */
static void drive(rl_gba *g, unsigned addr)
{
    addr &= ~1u;
    g->ct.bus = g->vram[addr] + 256 * g->vram[addr + 1];
}

static bool text(rl_gba *g, unsigned i, unsigned line, unsigned t, bool blank)
{
    gba_contend *c = &g->ct;
    unsigned first = 31 - 4 * (c->io[16 + 4 * i] & 7) + i;
    bool map = t >= first && t <= 1005 && (t - first) % 32 == 0;
    bool read = false;
    /* The old word can be due on the same cycle as a new map. In
     * particular, an invalid map doesn't erase that reservation. */
    if (c->pending[i]) {
        if (c->pending[i] % 4 == 0) {
            unsigned addr = c->character[i];
            if (!blank && addr < 65536) {
                drive(g, addr);
                read = true;
            }
            c->character[i] += c->step[i];
        }
        unsigned stride = c->io[8 + 2 * i] & 128 ? 2 : 1;
        c->pending[i] = c->pending[i] > stride ? c->pending[i] - stride : 0;
    }
    if (map)
        read |= screen(g, i, line, (t - first) / 32, t != 1003 + i, blank);
    return read;
}

static int coefficient(const uint8_t *p)
{
    return p[0] + 256 * ((int)(p[1] ^ 128) - 128);
}

/* A change after the last pixel still selects whether the previous line
 * contributes its PB/PD step. Reference writes override that step. */
static void affine_row(gba_contend *c, unsigned y)
{
    unsigned mode = c->io[0] & 7;
    for (unsigned bg = 0; bg < 2; ++bg) {
        bool used = bg ? mode == 2 : mode >= 1 && mode <= 5;
        bool advance = used && (c->active & c->io[1] & (4u << bg));
        bool mosaic = (c->io[12 + 2 * bg] & 64) != 0;
        unsigned rows = mosaic ? (c->bg_hold ? 0 : 1 + (c->io[76] >> 4)) : 1;
        for (unsigned axis = 0; axis < 2; ++axis) {
            unsigned i = 2 * bg + axis;
            const uint8_t *p = c->io + 40 + 16 * bg + 4 * axis;
            if (!y || (c->reload & (1u << i)))
                c->origin[i] = p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
            else if (advance)
                c->origin[i] += rows * coefficient(p - 6);
            c->pixel[i] = c->origin[i];
        }
    }
    c->reload = 0;
}

/* Both bitmap pixels and affine maps consume the shared transformed
 * position. Only the map selects the subsequent affine character beat. */
static bool transformed(rl_gba *g, unsigned bg, unsigned mode, bool data, bool blank)
{
    gba_contend *c = &g->ct;
    if (data) {
        if (!blank)
            drive(g, c->tile_addr[bg]);
        return true;
    }
    uint32_t *pixel = c->pixel + 2 * bg;
    unsigned x = pixel[0] >> 8, y = pixel[1] >> 8;
    pixel[0] += coefficient(c->io + 32 + 16 * bg);
    pixel[1] += coefficient(c->io + 36 + 16 * bg);
    if (mode <= 2) {
        unsigned layout = c->io[13 + 2 * bg];
        unsigned width = 16u << (layout >> 6);
        /* Without overflow wrapping, offscreen coordinates still drive
         * a linear screen address. Only the final bank address wraps. */
        unsigned col = x >> 3, row = y >> 3;
        if (layout & 32) {
            col &= width - 1;
            row &= width - 1;
        }
        unsigned map = (2048 * (layout & 31) + row * width + col) & 65535;
        unsigned tile = 0;
        if (!blank) {
            drive(g, map);
            tile = g->vram[map];
        }
        unsigned base = (c->io[12 + 2 * bg] & 12) * 4096;
        c->tile_addr[bg] = base + 64 * tile + 8 * (y & 7) + (x & 7);
        return true;
    }
    unsigned addr = (x + y * (mode == 5 ? 160 : 240)) * (mode == 4 ? 1 : 2);
    if (mode != 3 && (c->io[0] & 16))
        addr += 0xa000;
    addr &= 0x1ffff;
    if (addr >= 0x14000)
        return false;
    if (!blank)
        drive(g, addr);
    return true;
}

static bool background(rl_gba *g, uint64_t now, unsigned pos)
{
    gba_contend *c = &g->ct;
    unsigned d = pos % LINE;
    uint64_t elapsed = now - c->write_time;
    unsigned start = elapsed > d ? 0 : d + 1 - (unsigned)elapsed;
    if (!start)
        memset(c->pending, 0, sizeof(c->pending));
    unsigned mode = c->io[0] & 7;
    if (pos / LINE >= 160 || d < 3 || mode > 5 || !(c->io[1] & 15))
        return false;
    /* Walk only the unobserved part of this row. Skipped fetches can
     * still supply the bus value for the next invalid screen map. */
    bool read = false;
    for (unsigned t = start; t <= d; ++t) {
        /* The dot-40 sample first affects slot 39. A sparse checkpoint
         * can span it: use the preceding delayed sample for earlier slots.
         * Blank stops bus drives, not the progress of a character group. */
        bool blank = (c->io[0] & 128) || (c->blank & (t < 39 && d >= 39 ? 8 : 4));
        unsigned i = (t + 1) & 3;
        unsigned layers = c->io[1] & (t < 39 + i && d >= 39 ? c->early : c->active);
        if ((mode == 0 || (mode == 1 && i < 2)) && (layers & (1u << i))) {
            /* Inactive groups pause, including during HBlank. */
            read = text(g, i, pos / LINE, t, blank) && t == d;
        } else if (mode && mode <= 2 && t >= 31 && t <= 1005) {
            unsigned bg = i < 2;
            if ((!bg || mode == 2) && (layers & (4u << bg)))
                read = transformed(g, bg, mode, i & 1, blank) && t == d;
        } else if (mode >= 3 && i == 3 && t >= 34 && t <= 1002 && (layers & 4)) {
            read = transformed(g, 0, mode, false, blank) && t == d;
        }
    }
    return read;
}

static bool checkpoint(rl_gba *g, uint64_t now, unsigned pos)
{
    gba_contend *c = &g->ct;
    if (now != c->write_time) {
        sample_layers(c, now);
        c->old_control = c->io[0];
        c->old_bg = background(g, now, pos) && !(c->blank & 4) && !(c->io[0] & 128);
        c->write_time = now;
    }
    return c->old_bg;
}

/* Units below are enabled two-clock opportunities. A descriptor and the
 * previous texture may run in parallel. Its extra attribute reads cannot
 * begin until the last opportunity occupied by that texture. */
static void issue(gba_obj_scan *s, const uint8_t *oam, unsigned y, unsigned row_delay)
{
    const uint8_t *entry = oam + 8 * s->index;
    static const uint8_t extent[4][4][2] = {
        {{8, 8}, {16, 16}, {32, 32}, {64, 64}},
        {{16, 8}, {32, 8}, {32, 16}, {64, 32}},
        {{8, 16}, {8, 32}, {16, 32}, {32, 64}},
        {{8, 8}, {8, 8}, {8, 8}, {8, 8}},
    };
    s->index++;
    /* A miss leaves no queued transfer. In that case this descriptor
     * can coincide with the very last beat of the current transfer. */
    if (s->queued.first) {
        s->current = s->queued;
        s->queued = (gba_obj_burst){0};
    }
    s->next++;
    if (s->next < s->current.last)
        s->next = s->current.last;
    s->fetch = s->extra = s->next;

    unsigned kind = entry[1] & 3;
    if (kind == 2 || (entry[1] & 12) == 12)
        return;
    const uint8_t *size = extent[entry[1] >> 6][entry[3] >> 6];
    unsigned scale = kind == 3 ? 2 : 1;
    if ((uint8_t)(y - entry[0]) >= size[1] * scale)
        return;
    int x = entry[2] - 256 * (entry[3] & 1);
    int width = (int)(size[0] * scale) + (x < 0 ? x : 0);
    if (x >= 240 || width <= 0)
        return;

    bool affine = kind & 1;
    s->next += affine ? 5 : 1;
    unsigned length = affine ? (unsigned)width : (unsigned)(width + 1) / 2;
    unsigned first = s->next + affine;
    gba_obj_burst *b = &s->queued;
    b->first = first;
    b->last = first + length - 1;
    b->units = (entry[1] & 32) ? 2 : 1;
    b->right = 256 * size[0];
    b->bottom = 256 * size[1];
    b->affine = affine;
    /* Subtract the held distance from the wrapped, nominal sprite row.
     * A group beginning above the sprite samples its top, not row 255. */
    int row = (uint8_t)(y - entry[0]);
    /* Window objects use their nominal row even with mosaic enabled. */
    if ((entry[1] & 16) && (entry[1] & 12) != 8) {
        row -= (int)row_delay;
        if (row < 0)
            row = 0;
    }
    if (affine) {
        s->matrix = 32 * ((entry[3] >> 1) & 31) + 6;
        s->dx = (int)(size[0] * scale / 2) - width;
        s->dy = row - (int)(size[1] * scale / 2);
        b->u = b->right / 2;
        b->v = b->bottom / 2;
    } else {
        /* One ordinary beat addresses a pair even after odd left clipping. */
        int pair = (size[0] - width) & ~1;
        bool flip = (entry[3] & 16) != 0;
        b->u = 256 * (flip ? size[0] - 1 - pair : pair);
        b->du = flip ? -512 : 512;
        b->v = 256 * ((entry[3] & 32) ? size[1] - 1 - row : row);
    }
}

/* Every extra OAM slot sees its own halfword, even when a previous
 * transfer delayed the start of the attribute sequence. */
static void attributes(gba_obj_scan *s, const uint8_t *oam, unsigned slot)
{
    gba_obj_burst *b = &s->queued;
    while (s->fetch < s->next && s->fetch <= slot) {
        unsigned part = s->fetch++ - s->extra;
        if (!part) {
            const uint8_t *tile = oam + 8 * s->index - 4;
            b->tile = tile[0] + 256 * (tile[1] & 3);
        } else {
            int value = coefficient(oam + s->matrix + 8 * (part - 1));
            if (part == 1)
                b->du = value;
            if (part == 3)
                b->dv = value;
            int *axis = part <= 2 ? &b->u : &b->v;
            *axis += value * (part & 1 ? s->dx : s->dy);
        }
    }
}

static bool texture(const gba_obj_burst *b, unsigned slot, unsigned control)
{
    if (slot < b->first || slot > b->last)
        return false;
    bool bitmap = (control & 7) >= 3;
    if (!b->affine && !bitmap)
        return true;
    int col = (int)(slot - b->first);
    int u = b->u + b->du * col, v = b->v + b->dv * col;
    if (u < 0 || u >= b->right || v < 0 || v >= b->bottom)
        return false;
    if (!bitmap)
        return true;
    /* In 2D, horizontal tile offsets wrap within a 32-unit row and
     * therefore cannot change which half of tile memory is addressed. */
    unsigned row = (unsigned)v >> 11;
    unsigned offset = row * 32;
    if (control & 64)
        offset = (row * ((unsigned)b->right >> 11) + ((unsigned)u >> 11)) * b->units;
    /* Wrap the tile first. The lower half of a linear 8bpp tile can
     * reach unit 1024 without wrapping a second time. */
    unsigned unit = (b->tile + offset) & 1023;
    if ((control & 64) && b->units == 2)
        unit += ((unsigned)v >> 10) & 1;
    return unit >= 512;
}

static unsigned objects(rl_gba *g, uint64_t now, unsigned line, unsigned d)
{
    gba_contend *c = &g->ct;
    if (now == c->obj_time)
        return c->obj_use;
    uint64_t delta = now - c->obj_time;
    c->obj_time = now;
    c->obj_use = 0;
    unsigned phase = (d + LINE - START) % LINE;
    unsigned y = (line + (d >= START)) % ROWS;
    gba_obj_scan *s = &c->scan;
    if (!s->next || delta > phase) {
        *s = (gba_obj_scan){.next = 1, .fetch = 1};
        delta = phase + 1;
    }
    if (y >= 160 || !(c->io[1] & 16))
        return 0;
    sample_layers(c, now);
    unsigned limit = c->short_scan ? 1002 - START : LINE - 2;
    unsigned end = phase > limit ? limit : phase;
    unsigned begin = phase + 1 - (unsigned)delta;
    if (begin > end)
        return 0;
    s->elapsed += end / 2 + 1 - (begin + 1) / 2;
    unsigned slot = s->elapsed;
    bool descriptor = false;
    unsigned row_delay = d < START ? c->tail_phase : c->mosaic_phase;
    attributes(s, g->oam, slot);
    while (s->index < 128 && s->next <= slot) {
        descriptor = s->next == slot;
        issue(s, g->oam, y, row_delay);
        attributes(s, g->oam, slot);
    }
    if ((d & 1) || phase > limit)
        return 0;
    if (descriptor || (slot >= s->extra && slot < s->next))
        c->obj_use |= OAM_READ;
    if (texture(&s->current, slot, c->io[0]) || texture(&s->queued, slot, c->io[0]))
        c->obj_use |= TILE_READ;
    return c->obj_use;
}

static void observe_line(gba_contend *c, uint64_t now, unsigned y, unsigned d)
{
    /* The early tail establishes the previous row before the next scan.
     * After a gap a late probe misses that transition; revisiting the
     * same LCD line in another frame does not advance it either. */
    if (now > c->next_line) {
        uint64_t start = now - 1 - d;
        bool early = d + 1 < START;
        sample_layers(c, now - 1);
        c->tail_phase = c->mosaic_phase;
        /* A short scan freezes even a nonzero count through VBlank. */
        if (y == 159 && !c->short_scan)
            c->mosaic_phase = 0;
        c->tick_obj = y < 159 && !c->short_scan &&
                      (!c->next_line ? early : y != c->mosaic_line && (start == c->next_line || early));
        if (!c->next_line || !y || c->bg_hold == (c->io[0x4c] >> 4))
            c->bg_hold = 0;
        else
            c->bg_hold = (c->bg_hold + 1) & 15;
        affine_row(c, y);
        c->mosaic_line = y;
        c->next_line = start + LINE;
    }
}

void gba_contend_reg(rl_gba *g, uint32_t addr, uint8_t v, uint64_t now)
{
    gba_contend *c = &g->ct;
    unsigned off = addr - 0x04000000u;
    bool ref = (off >= 40 && off < 48) || (off >= 56 && off < 64);
    if (off >= sizeof(c->io) || (c->io[off] == v && !ref))
        return;
    if (off < 2 || off == 0x4d || off == 0x4c || (off >= 8 && off < 64)) {
        unsigned pos = now ? (unsigned)gba_lcd_pos(g, now - 1) : 0;
        checkpoint(g, now, pos);
        /* Blank is sampled on the first palette opportunity of a pixel. */
        if (!off && now && (pos & 2) && c->palette_second < now) {
            c->palette_second = now + 4 - (pos & 3);
            c->pair_blank = (c->io[0] & 128) != 0;
        }
        if (off == 1 && !(c->io[1] & 16) && (v & 16) && now == c->obj_time && !c->scan.next)
            c->scan.fetch = c->scan.next = 1;
        if (off < 2 || off == 0x4d)
            objects(g, now, pos / LINE, pos % LINE);
    }
    /* The row origin and mosaic counter precede a write at dot zero. */
    if (now && (off < 2 || off == 0x4c || off == 12 || off == 14 || (off >= 32 && off < 64))) {
        unsigned pos = (unsigned)gba_lcd_pos(g, now);
        observe_line(c, now + 1, pos / LINE, pos % LINE);
    }
    if (ref)
        c->reload |= 1u << ((off >= 56 ? 2 : 0) + (off & 4) / 4);
    c->io[off] = v;
}

bool gba_contend_busy(rl_gba *g, uint32_t addr, uint64_t now)
{
    if (!now)
        return false;
    gba_contend *c = &g->ct;
    unsigned pos = (unsigned)gba_lcd_pos(g, now - 1);
    unsigned y = pos / LINE, d = pos % LINE;
    observe_line(c, now, y, d);
    /* The long scan tail clocks the OBJ counter once. A dot-zero
     * MOSAIC write precedes this tick, unlike the BG row latch. */
    if (c->tick_obj) {
        c->tick_obj = false;
        c->mosaic_phase = c->mosaic_phase == (c->io[0x4d] >> 4) ? 0 : (c->mosaic_phase + 1) & 15;
    }
    unsigned control = now == c->write_time ? c->old_control : c->io[0];
    switch (addr >> 24) {
    case 5: {
        bool blank = now == c->palette_second ? c->pair_blank : (control & 128) != 0;
        if (y >= 160 || blank || (d & 1) || d < 46 || d > 1004)
            return false;
        sample_layers(c, now);
        if (c->blank & 4)
            return false;
        gba_ppu_sync(g, now);
        unsigned x = (d - 46) / 4;
        unsigned use = g->ppu.pram_y == y ? g->ppu.pram_use[x] : 1;
        return (use & ((d & 2) ? 1 : 2)) != 0;
    }
    case 6:
        if ((addr & 0x1ffff) >= ((control & 7) >= 3 ? 0x14000u : 0x10000u))
            return (objects(g, now, y, d) & TILE_READ) != 0;
        if (y >= 160)
            return false;
        return checkpoint(g, now, pos);
    case 7:
        return (objects(g, now, y, d) & OAM_READ) != 0;
    default:
        return false;
    }
}