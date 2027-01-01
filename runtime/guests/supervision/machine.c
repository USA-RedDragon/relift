/**
 * @file machine.c
 * @brief The Supervision machine (machine.h). Relift's own code from the
 * public hardware notes.
 */
#include "machine.h"
#include <relift/settings.h>

#include <string.h>

uint32_t sv_bank_index(const sv_machine *m, uint8_t b) { return (uint32_t)(b & 7u) % m->banks; }

static uint8_t rom_byte(const sv_machine *m, uint32_t bank, uint32_t off)
{
    size_t i = (size_t)bank * SV_BANK_SIZE + off;
    return m->rom[i % m->rom_len];
}

static void fill_bank(sv_machine *m, uint16_t base, uint32_t bank)
{
    for (uint32_t i = 0; i < SV_BANK_SIZE; i++)
        m->mem[base + i] = rom_byte(m, bank, i);
}

static uint8_t sound_fetch(void *opaque, uint16_t addr, uint8_t bank)
{
    sv_machine *m = opaque;
    if (addr >= 0x8000u && addr < 0xC000u)
        return rom_byte(m, sv_bank_index(m, bank), addr - 0x8000u);
    if (addr >= SV_VRAM_BASE && addr < SV_VRAM_BASE + SV_VRAM_SIZE)
        return 0;
    return m->mem[addr];
}

int sv_init(sv_machine *m, uint8_t *mem, const uint8_t *rom, size_t rom_len, uint32_t audio_rate)
{
    if (!mem || !rom || !rom_len || rom_len > 8u * SV_BANK_SIZE)
        return -1;
    memset(m, 0, sizeof *m);
    m->mem = mem;
    m->rom = rom;
    m->rom_len = rom_len;
    m->banks = (uint32_t)((rom_len + SV_BANK_SIZE - 1u) / SV_BANK_SIZE);
    memset(mem, 0, 0x8000);
    fill_bank(m, 0x8000, 0);
    fill_bank(m, 0xC000, m->banks - 1u);
    m->lcd.x_size = 0xA0;
    m->lcd.y_size = 0xA0;
    m->pad = 0xFF;
    m->link_ddr = 0x0F;
    m->link_in = 0x0F;
    m->nmi_next = SV_NMI_PERIOD;
    sv_sound_init(&m->snd, audio_rate, sound_fetch, m);
    return 0;
}

static uint32_t lcd_slots(const sv_lcd *l) { return (uint32_t)(l->x_size >> 2) + 1u; }

static uint32_t lcd_lines(const sv_lcd *l) { return l->y_size ? l->y_size : 256u; }

uint64_t sv_field_clocks(const sv_machine *m)
{
    return (uint64_t)lcd_slots(&m->lcd) * SV_SLOT_CLOCKS * lcd_lines(&m->lcd);
}

static void field_start(sv_lcd *l)
{
    uint32_t s = ((uint32_t)l->y_scroll * 0x30u + (uint32_t)(l->x_scroll >> 2)) & 0x1FFFu;
    l->vstart = (uint16_t)(s >= 0x1FE0u ? s & 0x1Fu : s);
}

/**
 * @brief A display choice, not an accuracy correction. The original unit
 * shows software wipes, softened by its slow LCD. Keep both bits from the
 * later fetch and briefly cover repeated broad clears with the erased byte.
 * Never write back to the bus, either raw field or the completed picture.
 */
static void panel_reset(sv_panel *p)
{
    if (!p)
        return;
    memset(p->until, 0, sizeof p->until);
    memset(p->restored, 0, sizeof p->restored);
    p->run = 0;
    p->redrawn = 0;
    p->trained = 0;
    p->first_until = 0;
    p->discard = true;
}

/** @brief Only bytes actually redrawn after a recent sweep can be held. */
static bool panel_recent(const sv_panel *p, uint16_t a, uint64_t now)
{
    return p->restored[a] && now - p->restored[a] < SV_CLOCK_HZ * 3u / 10u;
}

enum { FIRST_SAVED = 0x100, FIRST_REPEATED = 0x200, FIRST_PAINTED = 0x400 };

/**
 * @brief A second pass over a row's worth of the same cells can establish
 * a repeated wipe within a single burst. Only count distinct overlaps and
 * require both a panel-wide sweep and as much ink as the usual detector.
 * A local moving object can also erase many cells twice. Keep whole cells,
 * including their zero dots, until the region is repainted: publishing the
 * first nonzero write of a partially drawn cell can leave a vertical seam.
 */
static void panel_first(sv_panel *p, uint16_t a, uint8_t old, uint64_t limit)
{
    uint16_t cell = p->first[a];
    if (!cell) {
        p->first[a] = FIRST_SAVED | old;
        p->covered += old != 0;
        unsigned column = a % 0x30u;
        if (!p->columns[column]) {
            p->columns[column] = true;
            p->width++;
        }
    } else if (!(cell & FIRST_REPEATED)) {
        p->first[a] |= FIRST_REPEATED;
        p->overlap++;
    }
    if (!p->first_until && p->overlap >= SV_LCD_W / 4u && p->covered >= SV_LCD_W * SV_LCD_H / 64u) {
        p->first_until = p->start + limit;
        p->progress = UINT32_MAX;
        p->painted = 0;
    }
}

/**
 * @brief Overlapping rows of one sweep can clear a byte twice. A later
 * sweep cannot extend the hold. The 64 ms limit covers a measured 62.5 ms
 * clear and redraw, not a whole update interval.
 */
static void panel_mark(sv_panel *p, uint16_t a, uint8_t old, uint64_t now)
{
    const uint64_t limit = SV_CLOCK_HZ / 1000u * 64u;
    if (p->run >= sizeof p->pending / sizeof p->pending[0] && p->start >= p->trained)
        panel_first(p, a, old, limit);
    if (p->until[a] <= p->start || p->until[a] >= p->start + limit)
        p->until[a] = now + limit;
}

/**
 * @brief Learn a sweep after 256 zero stores with at least three quarters
 * adjacent. Require a nonzero redraw covering a sixteenth of the screen
 * in byte cells: long runs of already-empty background around a sprite
 * don't establish scenery. A repeat can qualify after two VRAM rows if
 * one visible row's worth of addresses has been restored recently.
 */
static void panel_store(sv_panel *p, uint16_t a, uint8_t old, uint8_t v, uint64_t now)
{
    const uint32_t large = sizeof p->pending / sizeof p->pending[0];
    const uint32_t cut = SV_LCD_W * SV_LCD_H / 8u;
    const uint32_t early = 2u * 0x30u;
    if (v) {
        p->run = 0;
        if (now < p->until[a]) {
            if (p->first_until && p->first[a] && !(p->first[a] & FIRST_PAINTED)) {
                p->first[a] |= FIRST_PAINTED;
                p->painted++;
            }
            p->restored[a] = now;
            if (++p->redrawn == SV_LCD_W * SV_LCD_H / 64u)
                p->trained = now + SV_CLOCK_HZ * 3u / 10u;
        }
        p->until[a] = 0;
        return;
    }
    if (now - p->last > 2048u || now - p->start >= SV_CLOCK_HZ / 100u)
        p->run = 0;
    p->last = now;
    if (p->run >= cut)
        return;
    if (!p->run) {
        p->start = now;
        p->adjacent = 0;
        p->repeats = 0;
    } else if (a == p->previous + 1u || a + 1u == p->previous) {
        p->adjacent++;
    }
    p->previous = a;
    if (now >= p->until[a])
        p->erased[a] = old;
    if (p->run < large) {
        p->pending[p->run] = a;
        p->before[p->run] = old;
    }
    if (++p->run == cut) {
        panel_reset(p);
        p->run = cut;
        return;
    }
    if (panel_recent(p, a, now))
        p->repeats++;
    if (p->run == large) {
        if (p->first_until)
            p->discard = true;
        p->first_until = 0;
        if (p->start >= p->trained) {
            memset(p->first, 0, sizeof p->first);
            memset(p->columns, 0, sizeof p->columns);
            p->width = 0;
            p->covered = 0;
            p->overlap = 0;
        }
    }
    if (p->adjacent < p->run * 3u / 4u)
        return;
    if (p->run == large)
        p->redrawn = 0;
    bool repeat = p->repeats >= SV_LCD_W / 4u;
    if (p->run == large || (p->run == early && repeat)) {
        for (uint32_t i = 0; i < p->run; i++)
            panel_mark(p, p->pending[i], p->before[i], now);
    } else if (p->run > large || (p->run > early && repeat)) {
        panel_mark(p, a, old, now);
    }
}

/**
 * @brief Check the width at presentation, not midway through a sweep.
 * Publish the later scan as soon as the wiped region has regained
 * its ink coverage, an entire picture passes without redraw progress, or
 * the original wipe deadline expires. None of these extends the deadline.
 */
static void panel_finish(sv_panel *p, uint64_t now)
{
    if (!p->lit || p->changed > SV_LCD_W * SV_LCD_H / 3u)
        panel_reset(p);
    if (p->first_until) {
        if (p->width < SV_LCD_W / 4u || now >= p->first_until || p->painted >= p->covered ||
            p->painted == p->progress) {
            p->first_until = 0;
            p->discard = true;
        }
        p->progress = p->painted;
    }
    if (p->discard)
        memcpy(p->adjusted, p->scan, sizeof p->scan);
    memcpy(p->shown, p->adjusted, sizeof p->shown);
    p->changed = 0;
    p->lit = 0;
    p->discard = false;
}

static uint8_t lcd_fetch(sv_machine *m)
{
    sv_lcd *l = &m->lcd;
    uint8_t v = l->on ? m->mem[SV_VRAM_BASE + l->vtemp] : 0u;
    if (m->panel && l->field) {
        sv_panel *p = m->panel;
        uint16_t a = l->vtemp;
        p->old = l->next < p->trained && l->next < p->until[a] && panel_recent(p, a, l->next)
                     ? p->erased[a]
                     : v;
        if (p->first_until && p->first[a])
            p->old = (uint8_t)p->first[a];
    }
    l->vtemp = (uint16_t)((l->vtemp + 1u) & 0x1FFFu);
    if (l->vtemp == 0x1FE0u) {
        l->vtemp = (uint16_t)((l->vtemp + 0x40u) & 0x1FFFu);
        l->quirk = true;
    }
    return v;
}

static void line_end(sv_lcd *l)
{
    uint32_t s = (uint32_t)l->vstart + (l->x_size >= 0xC4u ? 0x70u : 0x30u);
    if (l->quirk)
        s = (s + 0x40u) & 0x1FFFu;
    else if (s >= 0x1FB0u + (uint32_t)(l->x_size >> 2))
        s &= 0x1Fu;
    l->vstart = (uint16_t)(s & 0x1FFFu);
}

static void lcd_slot(sv_machine *m)
{
    sv_lcd *l = &m->lcd;
    if (l->line == 0 && l->slot == 0) {
        if (!l->field) {
            l->on = m->sys & SV_SYS_DISPLAY;
            l->blank = false;
        }
        field_start(l);
    }
    if (l->slot == 0) {
        l->vtemp = l->vstart;
        l->fine = l->x_scroll & 3u;
        l->quirk = false;
        l->old = lcd_fetch(m);
    } else {
        sv_panel *p = l->field ? m->panel : NULL;
        uint8_t old = p ? p->old : 0;
        uint8_t cur = lcd_fetch(m);
        uint8_t adjusted = p ? (uint8_t)((p->old << 8 | old) >> (l->fine << 1)) : 0;
        uint16_t pix = (uint16_t)(cur << 8 | l->old);
        uint8_t out = (uint8_t)(pix >> (l->fine << 1));
        bool show = l->on && !l->blank;
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t x = 4u * (l->slot - 1u) + k;
            if (x < SV_LCD_W && l->line < SV_LCD_H) {
                l->plane[l->field][l->line][x] = show ? (uint8_t)(out >> (2u * k + l->field) & 1u) : 0u;
                if (p) {
                    uint8_t level = show ? (uint8_t)(out >> (2u * k) & 3u) : 0u;
                    p->lit += level != 0;
                    p->changed += level != p->scan[l->line][x];
                    p->scan[l->line][x] = level;
                    p->adjusted[l->line][x] = show ? (uint8_t)(adjusted >> (2u * k) & 3u) : 0u;
                }
            }
        }
        l->old = cur;
    }
    l->next += SV_SLOT_CLOCKS;
    if (++l->slot < lcd_slots(l))
        return;
    l->slot = 0;
    line_end(l);
    if (++l->line < lcd_lines(l))
        return;
    l->line = 0;
    l->field ^= 1u;
    if (!l->field) {
        for (uint32_t y = 0; y < SV_LCD_H; y++)
            for (uint32_t x = 0; x < SV_LCD_W; x++)
                l->picture[y][x] = (uint8_t)(l->plane[0][y][x] | l->plane[1][y][x] << 1);
        if (m->panel)
            panel_finish(m->panel, l->next);
        l->frames++;
    }
}

static uint32_t tap_bit(const sv_machine *m) { return m->sys & SV_SYS_SLOW_TIMER ? 13u : 7u; }

static bool tap_high(uint64_t t, uint32_t b) { return (t >> b) & 1u; }

static uint64_t next_rise(uint64_t t, uint32_t b)
{
    uint64_t p = 1ull << b;
    uint64_t r = (t & ~(2u * p - 1u)) + p;
    return r > t ? r : r + 2u * p;
}

static uint64_t next_fall(uint64_t t, uint32_t b)
{
    uint64_t p2 = 2ull << b;
    return (t / p2 + 1u) * p2;
}

static uint64_t timer_fire(const sv_machine *m)
{
    if (!m->timer_armed)
        return UINT64_MAX;
    uint32_t b = tap_bit(m);
    uint64_t t = m->timer_at;
    if (m->timer)
        return next_rise(t, b) + ((uint64_t)(m->timer - 1u) << (b + 1u)) + (1ull << b);
    return tap_high(t, b) ? next_fall(t, b) : t;
}

static void timer_to(sv_machine *m, uint64_t now)
{
    if (now < m->timer_at)
        return;
    uint32_t b = tap_bit(m);
    if (m->timer) {
        uint64_t r = next_rise(m->timer_at, b);
        if (r <= now) {
            uint64_t k = ((now - r) >> (b + 1u)) + 1u;
            if (k >= m->timer) {
                m->timer_at = r + ((uint64_t)(m->timer - 1u) << (b + 1u));
                m->timer = 0;
            } else {
                m->timer = (uint8_t)(m->timer - k);
            }
        }
    }
    if (timer_fire(m) <= now) {
        m->irq_status |= SV_IRQ_TIMER;
        m->timer_armed = false;
    }
    m->timer_at = now;
}

void sv_catch_up(sv_machine *m, uint64_t now)
{
    if (now < m->now)
        now = m->now;
    while (m->lcd.next < now)
        lcd_slot(m);
    while (m->nmi_next <= now) {
        if ((m->sys & SV_SYS_NMI) && !m->nmi) {
            m->nmi = true;
            m->nmi_cycle = m->nmi_next;
        }
        m->nmi_next += SV_NMI_PERIOD;
    }
    timer_to(m, now);
    sv_sound_dma_update(&m->snd, now);
    if (m->snd.dma_irq) {
        m->snd.dma_irq = false;
        m->irq_status |= SV_IRQ_DMA;
    }
    m->now = now;
}

bool sv_irq(const sv_machine *m)
{
    return ((m->irq_status & SV_IRQ_TIMER) && (m->sys & SV_SYS_IRQ)) ||
           ((m->irq_status & SV_IRQ_DMA) && (m->sys & SV_SYS_ADMA_IRQ));
}

uint64_t sv_next_event(const sv_machine *m, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    if (m->sys & SV_SYS_NMI)
        next = m->nmi_next;
    uint64_t t = timer_fire(m);
    if (t < next)
        next = t;
    uint64_t d = sv_sound_dma_end(&m->snd);
    if (d < next)
        next = d;
    return next > now ? next : now + 1u;
}

static uint8_t link_read(const sv_machine *m)
{
    uint8_t v = (uint8_t)((m->link_in & m->link_ddr) | (m->link_out & ~m->link_ddr));
    return (uint8_t)((m->bus & 0xF0u) | (v & 0x0Fu));
}

static uint8_t io_peek(const sv_machine *m, uint16_t a)
{
    switch (a) {
    case 0x2020u:
        return m->pad;
    case 0x2021u:
        return link_read(m);
    case 0x2023u:
        return m->timer;
    case 0x2027u:
        return m->irq_status;
    default:
        break;
    }
    if (a < 0x2008u)
        return m->regs[a & 3u];
    return m->regs[a - 0x2000u];
}

uint8_t sv_peek(const sv_machine *m, uint16_t addr)
{
    if (addr < 0x2000u || (addr >= SV_VRAM_BASE && addr < 0x6000u) || addr >= 0x8000u)
        return m->mem[addr];
    if (addr < 0x2030u)
        return io_peek(m, addr);
    return m->bus;
}

static void ack(sv_machine *m, uint16_t addr)
{
    if (addr == 0x2024u)
        m->irq_status &= (uint8_t)~SV_IRQ_TIMER;
    else if (addr == 0x2025u)
        m->irq_status &= (uint8_t)~SV_IRQ_DMA;
}

uint8_t sv_read(sv_machine *m, uint16_t addr, uint64_t now)
{
    sv_catch_up(m, now);
    uint8_t v;
    if (addr < 0x2000u || (addr >= SV_VRAM_BASE && addr < 0x6000u) || addr >= 0x8000u) {
        v = m->mem[addr];
    } else if (addr < 0x2030u) {
        v = io_peek(m, addr);
        ack(m, addr);
    } else {
        v = m->bus;
    }
    m->bus = v;
    return v;
}

static uint8_t cbus_read(sv_machine *m, uint16_t a)
{
    if (a < 0x2000u || a >= 0x8000u)
        return m->mem[a];
    m->dma_faults++;
    return a >= SV_VRAM_BASE && a < SV_VRAM_BASE + SV_VRAM_SIZE ? 0u : m->bus;
}

static void cbus_write(sv_machine *m, uint16_t a, uint8_t v)
{
    if (a < 0x2000u)
        m->mem[a] = v;
    else
        m->dma_faults++;
}

static uint32_t lcd_dma(sv_machine *m, uint64_t now)
{
    panel_reset(m->panel);
    uint16_t cb = (uint16_t)(m->dma_src_hi << 8 | m->dma_src_lo);
    uint16_t dst = (uint16_t)(m->dma_dst_hi << 8 | m->dma_dst_lo);
    uint16_t vb = dst & 0x1FFFu;
    bool to_vram = (dst & 0x4000u) || (cb & 0x8000u);
    uint32_t n = m->dma_len ? 16u * m->dma_len : 4096u;
    uint8_t *vram = m->mem + SV_VRAM_BASE;
    uint64_t c = now;
    for (uint32_t i = 0; i < n; c++) {
        while (m->lcd.next <= c)
            lcd_slot(m);
        if (m->lcd.on && c % SV_SLOT_CLOCKS == 0)
            continue;
        uint16_t ca = (uint16_t)(cb + i), va = (uint16_t)((vb + i) & 0x1FFFu);
        if (to_vram)
            vram[va] = cbus_read(m, ca);
        else
            cbus_write(m, ca, vram[va]);
        i++;
    }
    cb = (uint16_t)(cb + n);
    dst = (uint16_t)((dst & 0xE000u) | ((vb + n) & 0x1FFFu));
    m->dma_src_lo = (uint8_t)cb;
    m->dma_src_hi = (uint8_t)(cb >> 8);
    m->dma_dst_lo = (uint8_t)dst;
    m->dma_dst_hi = (uint8_t)(dst >> 8);
    m->dma_len = 0;
    m->dma_bytes += n;
    return (uint32_t)(c - now);
}

static void set_sys(sv_machine *m, uint8_t v, uint64_t now)
{
    uint8_t old = m->sys;
    uint32_t ob = tap_bit(m);
    m->sys = v;
    uint32_t nb = tap_bit(m);
    if (!tap_high(now, ob) && tap_high(now, nb) && m->timer)
        m->timer--;
    m->timer_at = now;
    timer_to(m, now);
    if ((old ^ v) >> 5)
        fill_bank(m, 0x8000, sv_bank_index(m, (uint8_t)(v >> 5)));
    panel_reset(m->panel);
    m->lcd.blank = true;
}

uint32_t sv_write(sv_machine *m, uint16_t addr, uint8_t v, uint64_t now)
{
    sv_catch_up(m, now);
    m->bus = v;
    if (addr < 0x2000u) {
        m->mem[addr] = v;
        return 0;
    }
    if (addr >= SV_VRAM_BASE && addr < 0x6000u) {
        if (m->panel)
            panel_store(m->panel, (uint16_t)(addr - SV_VRAM_BASE), m->mem[addr], v, now);
        m->mem[addr] = v;
        return 0;
    }
    if (addr >= 0x2030u)
        return 0;
    m->regs[addr - 0x2000u] = v;
    if (addr < 0x2008u) {
        m->regs[addr & 3u] = v;
        uint8_t *r[4] = {&m->lcd.x_size, &m->lcd.y_size, &m->lcd.x_scroll, &m->lcd.y_scroll};
        if (*r[addr & 3u] != v)
            panel_reset(m->panel);
        *r[addr & 3u] = v;
        return 0;
    }
    if (addr >= 0x2010u && addr <= 0x201Cu) {
        sv_sound_write(&m->snd, now, addr, v);
        return 0;
    }
    if (addr >= 0x2028u && addr <= 0x202Eu && addr != 0x202Bu) {
        sv_sound_write(&m->snd, now, addr, v);
        return 0;
    }
    switch (addr) {
    case 0x2008u:
        m->dma_src_lo = v;
        break;
    case 0x2009u:
        m->dma_src_hi = v;
        break;
    case 0x200Au:
        m->dma_dst_lo = v;
        break;
    case 0x200Bu:
        m->dma_dst_hi = v;
        break;
    case 0x200Cu:
        m->dma_len = v;
        break;
    case 0x200Du:
        if (v & 0x80u)
            return lcd_dma(m, now);
        break;
    case 0x2021u:
        m->link_out = v & 0x0Fu;
        break;
    case 0x2022u:
        m->link_ddr = v & 0x0Fu;
        break;
    case 0x2023u:
        m->timer = v;
        m->timer_armed = true;
        m->timer_at = now;
        timer_to(m, now);
        break;
    case 0x2024u:
    case 0x2025u:
        ack(m, addr);
        break;
    case 0x2026u:
        set_sys(m, v, now);
        break;
    default:
        break;
    }
    return 0;
}

uint32_t sv_code_source(const sv_machine *m, uint16_t addr, uint32_t *off)
{
    if (addr >= 0xC000u) {
        *off = addr - 0xC000u;
        return SV_SRC_FIXED;
    }
    if (addr >= 0x8000u) {
        *off = addr - 0x8000u;
        return sv_bank_index(m, (uint8_t)(m->sys >> 5));
    }
    *off = addr;
    return SV_SRC_RAM;
}

uint8_t sv_pixel(const sv_machine *m, uint32_t x, uint32_t y)
{
    return m->lcd.picture[y][x];
}

static const uint32_t original[4] = {0x93C29Au, 0x83B08Fu, 0x5E8677u, 0x456967u};

uint32_t sv_rgb(uint8_t level) { return rl_monochrome_palette(original)[level & 3u]; }

void sv_render(const sv_machine *m, uint32_t *out, uint32_t pitch)
{
    const uint32_t *palette = rl_monochrome_palette(original);
    for (uint32_t y = 0; y < SV_LCD_H; y++)
        for (uint32_t x = 0; x < SV_LCD_W; x++)
            out[y * pitch + x] = palette[sv_pixel(m, x, y)];
}

void sv_attach_panel(sv_machine *m, sv_panel *panel)
{
    memset(panel, 0, sizeof *panel);
    m->panel = panel;
}

void sv_present_rgb(const sv_machine *m, uint8_t *rgb)
{
    const uint32_t *palette = rl_monochrome_palette(original);
    for (uint32_t y = 0; y < SV_LCD_H; y++) {
        for (uint32_t x = 0; x < SV_LCD_W; x++) {
            uint32_t color = palette[m->panel->shown[y][x]];
            *rgb++ = (uint8_t)(color >> 16);
            *rgb++ = (uint8_t)(color >> 8);
            *rgb++ = (uint8_t)color;
        }
    }
}

void sv_set_pad(sv_machine *m, uint8_t held) { m->pad = (uint8_t)~held; }

size_t sv_audio_take(sv_machine *m, uint64_t now, int16_t *out, size_t max)
{
    sv_catch_up(m, now);
    return sv_sound_take(&m->snd, now, out, max);
}
