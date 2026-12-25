/**
 * @file ticalc68_asic.c
 * @brief The 68000 calculator machine; see ticalc68_asic.h.
 */
#include "ticalc68_asic.h"

void ticalc68_asic_init(ticalc68_asic *a, ticalc68_model model, unsigned hw, uint8_t *flash, uint8_t *ram)
{
    a->model = model;
    a->hw = hw;
    a->time = 0;
    a->p600000 = 0;
    a->wait = 0xFF;
    a->p700011 = 0x40;
    a->mask = 0x0380;
    a->battery_mv = 6000;
    a->fault = 0;
    ticalc68_mem_init(&a->mem, model, hw, flash, ram);
    ticalc68_irq_init(&a->irq, hw);
    ticalc68_lcd_init(&a->lcd, model, hw);
    ticalc68_keypad_init(&a->keypad, model);
    ticalc68_link_init(&a->link);
    ticalc68_rtc_init(&a->rtc, hw);
}

static void sync_lines(ticalc68_asic *a)
{
    if (ticalc68_link_irq(&a->link))
        ticalc68_irq_raise(&a->irq, 4);
    else
        ticalc68_irq_clear(&a->irq, 4);
    if (ticalc68_mem_take_int7(&a->mem))
        ticalc68_irq_raise(&a->irq, 7);
    if (a->mem.s.fault && !a->fault)
        a->fault = a->mem.s.fault;
}

void ticalc68_asic_advance(ticalc68_asic *a, uint64_t time)
{
    if (time > a->time) {
        uint64_t delta = time - a->time;
        uint8_t misc = a->mem.s.misc;
        uint64_t ticks = ticalc68_irq_advance(&a->irq, delta, misc);
        ticalc68_lcd_advance(&a->lcd, ticks);
        ticalc68_rtc_advance(&a->rtc, delta, a->hw >= 2 && (misc & 6) == 6);
        a->time = time;
    }
    sync_lines(a);
}

static unsigned trigger_mv(unsigned code)
{
    static const unsigned mv[8] = {4600, 4500, 4300, 4000, 3700, 3400, 3200, 2900};
    return mv[code & 7];
}

/// coverage: ticalc/m68k-registers 0x600000
static uint8_t battery_read(ticalc68_asic *a)
{
    unsigned code = (a->mask >> 7) & 7;
    bool checker = a->hw == 1 || (a->lcd.s.ctl2 & 9) == 9;
    uint8_t v = a->p600000 & 0xF0;
    if (checker && a->battery_mv > trigger_mv(code))
        v |= 0x04;
    if (code == 7 && a->battery_mv < trigger_mv(7) && !a->fault)
        a->fault = TICALC68_FAULT_BATTERY;
    return v;
}

static uint8_t io_read(ticalc68_asic *a, uint32_t addr)
{
    switch (addr) {
    case 0x600000:
        return battery_read(a);
    case 0x600001:
        return ticalc68_mem_ctl_read(&a->mem);
    case 0x600003:
        return a->wait;
    case 0x60000C:
        return ticalc68_link_ctl_read(&a->link);
    case 0x60000D:
        return ticalc68_link_status_read(&a->link);
    case 0x60000E:
        return ticalc68_link_direct_read(&a->link);
    case 0x60000F:
        return ticalc68_link_data_read(&a->link);
    case 0x600010:
    case 0x600011:
    case 0x600012:
    case 0x600013:
    case 0x60001C:
    case 0x60001D:
        return ticalc68_lcd_read(&a->lcd, addr);
    case 0x600015:
        return ticalc68_irq_ctl_read(&a->irq);
    case 0x600017:
        return ticalc68_irq_timer_read(&a->irq);
    case 0x600018:
        return (uint8_t)(a->mask >> 8);
    case 0x600019:
        return (uint8_t)a->mask;
    case 0x60001A:
        return ticalc68_keypad_on_read(&a->keypad);
    case 0x60001B:
        return ticalc68_keypad_read(&a->keypad, a->mask);
    default:
        return 0;
    }
}

/// coverage: ticalc/m68k-registers 0x600018
static void mask_write(ticalc68_asic *a, uint32_t addr, uint8_t v)
{
    if (addr == 0x600018)
        a->mask = (uint16_t)((a->mask & 0x00FF) | (uint16_t)((v & 0x03) << 8));
    else
        a->mask = (uint16_t)((a->mask & 0xFF00) | v);
}

static void io_write(ticalc68_asic *a, uint32_t addr, uint8_t v)
{
    switch (addr) {
    case 0x600000:
        a->p600000 = v & 0xF0;
        break;
    case 0x600001:
        ticalc68_mem_ctl_write(&a->mem, v);
        break;
    case 0x600003:
        a->wait = v;
        break;
    case 0x600005:
        ticalc68_irq_halt(&a->irq, v);
        break;
    case 0x60000C:
        ticalc68_link_ctl_write(&a->link, v);
        break;
    case 0x60000E:
        ticalc68_link_direct_write(&a->link, v);
        break;
    case 0x60000F:
        ticalc68_link_data_write(&a->link, v);
        break;
    case 0x600010:
    case 0x600011:
    case 0x600012:
    case 0x600013:
    case 0x60001C:
    case 0x60001D:
        ticalc68_lcd_write(&a->lcd, addr, v);
        break;
    case 0x600015:
        ticalc68_irq_ctl_write(&a->irq, v);
        ticalc68_lcd_set_dma(&a->lcd, (v & 1) != 0);
        break;
    case 0x600017:
        ticalc68_irq_timer_write(&a->irq, v);
        break;
    case 0x600018:
    case 0x600019:
        mask_write(a, addr, v);
        break;
    case 0x60001A:
        ticalc68_irq_clear(&a->irq, 6);
        break;
    case 0x60001B:
        ticalc68_irq_clear(&a->irq, 2);
        break;
    default:
        break;
    }
}

static uint8_t io2_read(ticalc68_asic *a, uint32_t off)
{
    if (a->hw < 2)
        return 0;
    if (off < 0x10 || off == 0x12 || off == 0x13 || off == 0x1F)
        return ticalc68_mem_port_read(&a->mem, off);
    switch (off) {
    case 0x11:
        return a->p700011;
    case 0x14:
    case 0x15:
        return ticalc68_rtc_read(&a->rtc, off & 1);
    case 0x17:
        return ticalc68_lcd_snoop_read(&a->lcd);
    case 0x1D:
        return ticalc68_lcd_ctl2_read(&a->lcd);
    default:
        return 0;
    }
}

/// coverage: ticalc/m68k-registers 0x700011
static void io2_write(ticalc68_asic *a, uint32_t off, uint8_t v)
{
    if (a->hw < 2)
        return;
    if (off < 0x10 || off == 0x12 || off == 0x13 || off == 0x1F) {
        ticalc68_mem_port_write(&a->mem, off, v);
        if (off == 0x1F && !ticalc68_mem_protected(&a->mem))
            ticalc68_irq_set_misc(&a->irq, a->mem.s.misc);
        return;
    }
    switch (off) {
    case 0x11:
        a->p700011 = v;
        break;
    case 0x14:
    case 0x15:
        if (!ticalc68_mem_protected(&a->mem))
            ticalc68_rtc_write(&a->rtc, off & 1, v);
        break;
    case 0x17:
        ticalc68_lcd_snoop_write(&a->lcd, v);
        break;
    case 0x1D:
        ticalc68_lcd_ctl2_write(&a->lcd, v);
        break;
    default:
        break;
    }
}

static bool in_io(uint32_t addr)
{
    return addr >= 0x600000 && addr < 0x600020;
}

static bool in_io2(uint32_t addr)
{
    return addr >= 0x700000 && addr < 0x700020;
}

uint8_t ticalc68_asic_read8(ticalc68_asic *a, uint64_t time, uint32_t addr)
{
    addr &= 0xFFFFFF;
    ticalc68_asic_advance(a, time);
    uint8_t v = 0;
    if (in_io(addr))
        v = io_read(a, addr);
    else if (in_io2(addr))
        v = io2_read(a, addr - 0x700000);
    else if (ticalc68_mem_owns(&a->mem, addr))
        v = ticalc68_mem_read8(&a->mem, addr);
    sync_lines(a);
    return v;
}

uint16_t ticalc68_asic_read16(ticalc68_asic *a, uint64_t time, uint32_t addr)
{
    addr &= 0xFFFFFE;
    ticalc68_asic_advance(a, time);
    uint16_t v = 0;
    if (in_io(addr))
        v = (uint16_t)(io_read(a, addr) << 8 | io_read(a, addr + 1));
    else if (in_io2(addr))
        v = (uint16_t)(io2_read(a, addr - 0x700000) << 8 | io2_read(a, addr - 0x700000 + 1));
    else if (ticalc68_mem_owns(&a->mem, addr))
        v = ticalc68_mem_read16(&a->mem, addr);
    sync_lines(a);
    return v;
}

void ticalc68_asic_write8(ticalc68_asic *a, uint64_t time, uint32_t addr, uint8_t value)
{
    addr &= 0xFFFFFF;
    ticalc68_asic_advance(a, time);
    if (in_io(addr)) {
        io_write(a, addr, value);
    } else if (in_io2(addr)) {
        io2_write(a, addr - 0x700000, value);
    } else if (ticalc68_mem_owns(&a->mem, addr)) {
        ticalc68_mem_write8(&a->mem, addr, value);
        if (addr < 0x200000 && !(addr < 0x120 && (a->mem.s.ctl & 4)))
            ticalc68_lcd_snoop(&a->lcd, addr, value);
    }
    sync_lines(a);
}

void ticalc68_asic_write16(ticalc68_asic *a, uint64_t time, uint32_t addr, uint16_t value)
{
    addr &= 0xFFFFFE;
    ticalc68_asic_advance(a, time);
    if (in_io(addr)) {
        io_write(a, addr, (uint8_t)(value >> 8));
        io_write(a, addr + 1, (uint8_t)value);
    } else if (in_io2(addr)) {
        io2_write(a, addr - 0x700000, (uint8_t)(value >> 8));
        io2_write(a, addr - 0x700000 + 1, (uint8_t)value);
    } else if (ticalc68_mem_owns(&a->mem, addr)) {
        ticalc68_mem_write16(&a->mem, addr, value);
        if (addr < 0x200000 && !(addr < 0x120 && (a->mem.s.ctl & 4))) {
            ticalc68_lcd_snoop(&a->lcd, addr, (uint8_t)(value >> 8));
            ticalc68_lcd_snoop(&a->lcd, addr + 1, (uint8_t)value);
        }
    }
    sync_lines(a);
}

uint16_t ticalc68_asic_fetch16(ticalc68_asic *a, uint64_t time, uint32_t addr, bool supervisor)
{
    addr &= 0xFFFFFE;
    ticalc68_asic_advance(a, time);
    uint16_t v = 0;
    if (ticalc68_mem_owns(&a->mem, addr))
        v = ticalc68_mem_fetch(&a->mem, addr, supervisor);
    sync_lines(a);
    return v;
}

unsigned ticalc68_asic_irq_level(ticalc68_asic *a, uint64_t time)
{
    ticalc68_asic_advance(a, time);
    return ticalc68_irq_level(&a->irq);
}

void ticalc68_asic_iack(ticalc68_asic *a, unsigned level)
{
    ticalc68_irq_take(&a->irq, level);
}

bool ticalc68_asic_halted(const ticalc68_asic *a)
{
    return ticalc68_irq_halted(&a->irq);
}

unsigned ticalc68_asic_fault(const ticalc68_asic *a)
{
    return a->fault;
}

/// coverage: ticalc/m68k-registers 0x600003
unsigned ticalc68_asic_wait_states(const ticalc68_asic *a, bool ram)
{
    return ram ? 7u - (a->wait & 7u) : 7u - ((a->wait >> 4) & 7u);
}

void ticalc68_asic_set_on(ticalc68_asic *a, uint64_t time, bool pressed)
{
    ticalc68_asic_advance(a, time);
    if (ticalc68_keypad_set_on(&a->keypad, pressed))
        ticalc68_irq_raise(&a->irq, 6);
}

void ticalc68_asic_set_key(ticalc68_asic *a, uint64_t time, uint8_t code, bool pressed)
{
    ticalc68_asic_advance(a, time);
    if (ticalc68_keypad_set(&a->keypad, a->mask, code, pressed) && !a->irq.s.inhibit)
        ticalc68_irq_raise(&a->irq, 2);
}

void ticalc68_asic_link_remote(ticalc68_asic *a, uint64_t time, uint8_t low)
{
    ticalc68_asic_advance(a, time);
    ticalc68_link_set_remote(&a->link, low);
    sync_lines(a);
}

bool ticalc68_asic_link_deliver(ticalc68_asic *a, uint64_t time, uint8_t value)
{
    ticalc68_asic_advance(a, time);
    bool ok = ticalc68_link_deliver(&a->link, value);
    sync_lines(a);
    return ok;
}

bool ticalc68_asic_link_take_tx(ticalc68_asic *a, uint64_t time, uint8_t *value)
{
    ticalc68_asic_advance(a, time);
    bool ok = ticalc68_link_take_tx(&a->link, value);
    sync_lines(a);
    return ok;
}

void ticalc68_asic_link_error(ticalc68_asic *a, uint64_t time)
{
    ticalc68_asic_advance(a, time);
    ticalc68_link_set_error(&a->link);
    sync_lines(a);
}

void ticalc68_asic_set_battery(ticalc68_asic *a, uint32_t millivolts)
{
    a->battery_mv = millivolts;
}

void ticalc68_asic_frame(ticalc68_asic *a, uint64_t time, uint8_t *out)
{
    ticalc68_asic_advance(a, time);
    ticalc68_lcd_frame(&a->lcd, a->mem.ram, a->mem.s.screen_power, out);
}

unsigned ticalc68_asic_contrast(const ticalc68_asic *a)
{
    return ticalc68_lcd_contrast(&a->lcd, a->mem.s.misc);
}
