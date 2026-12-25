/**
 * @file ticalc_asic.c
 * @brief The port space and clock of the Z80 TI calculators; see ticalc_asic.h.
 *
 * Portions follow z80e (libz80e/src/ti/asic.c and hardware/status.c), MIT
 * license, Copyright (c) 2014-2020 The KnightOS Group; the notice is in
 * NOTICE.
 */
#include "ticalc_asic.h"

enum { BASE_HZ = 30000000, CRYSTAL_HZ = 32768 };

void ticalc_asic_init(ticalc_asic *a, ticalc_model model, uint8_t *flash, uint8_t *ram)
{
    a->model = model;
    a->time = 0;
    a->xtal_acc = 0;
    a->speed = 0;
    a->battery_level = 3;
    a->battery_code = 0;
    for (int i = 0; i < 4; i++)
        a->lcd_delay[i] = ticalc_is84(model) ? 0x0F : 0x0C;
    a->mem_delay = ticalc_is84(model) ? 0x45 : 0x44;
    a->lcd_wait = ticalc_is84(model) ? 0x4B : 0x4A;
    a->lcd_busy_until = 0;
    ticalc_mem_init(&a->mem, model, flash, ram);
    ticalc_irq_init(&a->irq, model);
    ticalc_ctimer_init(&a->ctimer);
    ticalc_lcd_init(&a->lcd);
    ticalc_keypad_init(&a->keypad);
    ticalc_link_init(&a->link, model);
    ticalc_rtc_init(&a->rtc);
}

static uint32_t wait_field(const ticalc_asic *a)
{
    switch (a->speed) {
    case 1:
        return a->lcd_wait & 3;
    case 2:
        return (a->lcd_wait >> 2) & 7;
    case 3:
        return (a->lcd_wait >> 5) & 7;
    default:
        return 0;
    }
}

void ticalc_asic_advance(ticalc_asic *a, uint64_t time)
{
    if (time <= a->time)
        return;
    uint64_t dt = time - a->time;
    a->time = time;
    a->xtal_acc += dt * (a->speed ? 2u : 5u) * CRYSTAL_HZ;
    uint64_t xt = a->xtal_acc / BASE_HZ;
    a->xtal_acc %= BASE_HZ;
    ticalc_irq_advance(&a->irq, dt, xt);
    if (!ticalc_basic(a->model)) {
        ticalc_ctimer_advance(&a->ctimer, dt, xt, a->speed ? wait_field(a) + 1 : 1);
        ticalc_rtc_advance(&a->rtc, xt);
    }
}

static void link_sync(ticalc_asic *a)
{
    if (ticalc_link_assist_irq(&a->link))
        ticalc_irq_link_event(&a->irq);
    else
        ticalc_irq_link_clear(&a->irq);
}

static bool unlisted(const ticalc_asic *a, uint8_t *port, bool *writable)
{
    uint8_t p = *port;
    *writable = true;
    if (ticalc_basic(a->model)) {
        if (p >= 0x08 && p <= 0x0F) {
            *port = p & 7;
            *writable = false;
        } else if (p == 0x12 || p == 0x13) {
            *port = (uint8_t)(p - 2);
        } else if (p == 0x15) {
            *port = 0x05;
            *writable = false;
        } else if (p >= 0x17) {
            *port = p & 7;
            *writable = false;
        }
    } else if (p >= 0x60 && p <= 0x7F) {
        *port = (uint8_t)(p - 0x20);
    }
    return true;
}

static uint8_t status_read(const ticalc_asic *a)
{
    bool basic = ticalc_basic(a->model);
    uint8_t v = 0;
    if (basic ? a->battery_level > 0 : (a->battery_code == 0 || a->battery_level >= a->battery_code))
        v |= 0x01;
    if (basic || a->time >= a->lcd_busy_until)
        v |= 0x02;
    if (a->mem.s.unlocked)
        v |= 0x04;
    if (basic)
        v |= (uint8_t)(a->mem.s.excl_select << 3);
    else {
        v |= 0xC0;
        if (ticalc_is84(a->model))
            v |= 0x20;
    }
    return v;
}

/// coverage: ticalc/ports 0x60 0x02 0x15 0x20 0x29 0x2A 0x2B 0x2C 0x2E 0x2F
uint8_t ticalc_asic_in(ticalc_asic *a, uint64_t time, uint8_t port)
{
    ticalc_asic_advance(a, time);
    bool basic = ticalc_basic(a->model);
    bool writable;
    uint8_t p = port;
    unlisted(a, &p, &writable);
    if (basic && (port == 0x14 || port == 0x16))
        p = 0x04;
    uint8_t v;
    if (ticalc_mem_port_read(&a->mem, p, &v))
        return v;
    switch (p) {
    case 0x00:
        return ticalc_link_read(&a->link);
    case 0x01:
        return ticalc_keypad_read(&a->keypad);
    case 0x02:
        return status_read(a);
    case 0x03:
        return ticalc_irq_read_mask(&a->irq);
    case 0x04:
        return (uint8_t)(ticalc_irq_read_status(&a->irq) | (basic ? 0 : ticalc_ctimer_flags(&a->ctimer)));
    case 0x05:
        return ticalc_link_read_assist83(&a->link);
    case 0x08:
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0D:
        if (basic)
            return 0;
        v = ticalc_link_assist_read(&a->link, p);
        link_sync(a);
        return v;
    case 0x10:
    case 0x12:
        return ticalc_lcd_read_status(&a->lcd);
    case 0x11:
    case 0x13:
        return ticalc_lcd_read_data(&a->lcd);
    case 0x15:
        return a->model == TICALC_83PSE ? 0x44 : 0x45;
    case 0x20:
        return a->speed;
    case 0x29:
    case 0x2A:
    case 0x2B:
    case 0x2C:
        return a->lcd_delay[p - 0x29];
    case 0x2D:
        return ticalc_ctimer_read(&a->ctimer, p);
    case 0x2E:
        return a->mem_delay;
    case 0x2F:
        return a->lcd_wait;
    default:
        break;
    }
    if (p >= 0x30 && p <= 0x38)
        return ticalc_ctimer_read(&a->ctimer, p);
    if (p >= 0x40 && p <= 0x48 && ticalc_is84(a->model))
        return ticalc_rtc_read(&a->rtc, p);
    return 0;
}

static void lcd_touch(ticalc_asic *a)
{
    if (a->speed)
        a->lcd_busy_until = a->time + 48 + 64u * wait_field(a);
}

void ticalc_asic_out(ticalc_asic *a, uint64_t time, uint8_t port, uint8_t value, uint16_t pc)
{
    ticalc_asic_advance(a, time);
    bool basic = ticalc_basic(a->model);
    bool writable;
    uint8_t p = port;
    unlisted(a, &p, &writable);
    if (!writable)
        return;
    switch (p) {
    case 0x00:
        ticalc_link_write(&a->link, value);
        return;
    case 0x01:
        ticalc_keypad_write(&a->keypad, value);
        return;
    case 0x02:
        ticalc_irq_write_ack(&a->irq, value);
        return;
    case 0x03:
        ticalc_irq_write_mask(&a->irq, value);
        return;
    case 0x04:
        ticalc_mem_port_write(&a->mem, 0x04, value, pc);
        ticalc_irq_write_control(&a->irq, value);
        if (!basic)
            a->battery_code = (value >> 6) & 3;
        return;
    case 0x08:
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0D:
        if (!basic) {
            ticalc_link_assist_write(&a->link, p, value);
            link_sync(a);
        }
        return;
    case 0x10:
    case 0x12:
        ticalc_lcd_write_command(&a->lcd, value);
        lcd_touch(a);
        return;
    case 0x11:
    case 0x13:
        ticalc_lcd_write_data(&a->lcd, value);
        lcd_touch(a);
        return;
    case 0x20:
        a->speed = value & 3;
        return;
    case 0x29:
    case 0x2A:
    case 0x2B:
    case 0x2C:
        a->lcd_delay[p - 0x29] = value;
        return;
    case 0x2D:
        ticalc_ctimer_write(&a->ctimer, p, value);
        return;
    case 0x2E:
        a->mem_delay = value;
        return;
    case 0x2F:
        a->lcd_wait = value;
        return;
    default:
        break;
    }
    if (ticalc_mem_port_write(&a->mem, p, value, pc))
        return;
    if (p >= 0x30 && p <= 0x38)
        ticalc_ctimer_write(&a->ctimer, p, value);
    else if (p >= 0x40 && p <= 0x44 && ticalc_is84(a->model))
        ticalc_rtc_write(&a->rtc, p, value);
}

bool ticalc_asic_irq(ticalc_asic *a, uint64_t time)
{
    ticalc_asic_advance(a, time);
    return ticalc_irq_line(&a->irq) || ticalc_ctimer_line(&a->ctimer);
}

uint32_t ticalc_asic_io_cost(const ticalc_asic *a, uint8_t port)
{
    if (ticalc_basic(a->model) || port < 0x10 || port > 0x13)
        return 0;
    return (a->lcd_delay[a->speed] + 2u) / 4u;
}

uint32_t ticalc_asic_mem_wait(const ticalc_asic *a, enum ticalc_wait_kind kind)
{
    if (ticalc_basic(a->model))
        return 0;
    uint8_t enable = a->lcd_delay[a->speed];
    bool flash = kind < TICALC_WAIT_RAM_OPCODE;
    if (!(enable & (flash ? 1 : 2)))
        return 0;
    return (a->mem_delay >> kind) & 1u;
}

void ticalc_asic_set_on(ticalc_asic *a, uint64_t time, bool pressed)
{
    ticalc_asic_advance(a, time);
    ticalc_irq_set_on(&a->irq, pressed);
}

void ticalc_asic_set_key(ticalc_asic *a, uint64_t time, uint8_t code, bool pressed)
{
    ticalc_asic_advance(a, time);
    ticalc_keypad_set(&a->keypad, code, pressed);
}

void ticalc_asic_link_remote(ticalc_asic *a, uint64_t time, uint8_t low)
{
    ticalc_asic_advance(a, time);
    if (ticalc_link_set_remote(&a->link, low))
        ticalc_irq_link_event(&a->irq);
}

bool ticalc_asic_link_deliver(ticalc_asic *a, uint64_t time, uint8_t value)
{
    ticalc_asic_advance(a, time);
    if (ticalc_basic(a->model))
        return ticalc_link_deliver83(&a->link, value);
    bool ok = ticalc_link_deliver(&a->link, value);
    link_sync(a);
    return ok;
}

bool ticalc_asic_link_take_tx(ticalc_asic *a, uint64_t time, uint8_t *value)
{
    ticalc_asic_advance(a, time);
    bool ok = ticalc_link_take_tx(&a->link, value);
    link_sync(a);
    return ok;
}

void ticalc_asic_set_battery(ticalc_asic *a, uint8_t level)
{
    a->battery_level = level;
}
