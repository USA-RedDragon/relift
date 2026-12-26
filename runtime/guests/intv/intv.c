/**
 * @file intv.c
 * @brief The Intellivision Master Component's bus decode, RAMs, GRAM, the
 * cartridge window and the CP1610 hooks (see intv.h for the sources).
 */
#include "intv.h"

#include <string.h>

static uint16_t win_get(const intv *m, uint16_t a)
{
    const uint8_t *p = m->mem + 2u * (size_t)a;
    return (uint16_t)(p[0] | p[1] << 8);
}

static void win_put(intv *m, uint16_t a, uint16_t v)
{
    uint8_t *p = m->mem + 2u * (size_t)a;
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static bool cart_may_read(uint16_t a)
{
    return !(a < 0x0500u || (a >= 0x1000u && a < 0x2000u) || (a >= 0x3000u && a < 0x4000u));
}

static bool cart_ram(const intv *m, uint16_t a)
{
    uint8_t p = m->cart.perm[a >> 8];
    return cart_may_read(a) && (p & (INTV_CART_READ | INTV_CART_WRITE | INTV_CART_NARROW)) == (INTV_CART_READ | INTV_CART_WRITE);
}

static bool stic_alias(uint16_t a)
{
    uint16_t hi = a & 0xC000u;
    return hi && (a & 0x3FC0u) == 0u;
}

static bool gram_alias(uint16_t a)
{
    return (a & 0xC000u) && (a & 0x3800u) == 0x3800u;
}

static uint16_t cart_peek(const intv *m, uint16_t a)
{
    uint16_t w;
    if (!cart_may_read(a))
        return INTV_OPEN_BUS;
    if (cart_ram(m, a))
        return win_get(m, a);
    return intv_cart_read(&m->cart, a, &w) ? w : INTV_OPEN_BUS;
}

static uint16_t system_peek(const intv *m, uint16_t a, bool *hit)
{
    *hit = true;
    if (a >= 0x0100u && a < 0x01F0u)
        return (uint16_t)(win_get(m, a) & 0xFFu);
    if (a >= 0x0200u && a < 0x0360u)
        return win_get(m, a);
    if (a >= 0x1000u && a < 0x2000u)
        return (size_t)(a - 0x1000u) < m->exec_words ? m->exec[a - 0x1000u] : INTV_OPEN_BUS;
    if (a >= 0x3000u && a < 0x3800u)
        return m->grom[a - 0x3000u];
    if (a >= 0x3800u && a < 0x4000u)
        return m->gram[a & (INTV_GRAM_SIZE - 1u)];
    if (a < 0x0040u || (a >= 0x01F0u && a < 0x0200u))
        return INTV_OPEN_BUS;
    *hit = false;
    return INTV_OPEN_BUS;
}

uint16_t intv_peek(const intv *m, uint16_t addr)
{
    bool hit;
    uint16_t v = system_peek(m, addr, &hit);
    return hit ? v : cart_peek(m, addr);
}

static void flush_paras(intv *m, unsigned first, unsigned count)
{
    for (unsigned p = first; p < first + count && p < 256u; p++) {
        uint16_t base = (uint16_t)(p << 8);
        if (!cart_ram(m, base))
            continue;
        for (unsigned i = 0; i < 256u; i++) {
            uint16_t a = (uint16_t)(base | i);
            m->cart.mem[intv_cart_addr(&m->cart, a)] = win_get(m, a);
        }
    }
}

static void fill_paras(intv *m, unsigned first, unsigned count)
{
    for (unsigned p = first; p < first + count && p < 256u; p++) {
        uint16_t base = (uint16_t)(p << 8);
        bool hit;
        for (unsigned i = 0; i < 256u; i++) {
            uint16_t a = (uint16_t)(base | i);
            uint16_t w;
            uint16_t v = system_peek(m, a, &hit);
            if (!hit && cart_ram(m, a))
                v = m->cart.mem[intv_cart_addr(&m->cart, a)];
            else if (!hit)
                v = (cart_may_read(a) && intv_cart_read(&m->cart, a, &w)) ? w : INTV_OPEN_BUS;
            if ((a >= 0x0100u && a < 0x0360u) && hit)
                continue;
            win_put(m, a, v);
        }
    }
}

static uint8_t psg_port(void *user, unsigned port)
{
    intv *m = user;
    return intv_hand_pins(&m->hand[port ? 0u : 1u]);
}

static uint16_t bus_read(void *o, uint16_t addr, uint64_t now) { return intv_read(o, addr, now); }

static void bus_write(void *o, uint16_t addr, uint16_t value, uint64_t now) { intv_write(o, addr, value, now); }

static uint8_t ints_request(void *o)
{
    intv *m = o;
    return m->video.intrm ? m->video.intrm(m->video.opaque) : 0u;
}

static void ints_ack(void *o)
{
    intv *m = o;
    if (m->video.ack)
        m->video.ack(m->video.opaque);
}

int intv_init(intv *m, uint8_t *mem, const uint16_t *exec, size_t exec_words, const uint8_t *grom,
              size_t grom_len, const intv_cart_image *img, uint16_t *cart_mem, intv_region region)
{
    if (!m || !mem || !exec || !exec_words || exec_words > INTV_EXEC_WORDS || !grom || grom_len != INTV_GROM_SIZE)
        return -1;
    memset(m, 0, sizeof *m);
    if (intv_cart_init(&m->cart, img, cart_mem) != 0)
        return -1;
    m->region = region;
    m->sys_hz = region == INTV_PAL ? INTV_SYS_HZ_PAL : INTV_SYS_HZ_NTSC;
    if (intv_psg_init(&m->psg, m->sys_hz, psg_port, m) != 0)
        return -1;
    m->mem = mem;
    m->exec = exec;
    m->exec_words = exec_words;
    m->grom = grom;
    for (unsigned i = 0; i < 2u; i++)
        m->hand[i].disc = INTV_DISC_NONE;
    memset(mem, 0, RL_CP1610_WINDOW);
    m->bus.opaque = m;
    m->bus.read = bus_read;
    m->bus.write = bus_write;
    m->ints.opaque = m;
    m->ints.request = ints_request;
    m->ints.ack = ints_ack;
    fill_paras(m, 0u, 256u);
    return 0;
}

void intv_reset(intv *m, uint64_t now)
{
    flush_paras(m, 0u, 256u);
    intv_cart_reset(&m->cart);
    intv_psg_reset(&m->psg, now);
    fill_paras(m, 0u, 256u);
}

void intv_sync(intv *m)
{
    flush_paras(m, 0u, 256u);
    fill_paras(m, 0u, 256u);
}

void intv_attach_video(intv *m, const intv_video *v)
{
    if (v)
        m->video = *v;
    else
        memset(&m->video, 0, sizeof m->video);
}

static bool gfx_open(intv *m, uint64_t now) { return !m->video.gfx_open || m->video.gfx_open(m->video.opaque, now); }

uint16_t intv_read(intv *m, uint16_t addr, uint64_t now)
{
    if (addr < 0x0040u)
        return m->video.reg_read ? m->video.reg_read(m->video.opaque, addr, false, now) : INTV_OPEN_BUS;
    if (addr >= 0x01F0u && addr < 0x0200u)
        return intv_psg_read(&m->psg, addr - 0x01F0u, now);
    if (addr >= 0x3000u && addr < 0x4000u && !gfx_open(m, now))
        return INTV_OPEN_BUS;
    if (stic_alias(addr) && m->video.reg_read)
        (void)m->video.reg_read(m->video.opaque, addr & 0x3Fu, true, now);
    return intv_peek(m, addr);
}

static void cart_write(intv *m, uint16_t addr, uint16_t value)
{
    if (addr >= 0x0040u && addr < 0x0060u) {
        unsigned reg = addr - 0x0040u;
        unsigned half = (reg & 0xFu) << 1 | (reg & 0x10u) >> 4;
        flush_paras(m, half << 3, 8u);
        int first = intv_cart_bank(&m->cart, reg, value);
        if (first >= 0)
            fill_paras(m, (unsigned)first, 8u);
    }
    if (cart_ram(m, addr)) {
        uint32_t ca = intv_cart_addr(&m->cart, addr);
        m->cart.mem[ca] = win_get(m, addr);
        intv_cart_store(&m->cart, addr, value);
        win_put(m, addr, m->cart.mem[ca]);
    } else if (intv_cart_store(&m->cart, addr, value) && cart_may_read(addr)) {
        uint16_t w;
        if (intv_cart_read(&m->cart, addr, &w))
            win_put(m, addr, w);
    }
    if ((addr & 0x0FFFu) == 0x0FFFu) {
        unsigned chap = addr >> 12, count = 0;
        flush_paras(m, chap << 4, 16u);
        int first = intv_cart_flip(&m->cart, addr, value, &count);
        if (first >= 0)
            fill_paras(m, (unsigned)first, count);
    }
}

void intv_write(intv *m, uint16_t addr, uint16_t value, uint64_t now)
{
    if (addr < 0x0040u) {
        if (m->video.reg_write)
            m->video.reg_write(m->video.opaque, addr, value, false, now);
    } else if (addr >= 0x0100u && addr < 0x01F0u) {
        win_put(m, addr, (uint16_t)(value & 0xFFu));
    } else if (addr >= 0x01F0u && addr < 0x0200u) {
        intv_psg_write(&m->psg, addr - 0x01F0u, (uint8_t)value, now);
    } else if (addr >= 0x0200u && addr < 0x0360u) {
        win_put(m, addr, value);
    } else if ((addr >= 0x3800u && addr < 0x4000u) || gram_alias(addr)) {
        if (gfx_open(m, now)) {
            m->gram[addr & (INTV_GRAM_SIZE - 1u)] = (uint8_t)value;
            for (uint16_t a = (uint16_t)(0x3800u | (addr & 0x1FFu)); a >= 0x3800u && a < 0x4000u; a += INTV_GRAM_SIZE)
                win_put(m, a, (uint16_t)(value & 0xFFu));
        }
    } else if (stic_alias(addr)) {
        if (m->video.reg_write)
            m->video.reg_write(m->video.opaque, addr & 0x3Fu, value, true, now);
    }
    cart_write(m, addr, value);
}

void intv_set_input(intv *m, const intv_hand hand[2])
{
    m->hand[0] = hand[0];
    m->hand[1] = hand[1];
}

uint64_t intv_busrq(intv *m, uint64_t now)
{
    return m->video.busrq ? m->video.busrq(m->video.opaque, now) : 0u;
}

size_t intv_audio_take(intv *m, uint64_t now, rl_ay_sample *out, size_t max)
{
    rl_ay_catch_up(&m->psg.ay, intv_psg_ns(&m->psg, now));
    return rl_ay_drain(&m->psg.ay, out, max);
}

const rl_cp1610_bus *intv_bus(const intv *m) { return &m->bus; }

const rl_cp1610_ints *intv_ints(const intv *m) { return &m->ints; }
