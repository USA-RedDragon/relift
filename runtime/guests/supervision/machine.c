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
static void panel_forget(sv_panel *p)
{
    memset(p->until, 0, sizeof p->until);
    memset(p->restored, 0, sizeof p->restored);
    p->run = 0;
    p->redrawn = 0;
    p->trained = 0;
    p->first_until = 0;
    p->discard = true;
}

static void panel_reset(sv_panel *p)
{
    if (p) {
        panel_forget(p);
        memset(&p->raster, 0, sizeof p->raster);
        p->scatter_start = 0;
        p->sparse_until = 0;
        p->scattered = false;
    }
}

enum { ROW_BYTES = SV_LCD_W / 4, HALF_VIEW = ROW_BYTES * SV_LCD_H / 2 };
enum { GAP = 1, FILLED = 2, LEARNED = 4, INK = 8 };

/**
 * @brief A full-width raster can outlast a burst and contain very little
 * ink. Follow its row stride instead of splitting on elapsed burst time.
 * Learn only after a half-panel clear and a row's worth of repaint. A
 * second pass must start at the same row, not just overlap the old view.
 */
static void raster_store(sv_raster *r, uint16_t a, uint8_t old, uint8_t v, uint64_t now)
{
    unsigned x = a % 0x30u, y = a / 0x30u;
    if (a != r->next || now - r->last > 2048u || y >= SV_LCD_H)
        r->count = 0;
    if (y >= SV_LCD_H)
        return;
    if (!r->count && !x) {
        r->start = now;
        r->origin = a;
        r->empty = true;
    }
    if (r->count || !x) {
        r->last = now;
        r->next = (uint16_t)(a + (x + 1 == ROW_BYTES ? 0x30u - ROW_BYTES + 1 : 1));
        r->count++;
        r->empty &= !v;
        if (r->empty) {
            r->pending[a] = old;
            if (r->count == HALF_VIEW) {
                memcpy(r->saved, r->pending, sizeof r->saved);
                r->repeat = r->ink >= ROW_BYTES && r->origin == r->top &&
                            now - r->wipe < SV_CLOCK_HZ * 3u / 10u;
                r->wipe = r->start;
                r->top = r->origin;
                r->ink = 0;
                r->paint = 0;
                r->complete = false;
                for (unsigned i = 0; i < SV_VRAM_SIZE; i++)
                    r->overlay[i] = r->overlay[i] & FILLED ? LEARNED : 0;
            }
            if (r->count >= HALF_VIEW) {
                r->saved[a] = old;
                r->end = a + 1;
            }
            return;
        }
    }
    if (!r->end || now - r->wipe >= SV_CLOCK_HZ * 3u / 10u)
        return;
    if (a >= r->top && a < r->end) {
        if (v && !r->complete) {
            r->paint = now;
            if (!(r->overlay[a] & INK)) {
                r->overlay[a] = INK;
                r->ink++;
            }
        }
        if (r->count && r->origin == r->top && a + 1u == r->end)
            r->complete = true;
    } else if (r->paint) {
        if (r->count && r->origin >= r->top && r->origin < r->end)
            r->paint = now;
        else if (r->count >= ROW_BYTES)
            r->complete = true;
        if (!v && old && r->count && !(r->overlay[a] & GAP)) {
            if (r->row[y] < r->wipe)
                r->row[y] = now;
            r->saved[a] = old;
            r->overlay[a] |= GAP;
        } else if (v && (r->overlay[a] & GAP)) {
            r->overlay[a] |= FILLED;
        }
    }
}

/**
 * @brief Publish the view as a unit, never a union of old and moving ink.
 * Use the completed redraw immediately, even if it missed the scan. A
 * copied background can also punch small holes in stationary overlays;
 * guard only cells actually refilled in the previous pass. An independent
 * row copy, a complete replacement or four idle milliseconds ends repaint.
 * At expiry bypass any older per-byte holds, which started later in the
 * same wipe and could otherwise bring a missing object back.
 */
static void raster_finish(sv_panel *p, const uint8_t *vram, uint64_t now)
{
    sv_raster *r = &p->raster;
    if (!r->repeat || now - r->wipe >= SV_CLOCK_HZ * 3u / 10u)
        return;
    const uint64_t limit = SV_CLOCK_HZ / 1000u * 64u;
    if (r->paint && now - r->paint >= SV_CLOCK_HZ / 250u)
        r->complete = true;
    for (unsigned y = 0; y < SV_LCD_H; y++) {
        bool view = y * 0x30u >= r->top && y * 0x30u < r->end;
        if (view && now - r->wipe >= limit) {
            memcpy(p->shown[y], p->scan[y], SV_LCD_W);
            continue;
        }
        if (!view && (!r->complete || now - r->row[y] >= limit))
            continue;
        for (unsigned x = 0; x < ROW_BYTES; x++) {
            unsigned a = y * 0x30u + x;
            if (view && a >= r->end)
                break;
            if (!view && (r->overlay[a] & (LEARNED | GAP)) != (LEARNED | GAP))
                continue;
            uint8_t cell = (view ? r->complete : (r->overlay[a] & FILLED)) ? vram[a] : r->saved[a];
            for (unsigned i = 0; i < 4; i++)
                p->shown[y][4 * x + i] = (uint8_t)(cell >> (2 * i) & 3u);
        }
    }
}

/**
 * @brief Follow a repeated, non-contiguous erase of multiple short rows.
 * Require one balanced erase and refill to distinguish an established
 * layer from new scenery still growing around an initial object.
 */
static void scatter_store(sv_panel *p, const uint8_t *vram, uint16_t a, uint8_t v, uint64_t now)
{
    if (p->run && p->run <= 256 && !(p->run % 16) && p->scatter_start != p->start) {
        unsigned ink = 0, rows = 0;
        uint16_t lo = a, hi = a;
        for (unsigned i = 0; i < p->run; i++) {
            uint16_t addr = p->pending[i];
            if (addr < lo)
                lo = addr;
            if (addr > hi)
                hi = addr;
            ink += p->before[i] != 0;
            if (i) {
                int step = addr - p->pending[i - 1];
                rows += step > 0x30 - 8 && step < 0x30 + 8;
            }
        }
        if (ink >= 16 && hi - lo >= 8 * 0x30 && rows >= 8) {
            unsigned pending = ink - (vram[a] != 0);
            bool balanced = p->filled + pending == p->removed;
            p->scattered = p->scatter_start && now - p->scatter_start < SV_CLOCK_HZ * 3 / 10 &&
                           p->filled >= 16 && (now < p->sparse_until || balanced);
            p->scatter_start = p->start;
            p->removed = pending;
            p->filled = 0;
            memcpy(p->scatter, vram, sizeof p->scatter);
            for (unsigned i = p->run; i; i--)
                p->scatter[p->pending[i - 1]] = p->before[i - 1];
        }
    }
    if (p->scatter_start) {
        p->scatter_last = now;
        p->removed += !v && vram[a];
        p->filled += v && !vram[a];
    }
}

/**
 * @brief Use one complete layer, never a union of moving positions. Only
 * do so on a sparse display: a small repeated sprite erase is not a cue
 * to replace a dense background that is being updated independently.
 * Exclude isolated text bands. Learn at most a sixteenth of the visible
 * cells. Keep the policy across busier passes until a quarter is exceeded
 * or the cadence stops. Only the choice survives; a saved picture still
 * expires after two pairs.
 */
static void scatter_finish(sv_machine *m)
{
    sv_panel *p = m->panel;
    uint64_t now = m->lcd.next;
    if (!p->scattered || now - p->scatter_start >= 4 * sv_field_clocks(m) ||
        p->raster.repeat || m->lcd.x_scroll > 32 || m->lcd.y_scroll ||
        m->lcd.x_size != SV_LCD_W || m->lcd.y_size != SV_LCD_H)
        return;
    unsigned occupied = 0, top = SV_LCD_H, bottom = 0;
    for (unsigned y = 0; y < SV_LCD_H; y++) {
        unsigned start = y * 0x30u + m->lcd.x_scroll / 4;
        for (unsigned x = 0; x < ROW_BYTES; x++) {
            if (!p->scatter[start + x])
                continue;
            if (top == SV_LCD_H)
                top = y;
            bottom = y + 1;
            occupied++;
        }
    }
    if (bottom < top + SV_LCD_H / 4)
        return;
    if (occupied > HALF_VIEW / 2)
        p->sparse_until = 0;
    if (occupied > HALF_VIEW / 8 && now >= p->sparse_until)
        return;
    p->sparse_until = now + SV_CLOCK_HZ * 3u / 10u;
    bool ready = p->filled >= p->removed ||
                 (p->filled >= p->removed / 2 && now - p->scatter_last > SV_CLOCK_HZ / 200u);
    const uint8_t *data = ready ? m->mem + SV_VRAM_BASE : p->scatter;
    for (unsigned y = 0; y < SV_LCD_H; y++) {
        for (unsigned x = 0; x < SV_LCD_W; x++) {
            unsigned u = x + m->lcd.x_scroll;
            p->shown[y][x] = (uint8_t)(data[y * 0x30u + u / 4] >> (2 * (u % 4)) & 3u);
        }
    }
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
        if (p->raster.count >= HALF_VIEW && p->raster.empty)
            panel_forget(p);
        else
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

enum { ROW_SAME, ROW_ERASED, ROW_CHANGED };

/**
 * @brief A moving LCD scan can miss a stationary erase and repaint. Treat
 * consecutive rows as a unit. Require two matching pictures first to
 * exclude alternating images. Every change must be an erasure and
 * live memory must already match the old image, or be restoring its prefix
 * in order after an intact first field. Require two whole restored rows
 * and quiet neighbors for a partial refill: an isolated matching dot can
 * also be the edge of a moving object. Do not chain earlier-field holds.
 */
static bool restoring_rows(const sv_machine *m, unsigned top, unsigned end)
{
    const sv_panel *p = m->panel;
    bool intact = true, missing = false;
    for (unsigned y = top; y < end; y++) {
        if (!p->stable[y] || p->earlier[y] == ROW_CHANGED)
            return false;
        intact &= p->earlier[y] == ROW_SAME;
        const uint8_t *row = m->mem + SV_VRAM_BASE + (y + m->lcd.y_scroll) * 0x30u;
        for (unsigned x = 0; x < SV_LCD_W; x++) {
            unsigned u = x + m->lcd.x_scroll;
            uint8_t live = (uint8_t)(row[u / 4] >> (2 * (u % 4)) & 3u);
            uint8_t old = p->shown[y][x], scan = p->scan[y][x];
            if (scan == old) {
                if (live != old)
                    return false;
            } else if (scan || (live && live != old)) {
                return false;
            } else if (!live) {
                if (y < top + 2)
                    return false;
                missing = true;
            } else if (missing) {
                return false;
            }
        }
    }
    if (!missing)
        return true;
    if (!intact)
        return false;
    unsigned height = end - top;
    unsigned first = top > height ? top - height : 0;
    unsigned last = end + height < SV_LCD_H ? end + height : SV_LCD_H;
    return !memcmp(p->shown + first, p->scan + first, (top - first) * SV_LCD_W) &&
           (last == end || !memcmp(p->shown + end, p->scan + end, (last - end) * SV_LCD_W));
}

static void panel_refill(sv_machine *m)
{
    sv_panel *p = m->panel;
    const sv_lcd *l = &m->lcd;
    if (!p->changed || p->discard || p->raster.repeat || p->first_until || l->next < p->trained ||
        l->x_size != SV_LCD_W || l->y_size != SV_LCD_H || l->x_scroll + SV_LCD_W > 0x30 * 4 ||
        (l->y_scroll + SV_LCD_H) * 0x30 > 0x1FE0 || memcmp(p->adjusted, p->scan, sizeof p->scan))
        return;
    unsigned top = 0;
    for (unsigned y = 0; y <= SV_LCD_H; y++) {
        if (y < SV_LCD_H && memcmp(p->shown[y], p->scan[y], SV_LCD_W))
            continue;
        if (y - top >= 4 && restoring_rows(m, top, y))
            memcpy(p->adjusted + top, p->shown + top, (y - top) * sizeof p->shown[0]);
        top = y + 1;
    }
}

/**
 * @brief Check the width at presentation, not midway through a sweep.
 * Publish the later scan as soon as the wiped region has regained
 * its ink coverage, an entire picture passes without redraw progress, or
 * the original wipe deadline expires. None of these extends the deadline.
 */
static void panel_finish(sv_machine *m, uint64_t now)
{
    sv_panel *p = m->panel;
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
    panel_refill(m);
    for (unsigned y = 0; y < SV_LCD_H; y++)
        p->stable[y] = !p->discard && !memcmp(p->shown[y], p->scan[y], SV_LCD_W);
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
                uint8_t level = show ? (uint8_t)(out >> (2u * k) & 3u) : 0u;
                if (p) {
                    p->lit += level != 0;
                    p->changed += level != p->scan[l->line][x];
                    p->scan[l->line][x] = level;
                    p->adjusted[l->line][x] = show ? (uint8_t)(adjusted >> (2u * k) & 3u) : 0u;
                } else if (m->panel) {
                    sv_panel *panel = m->panel;
                    uint8_t *state = &panel->earlier[l->line];
                    uint8_t old_level = panel->shown[l->line][x];
                    if (!x)
                        *state = ROW_SAME;
                    if (old_level != panel->scan[l->line][x] || (level && level != old_level))
                        *state = ROW_CHANGED;
                    else if (!level && old_level && *state == ROW_SAME)
                        *state = ROW_ERASED;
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
        if (m->panel) {
            panel_finish(m, l->next);
            raster_finish(m->panel, m->mem + SV_VRAM_BASE, l->next);
            scatter_finish(m);
        }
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
        if (m->panel) {
            uint16_t a = (uint16_t)(addr - SV_VRAM_BASE);
            if (!m->lcd.x_scroll && !m->lcd.y_scroll && m->lcd.x_size == SV_LCD_W &&
                m->lcd.y_size == SV_LCD_H)
                raster_store(&m->panel->raster, a, m->mem[addr], v, now);
            panel_store(m->panel, a, m->mem[addr], v, now);
            scatter_store(m->panel, m->mem + SV_VRAM_BASE, a, v, now);
        }
        m->mem[addr] = v;
        return 0;
    }
    if (addr >= 0x2030u)
        return 0;
    m->regs[addr - 0x2000u] = v;
    if (addr < 0x2008u) {
        m->regs[addr & 3u] = v;
        uint8_t *r[4] = {&m->lcd.x_size, &m->lcd.y_size, &m->lcd.x_scroll, &m->lcd.y_scroll};
        if (*r[addr & 3u] != v && m->panel) {
            uint64_t cadence = (addr & 3u) == 2 ? m->panel->scatter_start : 0;
            uint64_t sparse = (addr & 3u) == 2 ? m->panel->sparse_until : 0;
            panel_reset(m->panel);
            m->panel->scatter_start = cadence;
            m->panel->sparse_until = sparse;
        }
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
