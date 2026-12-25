#include "cart.h"

#include <string.h>

#define K4 0x1000u
#define K8 0x2000u
#define K16 0x4000u

static uint32_t kib_of(uint32_t type)
{
/// coverage:region a8/mappers kind=cases
    switch (type) {
    case 1: return 8;
    case 2: return 16;
    case 3: return 16;
    case 5: return 32;
    case 8: return 64;
    case 9: return 64;
    case 10: return 64;
    case 11: return 64;
    case 12: return 32;
    case 13: return 64;
    case 14: return 128;
    case 15: return 16;
    case 17: return 128;
    case 18: return 40;
    case 21: return 8;
    case 22: return 32;
    case 23: return 256;
    case 24: return 512;
    case 25: return 1024;
    case 26: return 16;
    case 27: return 32;
    case 28: return 64;
    case 29: return 128;
    case 30: return 256;
    case 31: return 512;
    case 32: return 1024;
    case 33: return 32;
    case 34: return 64;
    case 35: return 128;
    case 36: return 256;
    case 37: return 512;
    case 38: return 1024;
    case 39: return 8;
    case 40: return 16;
    case 41: return 128;
    case 42: return 1024;
    case 57: return 2;
    case 58: return 4;
    case 59: return 4;
    default: return 0;
    }
/// coverage:end
}

bool rl_a8_cart_supported(uint32_t type) { return kib_of(type) != 0; }

static bool is_xegs(uint32_t t) { return (t >= 12 && t <= 14) || (t >= 23 && t <= 25); }
static bool is_switchable_xegs(uint32_t t) { return t >= 33 && t <= 38; }
static bool is_megacart(uint32_t t) { return t >= 26 && t <= 32; }

static void set_slot(rl_a8_cart *c, unsigned i, int32_t off, uint16_t mask)
{
    c->s.slot[i] = off;
    c->s.mask[i] = mask;
}

static void map8(rl_a8_cart *c, unsigned window, uint32_t off)
{
    set_slot(c, window * 2, (int32_t)off, 0xFFF);
    set_slot(c, window * 2 + 1, (int32_t)(off + K4), 0xFFF);
}

static void map16(rl_a8_cart *c, uint32_t off)
{
    map8(c, 0, off);
    map8(c, 1, off + K8);
}

static uint32_t banks8(const rl_a8_cart *c) { return (uint32_t)(c->size / K8); }

static void apply(rl_a8_cart *c)
{
    rl_a8_cart_state *s = &c->s;
    uint32_t t = s->type;
    for (unsigned i = 0; i < 4; i++)
        set_slot(c, i, RL_A8_CART_OPEN, 0xFFF);
    if (!c->rom || !s->on)
        return;
    switch (t) {
    case 1:
    case 39:
        map8(c, 1, 0);
        break;
    case 2:
    case 26:
    case 40:
        map16(c, 0);
        break;
    case 21:
        map8(c, 0, 0);
        break;
    case 57:
        set_slot(c, 2, 0, 0x7FF);
        set_slot(c, 3, 0, 0x7FF);
        break;
    case 58:
        set_slot(c, 2, 0, 0xFFF);
        set_slot(c, 3, 0, 0xFFF);
        break;
    case 59:
        set_slot(c, 0, 0, 0xFFF);
        set_slot(c, 1, 0, 0xFFF);
        break;
    case 3:
        set_slot(c, 2, s->low_ff ? RL_A8_CART_FF : (int32_t)(s->bank * K4), 0xFFF);
        set_slot(c, 3, (int32_t)(3 * K4), 0xFFF);
        break;
    case 15:
        set_slot(c, 2, (int32_t)(s->bank * K4), 0xFFF);
        set_slot(c, 3, 0, 0xFFF);
        break;
    case 5:
        map8(c, 0, s->bank * K8);
        map8(c, 1, 3 * K8);
        break;
    case 18:
        set_slot(c, 0, (int32_t)(s->bank * K4), 0xFFF);
        set_slot(c, 1, (int32_t)(K16 + s->bank2 * K4), 0xFFF);
        map8(c, 1, 2 * K16);
        break;
    default:
        if (is_xegs(t) || is_switchable_xegs(t)) {
            map8(c, 0, s->bank * K8);
            map8(c, 1, (banks8(c) - 1) * K8);
        } else if (is_megacart(t)) {
            map16(c, s->bank * K16);
        } else {
            map8(c, 1, s->bank * K8);
        }
        break;
    }
}

void rl_a8_cart_power_on(rl_a8_cart *c)
{
    c->s.bank = 0;
    c->s.bank2 = 0;
    c->s.low_ff = false;
    c->s.on = c->rom != NULL;
    if (c->s.type == 15)
        c->s.bank = 1;
    apply(c);
}

void rl_a8_cart_eject(rl_a8_cart *c)
{
    memset(c, 0, sizeof *c);
    for (unsigned i = 0; i < 4; i++)
        c->s.slot[i] = RL_A8_CART_OPEN;
}

bool rl_a8_cart_insert(rl_a8_cart *c, uint32_t type, const uint8_t *rom, size_t size)
{
    rl_a8_cart_eject(c);
    uint32_t kib = kib_of(type);
    if (!kib || !rom || size != (size_t)kib * 1024u)
        return false;
    c->rom = rom;
    c->size = size;
    c->s.type = type;
    rl_a8_cart_power_on(c);
    return true;
}

bool rl_a8_cart_rd4(const rl_a8_cart *c) { return c->s.slot[0] != RL_A8_CART_OPEN || c->s.slot[1] != RL_A8_CART_OPEN; }

bool rl_a8_cart_rd5(const rl_a8_cart *c) { return c->s.slot[2] != RL_A8_CART_OPEN || c->s.slot[3] != RL_A8_CART_OPEN; }

bool rl_a8_cart_drives(const rl_a8_cart *c, uint16_t addr)
{
    if (addr < 0x8000u || addr >= 0xC000u)
        return false;
    return c->s.slot[(addr - 0x8000u) >> 12] != RL_A8_CART_OPEN;
}

uint8_t rl_a8_cart_peek(const rl_a8_cart *c, uint16_t addr, uint8_t bus)
{
    if (addr < 0x8000u || addr >= 0xC000u)
        return bus;
    unsigned i = (addr - 0x8000u) >> 12;
    int32_t off = c->s.slot[i];
    if (off == RL_A8_CART_OPEN)
        return bus;
    if (off == RL_A8_CART_FF)
        return 0xFF;
    size_t at = (size_t)off + (addr & c->s.mask[i]);
    return at < c->size ? c->rom[at] : 0xFF;
}

static void bounty_bob(rl_a8_cart *c, uint16_t addr)
{
    if (c->s.type != 18)
        return;
    uint16_t low = addr & 0x0FFFu;
    if (low < 0xFF6u || low > 0xFF9u)
        return;
    if ((addr & 0xF000u) == 0x8000u)
        c->s.bank = (uint32_t)(low - 0xFF6u);
    else if ((addr & 0xF000u) == 0x9000u)
        c->s.bank2 = (uint32_t)(low - 0xFF6u);
    else
        return;
    apply(c);
}

uint8_t rl_a8_cart_read(rl_a8_cart *c, uint16_t addr, uint8_t bus)
{
    uint8_t v = rl_a8_cart_peek(c, addr, bus);
    bounty_bob(c, addr);
    return v;
}

void rl_a8_cart_write(rl_a8_cart *c, uint16_t addr, uint8_t data)
{
    (void)data;
    bounty_bob(c, addr);
}

static void address_access(rl_a8_cart *c, uint8_t addr)
{
    rl_a8_cart_state *s = &c->s;
    if (!c->rom)
        return;
    switch (s->type) {
    case 3: {
        unsigned n = addr & 0x0Fu;
        if (n >= 8) {
            s->on = false;
        } else {
            static const int8_t bank_of[8] = { 0, 0, -1, 1, 2, 2, -1, 1 };
            s->on = true;
            s->low_ff = bank_of[n] < 0;
            if (!s->low_ff)
                s->bank = (uint32_t)bank_of[n];
        }
        break;
    }
    case 15: {
        bool a3 = (addr & 0x08u) != 0, a0 = (addr & 0x01u) != 0;
        s->on = !(a3 && !a0);
        if (s->on)
            s->bank = a3 ? 2u : (a0 ? 3u : 1u);
        break;
    }
    case 5:
        s->bank = addr & 3u;
        break;
    case 8:
    case 22:
        s->on = !(addr & 0x08u);
        if (s->on)
            s->bank = addr & (s->type == 8 ? 7u : 3u);
        break;
    case 9:
    case 10:
    case 11: {
        uint8_t base = s->type == 9 ? 0x70u : s->type == 10 ? 0xD0u : 0xE0u;
        if ((addr & 0xF0u) != base)
            return;
        s->on = !(addr & 0x08u);
        if (s->on)
            s->bank = (uint32_t)(~addr & 7u);
        break;
    }
    case 39:
    case 40:
        s->on = false;
        break;
    case 41:
        if (addr >= 0x20u)
            return;
        s->on = !(addr & 0x10u);
        if (s->on)
            s->bank = addr & 0x0Fu;
        break;
    case 42:
        s->on = !(addr & 0x80u);
        if (s->on)
            s->bank = addr & 0x7Fu;
        break;
    default:
        return;
    }
    apply(c);
}

uint8_t rl_a8_cart_cctl_read(rl_a8_cart *c, uint8_t addr, uint8_t bus)
{
    address_access(c, addr);
    return bus;
}

void rl_a8_cart_cctl_write(rl_a8_cart *c, uint8_t addr, uint8_t data)
{
    rl_a8_cart_state *s = &c->s;
    if (!c->rom)
        return;
    uint32_t t = s->type;
    if (is_xegs(t)) {
        s->bank = data & (banks8(c) - 1u);
    } else if (is_switchable_xegs(t)) {
        s->on = !(data & 0x80u);
        s->bank = data & (banks8(c) - 1u);
    } else if (t == 26) {
        s->on = !(data & 0x80u);
    } else if (is_megacart(t)) {
        s->on = !(data & 0x80u);
        s->bank = data & (uint32_t)(c->size / K16 - 1u);
    } else if (t == 17) {
        s->on = !(data & 0x80u);
        s->bank = data & 0x0Fu;
    } else {
        address_access(c, addr);
        return;
    }
    apply(c);
}
