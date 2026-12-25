/**
 * @file odyssey2.c
 * @brief The Odyssey 2 / Videopac machine: program space, the external data
 * bus, ports, the keyboard and joystick scan, T1 and INT, and the MCS-48
 * runtime's hooks. The bus decode follows MAME's src/mame/philips/odyssey2.cpp
 * (BSD-3-Clause, copyright Peter Trauner, Wilbert Pol, hap; see NOTICE).
 */
#include "odyssey2.h"

#include <string.h>

static void map_cart(odyssey2 *m)
{
    for (uint16_t a = 0x0400u; a < 0x1000u; a++)
        m->mem[a] = o2_cart_rom(&m->cart, a);
}

static uint8_t bus_movx_read(void *o, uint8_t addr, uint64_t now) { return odyssey2_movx_read(o, addr, now); }

static void bus_movx_write(void *o, uint8_t addr, uint8_t value, uint64_t now)
{
    odyssey2_movx_write(o, addr, value, now);
}

static uint8_t bus_port_in(void *o, unsigned port, uint64_t now) { return odyssey2_port_in(o, port, now); }

static void bus_port_out(void *o, unsigned port, uint8_t value, uint64_t now)
{
    odyssey2_port_out(o, port, value, now);
}

static uint8_t bus_test(void *o, unsigned pin, uint64_t now) { return odyssey2_test(o, pin, now); }

static uint8_t bus_int(void *o, uint64_t now)
{
    odyssey2_catch_up(o, now);
    return odyssey2_int_pin(o) ? 1u : 0u;
}

static uint8_t ints_pin(void *o) { return odyssey2_int_pin(o) ? 1u : 0u; }

static uint8_t ints_t1(void *o)
{
    odyssey2 *m = o;
    return (uint8_t)(o2_vdc_vblank(&m->vdc) || o2_vdc_hblank(&m->vdc));
}

int odyssey2_init(odyssey2 *m, uint8_t *mem, const uint8_t *bios, size_t bios_len, const uint8_t *charset,
                  const uint8_t *rom, size_t rom_len, o2_board board, o2_region region, uint32_t audio_rate)
{
    if (!mem || !bios || bios_len != O2_BIOS_SIZE || !charset)
        return -1;
    memset(m, 0, sizeof *m);
    if (o2_cart_init(&m->cart, board, rom, rom_len) != 0)
        return -1;
    m->region = region;
    if (region == O2_PAL) {
        m->ppc = O2_PX_PAL;
        m->hz_num = 5911492u;
        m->hz_den = 15u;
    } else {
        m->ppc = O2_PX_NTSC;
        m->hz_num = 715909u;
        m->hz_den = 2u;
    }
    o2_vdc_init(&m->vdc, region == O2_PAL ? O2_VDC_8245 : O2_VDC_8244, charset, audio_rate);
    m->mem = mem;
    memset(mem, 0, RL_MCS48_WINDOW);
    memcpy(mem, bios, O2_BIOS_SIZE);
    m->p1 = 0xFF;
    m->p2 = 0xFF;
    o2_cart_p1(&m->cart, m->p1);
    o2_cart_p2(&m->cart, m->p2);
    map_cart(m);
    o2_vdc_set_lum(&m->vdc, (uint8_t)(~m->p1 >> 4 & 8u));
    m->bus.opaque = m;
    m->bus.movx_read = bus_movx_read;
    m->bus.movx_write = bus_movx_write;
    m->bus.port_in = bus_port_in;
    m->bus.port_out = bus_port_out;
    m->bus.test = bus_test;
    m->bus.int_pin = bus_int;
    m->ints.opaque = m;
    m->ints.int_pin = ints_pin;
    m->ints.t1 = ints_t1;
    return 0;
}

void odyssey2_catch_up(odyssey2 *m, uint64_t now)
{
    if (now <= m->now)
        return;
    m->now = now;
    o2_vdc_advance(&m->vdc, now * m->ppc);
}

uint64_t odyssey2_next_event(const odyssey2 *m)
{
    uint64_t px = o2_vdc_next_event(&m->vdc);
    return (px + m->ppc - 1u) / m->ppc;
}

uint64_t odyssey2_frame_start(const odyssey2 *m, uint64_t k)
{
    uint64_t px = k * o2_vdc_frame_pixels(&m->vdc);
    return (px + m->ppc - 1u) / m->ppc;
}

uint8_t odyssey2_movx_read(odyssey2 *m, uint8_t addr, uint64_t now)
{
    odyssey2_catch_up(m, now);
    uint8_t data = o2_cart_io_read(&m->cart, addr);
    if (!(m->p1 & 0x10u) && !(addr & 0x80u))
        data &= m->ram[addr];
    if ((m->p1 & 0x48u) == 0)
        data &= o2_vdc_read(&m->vdc, addr);
    return data;
}

void odyssey2_movx_write(odyssey2 *m, uint8_t addr, uint8_t value, uint64_t now)
{
    odyssey2_catch_up(m, now);
    if (!(m->p1 & 0x40u)) {
        uint8_t before = m->cart.latch;
        o2_cart_io_write(&m->cart, addr, value);
        if (m->cart.latch != before)
            map_cart(m);
        if (!(m->p1 & 0x10u) && !(addr & 0x80u))
            m->ram[addr] = value;
    }
    if (!(m->p1 & 0x08u))
        o2_vdc_write(&m->vdc, addr, value);
}

static uint8_t lowest_key(uint8_t row)
{
    for (uint8_t k = 0; k < 8; k++)
        if (row >> k & 1u)
            return k;
    return 8;
}

uint8_t odyssey2_port_in(odyssey2 *m, unsigned port, uint64_t now)
{
    odyssey2_catch_up(m, now);
    uint8_t data = 0xFF;
    switch (port) {
    case 0:
        if (!(m->p1 & 0x04u)) {
            uint8_t sel = m->p2 & 7u;
            if (sel < 2)
                data &= (uint8_t)~m->sticks[sel];
        }
        return data;
    case 1: return m->p1;
    case 2:
        if (!(m->p1 & 0x04u)) {
            uint8_t k = lowest_key(m->keys[m->p2 & 7u]);
            if (k < 8)
                data &= (uint8_t)(k << 5 | 0x0Fu);
        }
        return data;
    default: return 0xFF;
    }
}

void odyssey2_port_out(odyssey2 *m, unsigned port, uint8_t value, uint64_t now)
{
    odyssey2_catch_up(m, now);
    if (port == 1) {
        uint8_t old_cart = m->cart.p1;
        if ((m->p1 ^ value) & 0x80u)
            o2_vdc_set_lum(&m->vdc, (uint8_t)(~value >> 4 & 8u));
        m->p1 = value;
        o2_cart_p1(&m->cart, value);
        if (m->cart.p1 != old_cart)
            map_cart(m);
    } else if (port == 2) {
        m->p2 = value;
        o2_cart_p2(&m->cart, value);
    }
}

uint8_t odyssey2_test(odyssey2 *m, unsigned pin, uint64_t now)
{
    odyssey2_catch_up(m, now);
    if (pin == 1)
        return ints_t1(m);
    return 0;
}

bool odyssey2_int_pin(const odyssey2 *m) { return m->vdc.irq != 0; }

void odyssey2_set_input(odyssey2 *m, uint64_t now, const uint8_t keys[8], uint8_t left, uint8_t right)
{
    odyssey2_catch_up(m, now);
    memcpy(m->keys, keys, sizeof m->keys);
    m->sticks[0] = (uint8_t)(left & 0x1Fu);
    m->sticks[1] = (uint8_t)(right & 0x1Fu);
}

const rl_mcs48_bus *odyssey2_bus(const odyssey2 *m) { return &m->bus; }

const rl_mcs48_ints *odyssey2_ints(const odyssey2 *m) { return &m->ints; }

void odyssey2_render(const odyssey2 *m, uint32_t *out, uint32_t stride) { o2_vdc_render(&m->vdc, out, stride); }

size_t odyssey2_audio_take(odyssey2 *m, uint64_t now, int16_t *out, size_t max)
{
    odyssey2_catch_up(m, now);
    return o2_vdc_audio_take(&m->vdc, out, max);
}
