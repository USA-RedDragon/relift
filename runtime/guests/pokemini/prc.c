/**
 * @file prc.c
 * @brief The Pokémon Mini program rendering chip. Relift's own code from the
 * pokemon-mini.net hardware documentation and pm-dev-docs PM_PRC; the
 * readable bits, the power-on count and the clock a stage starts at follow
 * PokeMini, checked by check/oracle/pokemini.
 */
#include "prc.h"

#include "timers.h"

#include <string.h>

const pm_prc_timing pm_prc_timing_exact = {.num = 55638u, .den = 65u, .stall_end = 0x03u, .stall_step = 1u};
const pm_prc_timing pm_prc_timing_pokemini = {
    .num = UINT64_C(16777216), .den = 19622u, .stall_end = 0x01u, .stall_step = 32u, .power_on_divider = 2u};

static const uint8_t dividers[8] = {3, 6, 9, 12, 2, 4, 6, 8};
static const uint8_t map_sizes[4][2] = {{12, 16}, {16, 12}, {24, 8}, {24, 16}};

enum { MAP = 0x1360u, SPRITES = 0x1300u, FB = 0x1000u, RAM_END = 0x2000u };

void pm_prc_reset(pm_prc *p, uint8_t *ram, pm_prc_read *read, void *read_opaque, pm_lcd *lcd, pm_prc_irq *irq,
                  void *opaque)
{
    memset(p, 0, sizeof *p);
    p->rate = 0x07u;
    p->map_w = map_sizes[0][0];
    p->map_h = map_sizes[0][1];
    p->kick = PM_NEVER;
    p->ram = ram;
    p->read = read;
    p->read_opaque = read_opaque;
    p->lcd = lcd;
    p->timing = &pm_prc_timing_exact;
    p->irq = irq;
    p->opaque = opaque;
}

int pm_prc_owns(uint8_t reg) { return reg >= 0x80u && reg <= 0x8Fu; }

static uint64_t at_count(const pm_prc *p, unsigned count)
{
    uint64_t parts = (uint64_t)(count - p->origin_count) * p->timing->num;
    return p->origin + (parts + p->timing->den - 1u) / p->timing->den;
}

static int selected(const pm_prc *p)
{
    unsigned divider = dividers[(p->rate >> 1) & 7u];
    if (!p->rate_written && p->timing->power_on_divider)
        divider = p->timing->power_on_divider;
    unsigned match = (divider - 1u) << 4;
    return (p->rate & 0xF0u) >= match;
}

static int render_mode(const pm_prc *p) { return (p->mode & 0x08u) && (p->mode & 0x06u); }

static int copy_mode(const pm_prc *p) { return (p->mode & 0x08u) != 0; }

static uint8_t rd(const pm_prc *p, uint32_t addr)
{
    if (addr >= FB && addr < RAM_END)
        return p->ram[addr - FB];
    return p->read(p->read_opaque, addr);
}

static uint8_t reverse8(uint8_t v)
{
    v = (uint8_t)((v & 0xF0u) >> 4 | (v & 0x0Fu) << 4);
    v = (uint8_t)((v & 0xCCu) >> 2 | (v & 0x33u) << 2);
    return (uint8_t)((v & 0xAAu) >> 1 | (v & 0x55u) << 1);
}

static void render_map(pm_prc *p)
{
    uint32_t base = (uint32_t)p->map_lo | (uint32_t)p->map_mid << 8 | (uint32_t)p->map_hi << 16;
    uint32_t out = 0, last = UINT32_MAX, top = 0, bottom = 0;
    for (unsigned row = 0; row < 8u; row++) {
        unsigned ty = row * 8u + p->map_py;
        for (unsigned x = 0; x < PM_LCD_WIDTH; x++) {
            unsigned tx = x + p->map_px;
            uint32_t at = MAP + (ty >> 3) * p->map_w + (tx >> 3);
            if (at != last) {
                top = base + (uint32_t)rd(p, at) * 8u;
                bottom = base + (uint32_t)rd(p, at + p->map_w) * 8u;
                last = at;
            }
            unsigned shift = ty & 7u;
            uint8_t data = (uint8_t)(rd(p, top + (tx & 7u)) >> shift | rd(p, bottom + (tx & 7u)) << (8u - shift));
            p->ram[out++] = (p->mode & 0x01u) ? (uint8_t)~data : data;
        }
    }
}

static uint8_t sprite_byte(const pm_prc *p, uint8_t cfg, uint32_t tile, unsigned col)
{
    uint32_t base = (uint32_t)p->spr_lo | (uint32_t)p->spr_mid << 8 | (uint32_t)p->spr_hi << 16;
    unsigned at = (cfg & 0x01u) ? 7u - col : col;
    uint8_t v = rd(p, base + tile * 8u + at);
    return (cfg & 0x02u) ? reverse8(v) : v;
}

static void draw8(pm_prc *p, uint8_t cfg, int x, int y, uint32_t draw, uint32_t mask)
{
    if (x < -7 || x >= (int)PM_LCD_WIDTH || y < -7 || y >= (int)PM_LCD_HEIGHT)
        return;
    unsigned shift = (unsigned)y & 7u;
    for (unsigned half = 0; half < 2u; half++) {
        int row = half ? (y + 8) / 8 : y / 8;
        if (half ? (y >= 56 || shift == 0u) : y < 0)
            continue;
        for (unsigned col = 0; col < 8u; col++) {
            int px = x + (int)col;
            if (px < 0 || px >= (int)PM_LCD_WIDTH)
                continue;
            uint8_t *v = &p->ram[(unsigned)row * PM_LCD_WIDTH + (unsigned)px];
            unsigned s = sprite_byte(p, cfg, draw, col);
            unsigned m = sprite_byte(p, cfg, mask, col);
            if (cfg & 0x04u)
                s = ~s & 0xFFu;
            unsigned paint = s & ~m & 0xFFu;
            if (half)
                *v = (uint8_t)((*v & ((m >> (8u - shift)) | (0xFFu << shift))) | paint >> (8u - shift));
            else
                *v = (uint8_t)((*v & ((m << shift) | (0xFFu >> (8u - shift)))) | paint << shift);
        }
    }
}

static void render_sprites(pm_prc *p)
{
    for (unsigned n = 24u; n-- > 0u;) {
        uint32_t at = SPRITES + n * 4u;
        uint8_t cfg = rd(p, at + 3u);
        if (!(cfg & 0x08u))
            continue;
        uint32_t tile = (uint32_t)rd(p, at + 2u) * 8u;
        int y = (int)(rd(p, at + 1u) & 0x7Fu) - 16;
        int x = (int)(rd(p, at) & 0x7Fu) - 16;
        int fx = (cfg & 0x01u) ? 8 : 0;
        int fy = (cfg & 0x02u) ? 8 : 0;
        draw8(p, cfg, x + fx, y + fy, tile + 2u, tile);
        draw8(p, cfg, x + fx, y + 8 - fy, tile + 3u, tile + 1u);
        draw8(p, cfg, x + 8 - fx, y + fy, tile + 6u, tile + 4u);
        draw8(p, cfg, x + 8 - fx, y + 8 - fy, tile + 7u, tile + 5u);
    }
}

void pm_prc_render(pm_prc *p)
{
    if (p->mode & 0x02u)
        render_map(p);
    if (p->mode & 0x04u)
        render_sprites(p);
}

static void stall(pm_prc *p, uint64_t t)
{
    if (t < p->stall_to)
        return;
    uint64_t end = at_count(p, PM_PRC_FRAME_END);
    uint64_t parts = (uint64_t)(p->timing->stall_end - 1u) * p->timing->num;
    p->stall_from = t;
    p->stalls++;
    p->stall_to = end + (parts + p->timing->den - 1u) / p->timing->den;
}

static void stage(pm_prc *p, uint64_t t)
{
    if (!selected(p))
        return;
    if (p->count == PM_PRC_RENDER_COUNT && !p->rendered && render_mode(p)) {
        pm_prc_render(p);
        p->rendered = 1;
        p->renders++;
        stall(p, t);
    }
    if (p->count == PM_PRC_COPY_COUNT && !p->copied && copy_mode(p)) {
        pm_lcd_copy(p->lcd, p->ram);
        p->copied = 1;
        p->copies++;
        stall(p, t);
        if (p->irq)
            p->irq(p->opaque, PM_PRC_IRQ_COPY, t);
    }
}

static void frame_end(pm_prc *p, uint64_t t)
{
    if (selected(p)) {
        p->rate &= 0x0Fu;
        if (p->irq)
            p->irq(p->opaque, PM_PRC_IRQ_FRAME, t);
    } else {
        p->rate = (uint8_t)(p->rate + 0x10u);
    }
    p->frames++;
    pm_lcd_refresh(p->lcd);
    if (p->frame)
        p->frame(p->frame_opaque, p->lcd->frame, t);
    p->origin = t;
    p->origin_count = 1u;
    p->count = 1u;
    p->rendered = 0;
    p->copied = 0;
}

void pm_prc_catch_up(pm_prc *p, uint64_t until)
{
    for (;;) {
        uint64_t next = at_count(p, p->count + 1u);
        if (p->kick < next) {
            if (p->kick > until)
                break;
            uint64_t t = p->kick;
            p->kick = PM_NEVER;
            stage(p, t);
            continue;
        }
        if (next > until)
            break;
        if (p->kick == next)
            p->kick = PM_NEVER;
        if (p->count + 1u >= PM_PRC_FRAME_END) {
            frame_end(p, next);
        } else {
            p->count++;
            stage(p, next);
        }
    }
    if (until > p->now)
        p->now = until;
}

uint64_t pm_prc_next_event(const pm_prc *p)
{
    uint64_t next = at_count(p, p->count < PM_PRC_COPY_COUNT ? PM_PRC_COPY_COUNT : PM_PRC_FRAME_END);
    return p->kick < next ? p->kick : next;
}

uint8_t pm_prc_peek(const pm_prc *p, uint8_t reg)
{
    switch (reg) {
    case 0x80u:
        return p->mode;
    case 0x81u:
        return p->rate;
    case 0x82u:
        return p->map_lo;
    case 0x83u:
        return p->map_mid;
    case 0x84u:
        return p->map_hi;
    case 0x85u:
        return p->scroll_y;
    case 0x86u:
        return p->scroll_x;
    case 0x87u:
        return p->spr_lo;
    case 0x88u:
        return p->spr_mid;
    case 0x89u:
        return p->spr_hi;
    case 0x8Au:
        return p->count;
    default:
        return 0;
    }
}

uint8_t pm_prc_read_reg(pm_prc *p, uint64_t now, uint8_t reg)
{
    pm_prc_catch_up(p, now);
    return pm_prc_peek(p, reg);
}

static int pending(const pm_prc *p)
{
    if (!selected(p))
        return 0;
    if (p->count == PM_PRC_RENDER_COUNT && !p->rendered && render_mode(p))
        return 1;
    return p->count == PM_PRC_COPY_COUNT && !p->copied && copy_mode(p);
}

void pm_prc_write(pm_prc *p, uint64_t now, uint8_t reg, uint8_t value)
{
    pm_prc_catch_up(p, now);
    switch (reg) {
    case 0x80u:
        p->mode = value & 0x3Fu;
        p->map_w = map_sizes[(value >> 4) & 3u][0];
        p->map_h = map_sizes[(value >> 4) & 3u][1];
        break;
    case 0x81u:
        p->rate_written = 1;
        if ((p->rate ^ value) & 0x0Eu)
            p->rate = value & 0x0Fu;
        else
            p->rate = (uint8_t)((p->rate & 0xF0u) | (value & 0x0Fu));
        break;
    case 0x82u:
        p->map_lo = value & 0xF8u;
        return;
    case 0x83u:
        p->map_mid = value;
        return;
    case 0x84u:
        p->map_hi = value & 0x1Fu;
        return;
    case 0x85u:
        p->scroll_y = value & 0x7Fu;
        if ((int)p->scroll_y <= (int)p->map_h * 8 - (int)PM_LCD_HEIGHT)
            p->map_py = p->scroll_y;
        return;
    case 0x86u:
        p->scroll_x = value & 0x7Fu;
        if ((int)p->scroll_x <= (int)p->map_w * 8 - (int)PM_LCD_WIDTH)
            p->map_px = p->scroll_x;
        return;
    case 0x87u:
        p->spr_lo = value & 0xC0u;
        return;
    case 0x88u:
        p->spr_mid = value;
        return;
    case 0x89u:
        p->spr_hi = value & 0x1Fu;
        return;
    default:
        return;
    }
    if (pending(p) && now + 1u < p->kick)
        p->kick = now + 1u;
}

uint64_t pm_prc_stall_end(pm_prc *p, uint64_t now)
{
    pm_prc_catch_up(p, now);
    if (now < p->stall_from || now >= p->stall_to)
        return now;
    uint64_t step = p->timing->stall_step;
    return now + (p->stall_to - now + step - 1u) / step * step;
}
