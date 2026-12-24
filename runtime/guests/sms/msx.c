/**
 * @file msx.c
 * @brief The MSX1 machine: slots and subslots, the BIOS and RAM, the
 * cartridge boards, the PPI keyboard and the AY joystick ports.
 *
 * Ported from ares (msx/cpu/memory.cpp, msx/cpu/cpu.cpp,
 * msx/cartridge/board/linear.cpp, asc8.cpp, asc16.cpp, konami.cpp,
 * konami-scc.cpp, msx/psg/psg.cpp, msx/controller/mux.cpp,
 * msx/controller/gamepad/gamepad.cpp and msx/keyboard/keyboard.cpp). It
 * carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "msx.h"

#include <stdlib.h>
#include <string.h>

#include "sms.h"

/** @brief The plain board's first page: the AB header's rule of relift-sms-formats (msx.rs). */
static uint8_t auto_page(const uint8_t *rom, size_t len)
{
    if (len >= 0x10000)
        return 0;
    bool ab0 = len >= 16 && rom[0] == 'A' && rom[1] == 'B';
    if (!ab0)
        return len == 0xC000 && rom[0x4000] == 'A' && rom[0x4001] == 'B' ? 0 : 1;
    unsigned n = 0, high = 0;
    for (unsigned i = 2; i < 10; i += 2) {
        uint16_t p = (uint16_t)(rom[i] | rom[i + 1] << 8);
        if (!p)
            continue;
        n++;
        high += p >= 0x8000 && p < 0xC000;
    }
    return n && n == high ? 2 : 1;
}

static uint8_t load_page(sms_msx_load load, const uint8_t *rom, size_t len)
{
    return load == SMS_MSX_LOAD_AUTO ? auto_page(rom, len) : (uint8_t)(load - 1);
}

static uint8_t m_sram_read(const sms_msx_cart *c, uint32_t a) { return c->sram->msx.sram_read(c->sram, a); }

static void m_sram_write(sms_msx_cart *c, uint32_t a, uint8_t d) { c->sram->msx.sram_write(c->sram, a, d); }

static bool sram_board(const sms_msx_cart *c)
{
    return c->mapper == SMS_MAPPER_ASCII8_SRAM || c->mapper == SMS_MAPPER_ASCII16_SRAM;
}

/** @brief Whether bank register r of an SRAM board maps the SRAM. */
static bool sram_mapped(const sms_msx_cart *c, unsigned r)
{
    return c->sram && (c->bank[r] & c->sram_bit);
}

static void cart_sram_setup(struct sms *m)
{
    sms_msx_cart *c = &m->msx.cart[0];
    if (!sram_board(c))
        return;
    bool a8 = c->mapper == SMS_MAPPER_ASCII8_SRAM;
    c->sram = m;
    c->sram_mask = a8 ? 0x1FFFu : 0x7FFu;
    c->sram_bit = a8 ? (c->rom_mask + 1u) >> 13 : 0x10u;
    if (!c->sram_bit)
        c->sram_bit = 1;
    m->cart_ram_mask = c->sram_mask;
    for (uint32_t i = 0; i <= c->sram_mask; i++)
        m->msx.sram_write(m, i, 0xFF);
    m->cart_ram_dirty = false;
}

static void cart_power(sms_msx_cart *c)
{
    static const uint8_t konami[4] = {0, 1, 0, 0}, scc[4] = {0, 1, 2, 3};
    memset(c->bank, 0, sizeof c->bank);
    if (c->mapper == SMS_MAPPER_KONAMI)
        memcpy(c->bank, konami, sizeof c->bank);
    else if (c->mapper == SMS_MAPPER_KONAMI_SCC)
        memcpy(c->bank, scc, sizeof c->bank);
}

static uint8_t ay_read_port(void *user, unsigned port);
static void ay_write_port(void *user, unsigned port, uint8_t data);

static uint8_t *pad_copy(const uint8_t *rom, size_t len, uint32_t *mask)
{
    uint32_t size = 1;
    while (size < len)
        size <<= 1;
    uint8_t *p = malloc(size);
    if (!p)
        return NULL;
    memcpy(p, rom, len);
    for (uint32_t a = (uint32_t)len; a < size; a++)
        p[a] = p[a % len];
    *mask = size - 1u;
    return p;
}

int sms_msx_init(struct sms *m, const uint8_t *bios, size_t bios_len, const sms_msx_config *cfg)
{
    static const sms_msx_config none = {0};
    if (!cfg)
        cfg = &none;
    sms_msx *x = &m->msx;
    memset(x->ram, 0xFF, sizeof x->ram);
    memset(x->bios, 0xFF, sizeof x->bios);
    if (bios && bios_len)
        memcpy(x->bios, bios, bios_len < sizeof x->bios ? bios_len : sizeof x->bios);
    static const uint8_t device[4] = {SMS_MSX_BIOS, SMS_MSX_CART1, SMS_MSX_CART2, SMS_MSX_RAM};
    x->expanded = cfg->expanded & 15u;
    x->primary = 0xE4;
    for (unsigned p = 0; p < 4; p++)
        x->layout[p][0] = device[p];
    if (m->rom_size) {
        x->cart[0] = (sms_msx_cart){.rom = m->rom, .rom_mask = m->rom_mask, .rom_size = m->rom_size, .mapper = m->mapper};
        x->cart[0].base_page = load_page(cfg->load, m->rom, m->rom_size);
        cart_power(&x->cart[0]);
        cart_sram_setup(m);
    }
    if (cfg->cart2 && cfg->cart2_len) {
        uint32_t mask;
        x->cart2 = pad_copy(cfg->cart2, cfg->cart2_len, &mask);
        if (!x->cart2)
            return -1;
        x->cart[1] = (sms_msx_cart){.rom = x->cart2, .rom_mask = mask, .rom_size = (uint32_t)cfg->cart2_len,
                                    .mapper = cfg->cart2_mapper};
        x->cart[1].base_page = load_page(cfg->cart2_load, cfg->cart2, cfg->cart2_len);
        cart_power(&x->cart[1]);
    }
    sms_ppi_reset(&x->ppi);
    sms_ay_reset(&x->ay);
    sms_ay_set_ports(&x->ay, ay_read_port, ay_write_port, m);
    x->m1_wait = cfg->no_m1_wait ? 0 : 1;
    return 0;
}

void sms_msx_free(struct sms *m)
{
    free(m->msx.cart2);
    m->msx.cart2 = NULL;
    m->msx.cart[1].rom = NULL;
}

/** @brief The 8 KiB unit of a cartridge at addr, or -1 for open bus. */
static int32_t cart_unit(const sms_msx_cart *c, uint16_t a)
{
    if (!c->rom)
        return -1;
    unsigned half = a >> 13;
    switch (c->mapper) {
    case SMS_MAPPER_ASCII8_SRAM:
        if (sram_mapped(c, ((half + 6u) & 7u) & 3u))
            return -1;
        return c->bank[((half + 6u) & 7u) & 3u];
    case SMS_MAPPER_ASCII16_SRAM:
        if (sram_mapped(c, ((a >> 14) + 1u) & 1u))
            return -1;
        return c->bank[((a >> 14) + 1u) & 1u] * 2 + (half & 1u);
    case SMS_MAPPER_ASCII8:
    case SMS_MAPPER_KONAMI_SCC:
        return c->bank[((half + 6u) & 7u) & 3u];
    case SMS_MAPPER_ASCII16:
        return c->bank[((a >> 14) + 1u) & 1u] * 2 + (half & 1u);
    case SMS_MAPPER_KONAMI:
        return half >= 2 && half <= 5 ? c->bank[half - 2u] : -1;
    default: {
        uint32_t off = (uint32_t)(uint16_t)(a - c->base_page * 0x4000u);
        if (c->rom_size <= 0x2000)
            return (a >> 14) == c->base_page ? 0 : -1;
        return off < c->rom_size ? (int32_t)(off >> 13) : -1;
    }
    }
}

static uint8_t cart_peek(const sms_msx_cart *c, uint16_t a)
{
    if (c->sram && c->rom) {
        bool a8 = c->mapper == SMS_MAPPER_ASCII8_SRAM;
        if (sram_mapped(c, a8 ? (((a >> 13) + 6u) & 7u) & 3u : ((a >> 14) + 1u) & 1u))
            return m_sram_read(c, a & c->sram_mask);
    }
    int32_t u = cart_unit(c, a);
    if (u < 0)
        return 0xFF;
    return c->rom[((uint32_t)u << 13 | (a & 0x1FFFu)) & c->rom_mask];
}

static void cart_sram_store(sms_msx_cart *c, uint16_t a, uint8_t data)
{
    m_sram_write(c, a & c->sram_mask, data);
}

static void cart_write(sms_msx_cart *c, uint16_t a, uint8_t data)
{
    if (!c->rom)
        return;
    switch (c->mapper) {
    case SMS_MAPPER_ASCII8_SRAM:
        if (a >= 0x8000 && a <= 0xBFFF && sram_mapped(c, (a >> 13) - 2u)) {
            cart_sram_store(c, a, data);
            return;
        }
        if (a >= 0x6000 && a <= 0x7FFF)
            c->bank[(a >> 11) & 3u] = data;
        return;
    case SMS_MAPPER_ASCII16_SRAM:
        if (a >= 0x8000 && a <= 0xBFFF && sram_mapped(c, 1)) {
            cart_sram_store(c, a, data);
            return;
        }
        if (a >= 0x6000 && a <= 0x67FF)
            c->bank[0] = data;
        else if (a >= 0x7000 && a <= 0x77FF)
            c->bank[1] = data;
        return;
    case SMS_MAPPER_ASCII8:
        if (a >= 0x6000 && a <= 0x7FFF)
            c->bank[(a >> 11) & 3u] = data;
        return;
    case SMS_MAPPER_ASCII16:
        if (a >= 0x6000 && a <= 0x6FFF)
            c->bank[0] = data;
        else if (a >= 0x7000 && a <= 0xBFFF)
            c->bank[1] = data;
        return;
    case SMS_MAPPER_KONAMI: {
        unsigned half = a >> 13;
        if (half == 2)
            c->bank[0] = 0;
        else if (half >= 3 && half <= 5)
            c->bank[half - 2u] = data;
        return;
    }
    case SMS_MAPPER_KONAMI_SCC:
        if ((a & 0x1FFFu) >= 0x1000 && (a & 0x1FFFu) <= 0x17FF && a >= 0x4000 && a <= 0xBFFF)
            c->bank[(a >> 13) - 2u] = data;
        return;
    default:
        return;
    }
}

static unsigned primary_of(const sms_msx *x, unsigned page) { return (x->primary >> (2u * page)) & 3u; }

static unsigned secondary_of(const sms_msx *x, unsigned primary, unsigned page)
{
    return (x->expanded >> primary) & 1u ? (x->secondary[primary] >> (2u * page)) & 3u : 0u;
}

static sms_msx_device device_at(const sms_msx *x, uint16_t a)
{
    unsigned page = a >> 14, p = primary_of(x, page);
    return (sms_msx_device)x->layout[p][secondary_of(x, p, page)];
}

/** @brief Whether addr is the subslot register of the primary slot shown in page 3. */
static bool is_subslot_reg(const sms_msx *x, uint16_t a)
{
    return a == 0xFFFF && ((x->expanded >> primary_of(x, 3)) & 1u);
}

uint8_t sms_msx_peek(const struct sms *m, uint16_t a)
{
    const sms_msx *x = &m->msx;
    if (is_subslot_reg(x, a))
        return (uint8_t)~x->secondary[primary_of(x, 3)];
    switch (device_at(x, a)) {
    case SMS_MSX_BIOS:
        return a < sizeof x->bios ? x->bios[a] : 0xFF;
    case SMS_MSX_CART1:
        return cart_peek(&x->cart[0], a);
    case SMS_MSX_CART2:
        return cart_peek(&x->cart[1], a);
    case SMS_MSX_RAM:
        return x->ram[a];
    default:
        return 0xFF;
    }
}

void sms_msx_write(struct sms *m, uint16_t a, uint8_t data)
{
    sms_msx *x = &m->msx;
    if (is_subslot_reg(x, a)) {
        x->secondary[primary_of(x, 3)] = data;
        x->view_gen++;
        return;
    }
    switch (device_at(x, a)) {
    case SMS_MSX_CART1:
        cart_write(&x->cart[0], a, data);
        x->view_gen++;
        return;
    case SMS_MSX_CART2:
        cart_write(&x->cart[1], a, data);
        x->view_gen++;
        return;
    case SMS_MSX_RAM:
        x->ram[a] = data;
        return;
    default:
        return;
    }
}

void sms_msx_page_view(const struct sms *m, unsigned page, sms_msx_page *out)
{
    const sms_msx *x = &m->msx;
    page &= 3u;
    unsigned p = primary_of(x, page), s = secondary_of(x, p, page);
    *out = (sms_msx_page){.primary = (uint8_t)p, .secondary = (uint8_t)s, .device = (sms_msx_device)x->layout[p][s]};
    for (unsigned h = 0; h < 2; h++) {
        uint16_t a = (uint16_t)(page * 0x4000u + h * 0x2000u);
        int32_t u = -1;
        switch (out->device) {
        case SMS_MSX_BIOS:
            u = a < sizeof x->bios ? (int32_t)(a >> 13) : -1;
            break;
        case SMS_MSX_CART1:
        case SMS_MSX_CART2: {
            const sms_msx_cart *c = &x->cart[out->device - SMS_MSX_CART1];
            u = cart_unit(c, a);
            if (u >= 0)
                u = (int32_t)((((uint32_t)u << 13) & c->rom_mask) >> 13);
            break;
        }
        case SMS_MSX_RAM:
            u = (int32_t)(a >> 13);
            break;
        default:
            break;
        }
        out->unit[h] = u;
    }
}

uint32_t sms_msx_m1_extra(const struct sms *m, uint8_t op0, uint8_t op1)
{
    (void)op1;
    bool prefix = op0 == 0xCB || op0 == 0xED || op0 == 0xDD || op0 == 0xFD;
    return (uint32_t)m->msx.m1_wait * (prefix ? 2u : 1u);
}


uint8_t sms_msx_row(const struct sms *m, unsigned row)
{
    if (row >= SMS_PPI_ROWS)
        return 0;
    uint8_t k = m->msx.keys[row];
    uint32_t b = m->buttons;
    if (row == 8)
        k |= (uint8_t)(b >> SMS_MSX_ROW8_SHIFT) | (b & SMS_MSX_SPACE ? 0x01u : 0);
    else if (row == 7)
        k |= (uint8_t)(b >> SMS_MSX_ROW7_SHIFT);
    else if (row == 6)
        k |= b & SMS_MSX_F1 ? 0x20u : 0;
    return k;
}

static void keys_apply(struct sms *m)
{
    for (unsigned r = 0; r < SMS_PPI_ROWS; r++) {
        uint8_t k = sms_msx_row(m, r);
        for (unsigned c = 0; c < 8; c++)
            sms_ppi_key(&m->msx.ppi, r, c, (k >> c) & 1u);
    }
}

void sms_msx_key(struct sms *m, unsigned row, unsigned column, bool down)
{
    if (row >= SMS_PPI_ROWS || column >= 8)
        return;
    if (down)
        m->msx.keys[row] = (uint8_t)(m->msx.keys[row] | 1u << column);
    else
        m->msx.keys[row] = (uint8_t)(m->msx.keys[row] & ~(1u << column));
    keys_apply(m);
}

void sms_msx_keys(struct sms *m, const uint8_t rows[SMS_PPI_ROWS])
{
    memcpy(m->msx.keys, rows, SMS_PPI_ROWS);
    keys_apply(m);
}

/** @brief A gamepad's six lines (low for pressed), with ares's latches for opposite directions held together. */
static uint8_t joystick(struct sms *m, unsigned port)
{
    uint8_t *s = m->msx.pad_state[port];
    uint32_t b = m->buttons >> (port ? SMS_MSX_PORT2_SHIFT : 0);
    bool up = b & SMS_BUTTON_UP, down = b & SMS_BUTTON_DOWN, left = b & SMS_BUTTON_LEFT, right = b & SMS_BUTTON_RIGHT;
    if (!(up && down)) {
        s[4] = 0;
        s[0] = up;
        s[1] = down;
    } else if (!s[4]) {
        uint8_t t = s[0];
        s[4] = 1;
        s[0] = s[1];
        s[1] = t;
    }
    if (!(left && right)) {
        s[5] = 0;
        s[2] = left;
        s[3] = right;
    } else if (!s[5]) {
        uint8_t t = s[2];
        s[5] = 1;
        s[2] = s[3];
        s[3] = t;
    }
    return (uint8_t)((!s[0] ? 0x01u : 0) | (!s[1] ? 0x02u : 0) | (!s[2] ? 0x04u : 0) | (!s[3] ? 0x08u : 0) |
                     (!(b & SMS_MSX_TRIGGER_A) ? 0x10u : 0) | (!(b & SMS_MSX_TRIGGER_B) ? 0x20u : 0));
}

static uint8_t ay_read_port(void *user, unsigned port)
{
    struct sms *m = user;
    if (port)
        return m->msx.ay.s.port[1];
    return joystick(m, m->msx.port2);
}

static void ay_write_port(void *user, unsigned port, uint8_t data)
{
    struct sms *m = user;
    if (port == 1)
        m->msx.port2 = (data >> 6) & 1u;
}


uint8_t sms_msx_in(struct sms *m, uint8_t p, uint64_t now)
{
    sms_msx *x = &m->msx;
    switch (p) {
    case 0xA2:
        sms_catch_up(m, now);
        return sms_ay_read(&x->ay, now);
    case 0xA8:
        return x->primary;
    case 0xA9:
    case 0xAA:
    case 0xAB:
        sms_catch_up(m, now);
        keys_apply(m);
        return sms_ppi_read(&x->ppi, p - 0xA8u);
    default:
        return 0xFF;
    }
}

void sms_msx_out(struct sms *m, uint8_t p, uint8_t data, uint64_t now)
{
    sms_msx *x = &m->msx;
    switch (p) {
    case 0xA0:
        sms_ay_write_addr(&x->ay, now, data);
        return;
    case 0xA1:
        sms_ay_write_data(&x->ay, now, data);
        return;
    case 0xA8:
        x->primary = data;
        x->view_gen++;
        sms_ppi_write(&x->ppi, 0, data);
        return;
    case 0xA9:
    case 0xAA:
    case 0xAB:
        sms_ppi_write(&x->ppi, p - 0xA8u, data);
        return;
    default:
        return;
    }
}
