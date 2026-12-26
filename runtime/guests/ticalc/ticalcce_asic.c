/**
 * @file ticalcce_asic.c
 * @brief The TI-84 Plus CE system ports and device wiring; see ticalcce_asic.h.
 */
#include "ticalcce_asic.h"

#include "ticalcce_reg.h"

#include <string.h>

enum { P0006_USB = 1, P0006_LCD = 2, P0006_UNLOCK = 4, P0028_RW = 4, P0028_UNLOCKED = 8 };

void ticalcce_asic_init(ticalcce_asic *a, ticalc_model model, bool serial_flash, uint8_t *flash, uint8_t *ram)
{
    memset(a, 0, sizeof *a);
    a->model = model;
    ticalcce_flash_init(&a->flash, serial_flash);
    ticalcce_mem_init(&a->mem, flash, ram, &a->flash);
    ticalcce_irq_init(&a->irq);
    ticalcce_timer_init(&a->timer);
    ticalcce_wdt_init(&a->wdt);
    ticalcce_rtc_init(&a->rtc);
    ticalcce_lcd_init(&a->lcd);
    ticalcce_keypad_init(&a->keypad);
    ticalcce_spi_init(&a->spi);
    ticalcce_backlight_init(&a->backlight);
    ticalcce_sha_init(&a->sha);
    a->ctl[0x00] = 0x03;
    a->ctl[0x01] = 0x03;
    a->ctl[0x05] = 0x76;
    a->ctl[0x06] = 0x03;
    a->ctl[0x07] = 0xB7;
    a->ctl[0x08] = 0x7F;
    a->ctl[0x09] = 0x37;
    a->ctl[0x0A] = 0xFD;
    a->ctl[0x0B] = 0xF8;
    a->ctl[0x0D] = 0xFF;
    a->ctl[0x0E] = 0x0A;
    a->ctl[0x0F] = 0x42;
    a->ctl[0x2A] = 0x70;
    a->ctl[0x2B] = 0xFE;
    a->privileged_limit = 0xA7;
    a->prot_lo = 0xD1887C;
    a->prot_hi = 0xD1887C;
    ticalcce_irq_set_line(&a->irq, TICALCCE_IRQ_ALWAYS, true);
}

uint32_t ticalcce_asic_cpu_hz(const ticalcce_asic *a)
{
    return ticalc_ce_cpu_hz(a->ctl[0x01] & 3u);
}

bool ticalcce_asic_flash_unlocked(const ticalcce_asic *a)
{
    return (a->ctl[0x28] & (P0028_RW | P0028_UNLOCKED)) == (P0028_RW | P0028_UNLOCKED);
}

bool ticalcce_asic_privileged(const ticalcce_asic *a, uint32_t pc)
{
    pc &= 0xFFFFFF;
    if (pc <= a->privileged_limit)
        return true;
    return a->prot_lo <= a->prot_hi && pc >= a->prot_lo && pc <= a->prot_hi;
}

static bool lcd_powered(const ticalcce_asic *a)
{
    return (a->ctl[0x0D] & 2) != 0;
}

static void nmi(ticalcce_asic *a, uint8_t status_bit)
{
    a->events |= TICALCCE_EVENT_NMI;
    a->ctl[0x3D] |= status_bit;
}

static const uint16_t os_divisor[4] = {74, 154, 218, 314};

void ticalcce_asic_advance(ticalcce_asic *a, uint64_t cycles)
{
    uint32_t hz = ticalcce_asic_cpu_hz(a);
    ticalcce_timer_advance(&a->timer, cycles, hz);
    ticalcce_wdt_advance(&a->wdt, cycles, hz);
    ticalcce_rtc_advance(&a->rtc, cycles, hz);
    ticalcce_keypad_advance(&a->keypad, cycles, hz);
    ticalcce_spi_advance(&a->spi, cycles, hz);
    if (lcd_powered(a))
        ticalcce_lcd_advance(&a->lcd, cycles, hz);
    a->os_acc += cycles * 32768u;
    a->os_ticks += a->os_acc / hz;
    a->os_acc %= hz;
    uint64_t period = os_divisor[a->ctl[0x00] & 3];
    if (a->os_ticks >= period) {
        a->os_ticks %= period;
        ticalcce_irq_pulse(&a->irq, TICALCCE_IRQ_OS_TIMER);
    }
    for (unsigned n = 0; n < 3; n++)
        ticalcce_irq_set_line(&a->irq, TICALCCE_IRQ_TIMER1 + n, ticalcce_timer_line(&a->timer, n));
    ticalcce_irq_set_line(&a->irq, TICALCCE_IRQ_KEYPAD, ticalcce_keypad_line(&a->keypad));
    ticalcce_irq_set_line(&a->irq, TICALCCE_IRQ_LCD, lcd_powered(a) && ticalcce_lcd_line(&a->lcd));
    ticalcce_irq_set_line(&a->irq, TICALCCE_IRQ_RTC, ticalcce_rtc_line(&a->rtc));
    ticalcce_irq_set_line(&a->irq, TICALCCE_IRQ_SPI, ticalcce_spi_line(&a->spi));
    unsigned w = ticalcce_wdt_take(&a->wdt);
    if (w & TICALCCE_WDT_RESET)
        a->events |= TICALCCE_EVENT_RESET;
    if (w & TICALCCE_WDT_NMI)
        a->events |= TICALCCE_EVENT_NMI;
    if (ticalcce_flash_take_crash(&a->flash))
        a->events |= TICALCCE_EVENT_RESET;
}

static bool block_open(const ticalcce_asic *a, unsigned block, bool write)
{
    uint8_t p5 = a->ctl[0x05], p6 = a->ctl[0x06];
    switch (block) {
    case 1:
    case 5:
    case 6:
    case 7:
    case 8:
        return true;
    case 2:
        return (p6 & P0006_UNLOCK) != 0;
    case 4:
        return (p6 & P0006_LCD) && lcd_powered(a);
    case 10:
        return !write || (p5 & 0x20);
    case 11:
        return (p5 & 0x10) != 0;
    case 13:
        return (p5 & 0x04) != 0;
    default:
        return false;
    }
}

static uint8_t io_read(ticalcce_asic *a, uint16_t port, uint32_t pc)
{
    unsigned block = port >> 12, off = port & 0xFFF;
    if (!block_open(a, block, false))
        return 0;
    switch (block) {
    case 1:
        return ticalcce_flash_read(&a->flash, off);
    case 2:
        return ticalcce_asic_privileged(a, pc) ? ticalcce_sha_read(&a->sha, off) : 0;
    case 4:
        return ticalcce_lcd_read(&a->lcd, off);
    case 5:
        return ticalcce_irq_read(&a->irq, off);
    case 6:
        return ticalcce_wdt_read(&a->wdt, off);
    case 7:
        return ticalcce_timer_read(&a->timer, off);
    case 8:
        return ticalcce_rtc_read(&a->rtc, off);
    case 10:
        return ticalcce_keypad_read(&a->keypad, off);
    case 11:
        return ticalcce_backlight_read(&a->backlight, off);
    case 13:
        return ticalcce_spi_read(&a->spi, off);
    default:
        return 0;
    }
}

static void io_write(ticalcce_asic *a, uint16_t port, uint8_t value, uint32_t pc)
{
    unsigned block = port >> 12, off = port & 0xFFF;
    if (!block_open(a, block, true))
        return;
    switch (block) {
    case 1:
        ticalcce_flash_write(&a->flash, a->mem.flash, off, value, ticalcce_asic_flash_unlocked(a));
        break;
    case 2:
        if (ticalcce_asic_privileged(a, pc))
            ticalcce_sha_write(&a->sha, off, value, ticalcce_asic_flash_unlocked(a));
        break;
    case 4:
        ticalcce_lcd_write(&a->lcd, off, value);
        break;
    case 5:
        ticalcce_irq_write(&a->irq, off, value);
        break;
    case 6:
        ticalcce_wdt_write(&a->wdt, off, value);
        break;
    case 7:
        ticalcce_timer_write(&a->timer, off, value);
        break;
    case 8:
        ticalcce_rtc_write(&a->rtc, off, value, ticalcce_asic_cpu_hz(a));
        break;
    case 10:
        ticalcce_keypad_write(&a->keypad, off, value);
        break;
    case 11:
        ticalcce_backlight_write(&a->backlight, off, value);
        break;
    case 13:
        ticalcce_spi_write(&a->spi, off, value);
        break;
    default:
        break;
    }
}

/// coverage: ticalc/ce-registers ctl 0x0000 0x0001 0x0002 0x0003 0x0005 0x0006 0x0007 0x0008 0x0009 0x000A 0x000B 0x000C 0x000D 0x000F 0x001D 0x0020 0x0028 0x003A 0x003D
static uint8_t control_read(const ticalcce_asic *a, unsigned p)
{
    const uint8_t *c = a->ctl;
    switch (p) {
    case 0x00:
        return c[0] & 0x83;
    case 0x01:
        return c[1] & 0x13;
    case 0x02:
        return a->battery;
    case 0x03:
        return (uint8_t)(ticalc_ce_hardware_id(a->model) | (a->flash.serial ? 0x10 : 0));
    case 0x05:
        return c[5] & 0x7F;
    case 0x06:
        return (uint8_t)((c[6] & 7) | (ticalcce_asic_flash_unlocked(a) ? 0x10 : 0));
    case 0x07:
    case 0x08:
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0E:
    case 0x0F:
        return c[p];
    case 0x0D:
        return (uint8_t)((c[0x0D] & 0xF) | (c[0x0D] & 0xF) << 4);
    case 0x1C:
        return 0x80;
    case 0x1D:
    case 0x1E:
    case 0x1F:
        return ticalcce_get8(a->privileged_limit, p - 0x1D);
    case 0x20:
    case 0x21:
    case 0x22:
        return ticalcce_get8(a->prot_lo, p - 0x20);
    case 0x23:
    case 0x24:
    case 0x25:
        return ticalcce_get8(a->prot_hi, p - 0x23);
    case 0x28:
        return c[0x28] & 0x0D;
    case 0x29:
        return c[0x29] & 1;
    case 0x3A:
    case 0x3B:
    case 0x3C:
        return ticalcce_get8(a->stack_addr, p - 0x3A);
    case 0x3D:
        return c[0x3D];
    default:
        return (p >= 0x2A && p <= 0x39) ? c[p] : 0;
    }
}

static void control_write(ticalcce_asic *a, unsigned p, uint8_t v)
{
    uint8_t *c = a->ctl;
    switch (p) {
    case 0x00:
        c[0] = v & 0x83;
        if (v & 0x10)
            a->events |= TICALCCE_EVENT_RESET;
        if (v & 0x40)
            a->events |= TICALCCE_EVENT_POWER_OFF;
        break;
    case 0x01:
        c[1] = v & 0x13;
        break;
    case 0x05:
        c[5] = v & 0x7F;
        break;
    case 0x06:
        if ((c[6] & P0006_UNLOCK) && !(v & P0006_UNLOCK))
            c[0x28] &= (uint8_t)~P0028_UNLOCKED;
        c[6] = v & 7;
        break;
    case 0x07:
    case 0x09:
    case 0x0A:
    case 0x0C:
    case 0x0E:
        c[p] = v;
        break;
    case 0x0D:
        if ((c[0x0D] & 2) && !(v & 2))
            ticalcce_lcd_init(&a->lcd);
        c[0x0D] = v & 0xF;
        break;
    case 0x0F:
        c[0x0F] = (uint8_t)((c[0x0F] & 0xFC) | (v & 3));
        break;
    case 0x1D:
    case 0x1E:
    case 0x1F:
        a->privileged_limit = ticalcce_put8(a->privileged_limit, p - 0x1D, v);
        break;
    case 0x20:
    case 0x21:
    case 0x22:
        a->prot_lo = ticalcce_put8(a->prot_lo, p - 0x20, v);
        break;
    case 0x23:
    case 0x24:
    case 0x25:
        a->prot_hi = ticalcce_put8(a->prot_hi, p - 0x23, v);
        break;
    case 0x28:
        c[0x28] = (uint8_t)((v & (1 | P0028_RW)) | (c[0x28] & P0028_UNLOCKED & v));
        break;
    case 0x29:
        c[0x29] = v & 1;
        break;
    case 0x3A:
    case 0x3B:
    case 0x3C:
        a->stack_addr = ticalcce_put8(a->stack_addr, p - 0x3A, v);
        break;
    case 0x3E:
        c[0x3D] &= (uint8_t)~v;
        break;
    default:
        if (p >= 0x2A && p <= 0x39)
            c[p] = v;
        break;
    }
}

uint8_t ticalcce_asic_in(ticalcce_asic *a, uint16_t port, uint32_t pc)
{
    if (!ticalcce_asic_privileged(a, pc))
        return 0;
    port = ticalcce_port_fold(port);
    return (port >> 12) == 0 ? control_read(a, port) : io_read(a, port, pc);
}

void ticalcce_asic_out(ticalcce_asic *a, uint16_t port, uint8_t value, uint32_t pc)
{
    if (!ticalcce_asic_privileged(a, pc)) {
        nmi(a, 2);
        return;
    }
    port = ticalcce_port_fold(port);
    if ((port >> 12) == 0)
        control_write(a, port, value);
    else
        io_write(a, port, value, pc);
}

uint8_t ticalcce_asic_read(ticalcce_asic *a, uint32_t addr, uint32_t pc, unsigned *wait)
{
    addr &= 0xFFFFFF;
    if (addr >= 0xE00000) {
        int32_t port = ticalcce_io_port(addr);
        if (wait)
            *wait = ticalcce_io_wait(addr);
        return port < 0 ? 0 : io_read(a, (uint16_t)port, pc);
    }
    uint8_t v = ticalcce_mem_read(&a->mem, addr, wait);
    if (!ticalcce_asic_privileged(a, pc) && a->prot_lo <= a->prot_hi && addr >= a->prot_lo && addr <= a->prot_hi)
        return 0;
    return v;
}

void ticalcce_asic_write(ticalcce_asic *a, uint32_t addr, uint8_t value, uint32_t pc, unsigned *wait)
{
    addr &= 0xFFFFFF;
    if (addr >= 0xE00000) {
        int32_t port = ticalcce_io_port(addr);
        if (wait)
            *wait = ticalcce_io_wait(addr);
        if (port >= 0)
            io_write(a, (uint16_t)port, value, pc);
        return;
    }
    if (!ticalcce_asic_privileged(a, pc) && a->prot_lo <= a->prot_hi && addr >= a->prot_lo && addr <= a->prot_hi) {
        nmi(a, 2);
        return;
    }
    ticalcce_mem_write(&a->mem, addr, value, ticalcce_asic_flash_unlocked(a), wait);
    if (addr == a->stack_addr)
        nmi(a, 1);
}

void ticalcce_asic_note_exec(ticalcce_asic *a, uint32_t pc)
{
    if (!ticalcce_asic_privileged(a, pc))
        a->ctl[0x28] &= (uint8_t)~P0028_UNLOCKED;
}

void ticalcce_asic_flash_unlock_seen(ticalcce_asic *a)
{
    if (a->ctl[0x06] & P0006_UNLOCK)
        a->ctl[0x28] |= P0028_UNLOCKED;
}

void ticalcce_asic_interrupt_taken(ticalcce_asic *a)
{
    a->ctl[0x06] &= (uint8_t)~P0006_UNLOCK;
    a->ctl[0x28] &= (uint8_t)~P0028_UNLOCKED;
}

void ticalcce_asic_set_on(ticalcce_asic *a, bool pressed)
{
    ticalcce_irq_set_line(&a->irq, TICALCCE_IRQ_ON, pressed);
}

void ticalcce_asic_set_key(ticalcce_asic *a, uint8_t code, bool pressed)
{
    ticalcce_keypad_set(&a->keypad, code, pressed);
}

bool ticalcce_asic_irq_line(const ticalcce_asic *a)
{
    return ticalcce_irq_line(&a->irq);
}

unsigned ticalcce_asic_take_events(ticalcce_asic *a)
{
    unsigned e = a->events;
    a->events = 0;
    return e;
}

void ticalcce_asic_frame(const ticalcce_asic *a, uint16_t *out)
{
    if (!lcd_powered(a)) {
        memset(out, 0, (size_t)TICALCCE_LCD_WIDTH * TICALCCE_LCD_HEIGHT * sizeof *out);
        return;
    }
    ticalcce_lcd_frame(&a->lcd, a->mem.ram, TICALCCE_RAM_SIZE, out);
}
