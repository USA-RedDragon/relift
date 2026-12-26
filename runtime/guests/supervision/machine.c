/**
 * @file machine.c
 * @brief The Supervision machine (machine.h). Relift's own code from the
 * public hardware notes.
 */
#include "machine.h"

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
    return m->mem[addr];
}

static void lcd_restart(sv_machine *m, uint64_t now)
{
    sv_lcd *l = &m->lcd;
    l->next = now;
    l->field = 0;
    l->line = 0;
    l->slot = 0;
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
    m->timer_div = 256;
    m->nmi_next = SV_NMI_PERIOD;
    lcd_restart(m, 0);
    sv_sound_init(&m->snd, audio_rate, sound_fetch, m);
    return 0;
}

static uint32_t lcd_slots(const sv_lcd *l) { return (uint32_t)(l->x_size >> 2) + 1u; }

static uint32_t lcd_lines(const sv_lcd *l) { return l->y_size ? l->y_size : 256u; }

uint64_t sv_field_clocks(const sv_machine *m)
{
    return (uint64_t)lcd_slots(&m->lcd) * SV_SLOT_CLOCKS * lcd_lines(&m->lcd);
}

static uint16_t wrap_vram(uint32_t a)
{
    a &= 0x1FFFu;
    return (uint16_t)(a == 0x1FE0u ? 0u : a);
}

static void lcd_slot(sv_machine *m)
{
    sv_lcd *l = &m->lcd;
    const uint8_t *vram = m->mem + SV_VRAM_BASE;
    if (l->line == 0 && l->slot == 0)
        l->vstart = wrap_vram((uint32_t)l->y_scroll * 0x30u);
    if (l->slot == 0) {
        l->vtemp = (uint16_t)((l->vstart + (l->x_scroll >> 2)) & 0x1FFFu);
        l->old = vram[l->vtemp];
        l->vtemp = (uint16_t)((l->vtemp + 1u) & 0x1FFFu);
    } else {
        uint8_t cur = vram[l->vtemp];
        uint16_t pix = (uint16_t)(cur << 8 | l->old);
        uint8_t out = (uint8_t)(pix >> ((l->x_scroll & 3u) << 1));
        bool on = m->sys & SV_SYS_DISPLAY;
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t x = 4u * (l->slot - 1u) + k;
            if (x < SV_LCD_W && l->line < SV_LCD_H)
                l->plane[l->field][l->line][x] = on ? (uint8_t)(out >> (2u * k + l->field) & 1u) : 0u;
        }
        l->old = cur;
        l->vtemp = (uint16_t)((l->vtemp + 1u) & 0x1FFFu);
    }
    l->next += SV_SLOT_CLOCKS;
    if (++l->slot < lcd_slots(l))
        return;
    l->slot = 0;
    l->vstart = wrap_vram(l->vstart + (l->x_size > 0xC3u ? 0x60u : 0x30u));
    if (++l->line < lcd_lines(l))
        return;
    l->line = 0;
    l->field ^= 1u;
    if (!l->field)
        l->frames++;
}

static uint64_t timer_expiry(const sv_machine *m)
{
    if (!m->timer_running)
        return UINT64_MAX;
    return m->timer_at + (uint64_t)m->timer * m->timer_div;
}

static uint8_t timer_value(const sv_machine *m, uint64_t now)
{
    if (!m->timer_running)
        return m->timer;
    uint64_t ticks = (now - m->timer_at) / m->timer_div;
    return ticks >= m->timer ? 0u : (uint8_t)(m->timer - ticks);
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
    if (timer_expiry(m) <= now) {
        m->timer = 0;
        m->timer_running = false;
        m->irq_status |= SV_IRQ_TIMER;
    }
    sv_sound_dma_update(&m->snd, now);
    if (m->snd.dma_irq) {
        m->snd.dma_irq = false;
        m->irq_status |= SV_IRQ_DMA;
    }
    m->now = now;
}

bool sv_irq(const sv_machine *m) { return (m->irq_status & 3u) && (m->sys & SV_SYS_IRQ); }

uint64_t sv_next_event(const sv_machine *m, uint64_t now)
{
    uint64_t next = UINT64_MAX;
    if (m->sys & SV_SYS_NMI)
        next = m->nmi_next;
    uint64_t t = timer_expiry(m);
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

static uint8_t io_peek(const sv_machine *m, uint16_t a, uint64_t now)
{
    switch (a) {
    case 0x2020u:
        return m->pad;
    case 0x2022u:
        return link_read(m);
    case 0x2023u:
        return timer_value(m, now);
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
        return io_peek(m, addr, m->now);
    return m->bus;
}

uint8_t sv_read(sv_machine *m, uint16_t addr, uint64_t now)
{
    sv_catch_up(m, now);
    uint8_t v;
    if (addr < 0x2000u || (addr >= SV_VRAM_BASE && addr < 0x6000u) || addr >= 0x8000u) {
        v = m->mem[addr];
    } else if (addr < 0x2030u) {
        v = io_peek(m, addr, now);
        if (addr == 0x2024u)
            m->irq_status &= (uint8_t)~SV_IRQ_TIMER;
        else if (addr == 0x2025u)
            m->irq_status &= (uint8_t)~SV_IRQ_DMA;
    } else {
        v = m->bus;
    }
    m->bus = v;
    return v;
}

static uint32_t lcd_dma(sv_machine *m)
{
    uint16_t src = (uint16_t)(m->dma_src_hi << 8 | m->dma_src_lo);
    uint16_t dst = (uint16_t)(m->dma_dst_hi << 8 | m->dma_dst_lo);
    uint32_t n = m->dma_len ? 16u * m->dma_len : 4096u;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t s = (uint16_t)(src + i), d = (uint16_t)(dst + i);
        uint8_t b = m->mem[s];
        if (d >= SV_VRAM_BASE && d < SV_VRAM_BASE + SV_VRAM_SIZE)
            m->mem[d] = b;
        else
            m->dma_faults++;
    }
    src = (uint16_t)(src + n);
    dst = (uint16_t)(dst + n);
    m->dma_src_lo = (uint8_t)src;
    m->dma_src_hi = (uint8_t)(src >> 8);
    m->dma_dst_lo = (uint8_t)dst;
    m->dma_dst_hi = (uint8_t)(dst >> 8);
    m->dma_len = 0;
    m->dma_bytes += n;
    return n;
}

static void set_sys(sv_machine *m, uint8_t v, uint64_t now)
{
    uint8_t old = m->sys;
    if (m->timer_running && ((old ^ v) & SV_SYS_SLOW_TIMER)) {
        m->timer = timer_value(m, now);
        m->timer_at = now;
    }
    m->sys = v;
    m->timer_div = v & SV_SYS_SLOW_TIMER ? 16384u : 256u;
    if ((old ^ v) >> 5)
        fill_bank(m, 0x8000, sv_bank_index(m, (uint8_t)(v >> 5)));
    lcd_restart(m, now);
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
        m->mem[addr] = v;
        return 0;
    }
    if (addr >= 0x2030u)
        return 0;
    m->regs[addr - 0x2000u] = v;
    if (addr < 0x2008u) {
        m->regs[addr & 3u] = v;
        uint8_t *r[4] = {&m->lcd.x_size, &m->lcd.y_size, &m->lcd.x_scroll, &m->lcd.y_scroll};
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
            return lcd_dma(m);
        break;
    case 0x2021u:
        m->link_ddr = v & 0x0Fu;
        break;
    case 0x2022u:
        m->link_out = v & 0x0Fu;
        break;
    case 0x2023u:
        m->timer = v;
        m->timer_at = now;
        m->timer_running = true;
        sv_catch_up(m, now);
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
    return (uint8_t)(m->lcd.plane[0][y][x] | m->lcd.plane[1][y][x] << 1);
}

uint32_t sv_rgb(uint8_t level)
{
    static const uint32_t g[4] = {0xFFFFFFu, 0xAAAAAAu, 0x555555u, 0x000000u};
    return g[level & 3u];
}

void sv_render(const sv_machine *m, uint32_t *out, uint32_t pitch)
{
    for (uint32_t y = 0; y < SV_LCD_H; y++)
        for (uint32_t x = 0; x < SV_LCD_W; x++)
            out[y * pitch + x] = sv_rgb(sv_pixel(m, x, y));
}

void sv_set_pad(sv_machine *m, uint8_t held) { m->pad = (uint8_t)~held; }

size_t sv_audio_take(sv_machine *m, uint64_t now, int16_t *out, size_t max)
{
    sv_catch_up(m, now);
    return sv_sound_take(&m->snd, now, out, max);
}
