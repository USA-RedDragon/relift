/**
 * @file vectrex.c
 * @brief The Vectrex machine: memory map and the VIA's wiring to the beam,
 * the AY and the controllers. Relift's own code from the public hardware
 * facts; the beam is in beam.c, the AY in ay.c.
 */
#include "vectrex.h"

#include <string.h>

#define PB_MUX_OFF 0x01u
#define PB_MUX_SEL_SHIFT 1
#define PB_BC1 0x08u
#define PB_BDIR 0x10u
#define PB_COMPARATOR 0x20u
#define PB_BANK 0x40u
#define PB_RAMP_OFF 0x80u

static int8_t axis_for(const vectrex *m, unsigned sel)
{
    unsigned stick = sel >> 1;
    return (sel & 1u) ? m->in.y[stick] : m->in.x[stick];
}

static bool mux_enabled(const vectrex *m) { return !(m->pb & PB_MUX_OFF); }

static unsigned mux_sel(const vectrex *m) { return (m->pb >> PB_MUX_SEL_SHIFT) & 3u; }

static void refresh_pot(vectrex *m)
{
    if (mux_enabled(m))
        m->pot = axis_for(m, mux_sel(m));
}

static uint8_t bus_value(const vectrex *m)
{
    const rl_via6522_state *s = &m->via.s;
    return (uint8_t)((s->out_a & s->ddr_a) | (uint8_t)~s->ddr_a);
}

static void apply_dac(vectrex *m, uint64_t t)
{
    int8_t dac = (int8_t)m->via.s.out_a;
    vectrex_beam_set_x(&m->beam, t, dac);
    if (!mux_enabled(m))
        return;
    switch (mux_sel(m)) {
    case 0:
        vectrex_beam_set_y(&m->beam, t, dac);
        break;
    case 1:
        vectrex_beam_set_offset(&m->beam, t, dac);
        break;
    case 2:
        vectrex_beam_set_brightness(&m->beam, t, (uint8_t)dac);
        break;
    default:
        m->sound_dac = dac;
        break;
    }
}

static void hook_out_a(void *ctx, uint64_t t, uint8_t value, rl_via6522_cause cause)
{
    vectrex *m = ctx;
    (void)value;
    (void)cause;
    if (m->writing_dac && m->via.s.ddr_a == 0xFFu)
        apply_dac(m, t);
}

static void hook_out_b(void *ctx, uint64_t t, uint8_t value, rl_via6522_cause cause)
{
    vectrex *m = ctx;
    (void)cause;
    uint8_t prev = m->pb;
    m->pb = value;
    m->bank = (value & PB_BANK) ? 1u : 0u;
    vectrex_beam_set_ramp(&m->beam, t, !(value & PB_RAMP_OFF));
    unsigned before = (prev & (PB_BC1 | PB_BDIR)), after = (value & (PB_BC1 | PB_BDIR));
    if (before != after) {
        if (after == (PB_BC1 | PB_BDIR))
            vectrex_ay_latch(&m->ay, t, bus_value(m));
        else if (after == PB_BDIR)
            vectrex_ay_write(&m->ay, t, bus_value(m));
    }
    refresh_pot(m);
    if (m->writing_dac)
        apply_dac(m, t);
}

static void hook_out_ca2(void *ctx, uint64_t t, bool level)
{
    vectrex *m = ctx;
    vectrex_beam_set_zero(&m->beam, t, !level);
}

static void hook_out_cb2(void *ctx, uint64_t t, bool level)
{
    vectrex *m = ctx;
    vectrex_beam_set_blank(&m->beam, t, !level);
}

static uint8_t hook_read_a(void *ctx, uint64_t t)
{
    vectrex *m = ctx;
    if ((m->pb & (PB_BC1 | PB_BDIR)) == PB_BC1)
        return vectrex_ay_read(&m->ay, t);
    return 0xFFu;
}

static uint8_t hook_read_b(void *ctx, uint64_t t)
{
    vectrex *m = ctx;
    (void)t;
    int8_t pot = mux_enabled(m) ? axis_for(m, mux_sel(m)) : m->pot;
    bool below = (int8_t)m->via.s.out_a < pot;
    return (uint8_t)(0xFFu & ~PB_COMPARATOR) | (below ? PB_COMPARATOR : 0u);
}

static uint8_t ay_buttons(void *user)
{
    const vectrex *m = user;
    return (uint8_t)~((m->in.buttons[0] & 0x0Fu) | ((m->in.buttons[1] & 0x0Fu) << 4));
}

int vectrex_init(vectrex *m, const uint8_t *sys, size_t sys_len, const uint8_t *cart, size_t cart_len, vectrex_segment *segs,
                 size_t seg_cap)
{
    if (!sys || sys_len != VECTREX_SYS_SIZE || cart_len > VECTREX_CART_MAX || (cart_len && !cart))
        return -1;
    memset(m, 0, sizeof *m);
    m->sys = sys;
    m->cart = cart;
    m->cart_len = cart_len;
    m->pb = 0xFFu;
    rl_via6522_reset(&m->via);
    m->via.ctx = m;
    m->via.out_a = hook_out_a;
    m->via.out_b = hook_out_b;
    m->via.out_ca2 = hook_out_ca2;
    m->via.out_cb2 = hook_out_cb2;
    m->via.read_a = hook_read_a;
    m->via.read_b = hook_read_b;
    vectrex_ay_reset(&m->ay);
    vectrex_ay_set_port(&m->ay, ay_buttons, m);
    vectrex_beam_init(&m->beam, segs, seg_cap);
    m->bank = (rl_via6522_drive_b(&m->via) & PB_BANK) ? 1u : 0u;
    return 0;
}

void vectrex_catch_up(vectrex *m, uint64_t now)
{
    rl_via6522_catch_up(&m->via, now);
    vectrex_ay_catch_up(&m->ay, now);
    vectrex_beam_catch_up(&m->beam, now);
}

uint64_t vectrex_next_event(const vectrex *m)
{
    uint64_t via = rl_via6522_next_event(&m->via), ay = vectrex_ay_next(&m->ay);
    return via < ay ? via : ay;
}

static uint8_t cart_read(const vectrex *m, uint16_t addr)
{
    size_t len = m->cart_len;
    if (len == 0)
        return 0xFFu;
    if (len > 0x8000u)
        return m->cart[(size_t)m->bank * 0x8000u + addr];
    if ((len & (len - 1)) == 0)
        return m->cart[addr & (len - 1)];
    return addr < len ? m->cart[addr] : 0xFFu;
}

uint8_t vectrex_read(vectrex *m, uint16_t addr, uint64_t now)
{
    if (addr < 0x8000u)
        return cart_read(m, addr);
    if (addr >= 0xE000u)
        return m->sys[addr - 0xE000u];
    if (addr >= 0xD000u)
        return rl_via6522_read(&m->via, now, (uint8_t)(addr & 0xFu));
    if (addr >= 0xC800u)
        return m->ram[addr & (VECTREX_RAM_SIZE - 1u)];
    return 0xFFu;
}

static void via_write(vectrex *m, uint16_t addr, uint8_t value, uint64_t now)
{
    uint8_t reg = (uint8_t)(addr & 0xFu);
    rl_via6522_catch_up(&m->via, now);
    m->writing_dac = reg == RL_VIA6522_IRB || reg == RL_VIA6522_IRA || reg == RL_VIA6522_IRA_NH;
    rl_via6522_write(&m->via, now, reg, value);
    m->writing_dac = false;
}

void vectrex_write(vectrex *m, uint16_t addr, uint8_t value, uint64_t now)
{
    if (addr < 0xC800u || addr >= 0xE000u)
        return;
    if (addr >= 0xD000u)
        via_write(m, addr, value, now);
    if (addr < 0xD000u || addr >= 0xD800u)
        m->ram[addr & (VECTREX_RAM_SIZE - 1u)] = value;
}

void vectrex_set_input(vectrex *m, uint64_t now, const vectrex_input *in)
{
    vectrex_catch_up(m, now);
    m->in = *in;
    refresh_pot(m);
    rl_via6522_set_ca1(&m->via, now, (in->buttons[1] & 0x08u) != 0);
}

bool vectrex_irq(const vectrex *m) { return rl_via6522_irq(&m->via); }
