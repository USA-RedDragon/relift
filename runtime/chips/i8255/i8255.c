#include "i8255.h"

enum { A_IN = 0x10, CU_IN = 0x08, B_MODE1 = 0x04, B_IN = 0x02, CL_IN = 0x01, A_MODE = 0x60, STATE_BYTES = 20, STATE_BYTES_MODE0 = 4 };

unsigned rl_i8255_mode_a(const rl_i8255 *c)
{
    unsigned m = (c->control & A_MODE) >> 5;
    return m == 3 ? 2 : m;
}

unsigned rl_i8255_mode_b(const rl_i8255 *c)
{
    return (c->control & B_MODE1) ? 1 : 0;
}

static bool handshake(const rl_i8255 *c)
{
    return rl_i8255_mode_a(c) != 0 || rl_i8255_mode_b(c) != 0;
}

static bool a_input(const rl_i8255 *c)
{
    return (c->control & A_IN) != 0;
}

static bool b_input(const rl_i8255 *c)
{
    return (c->control & B_IN) != 0;
}

static uint8_t bit(bool v, unsigned n)
{
    return v ? (uint8_t)(1u << n) : 0;
}

uint8_t rl_i8255_pins_c(const rl_i8255 *c)
{
    uint8_t data = 0, mask = 0, b_mask = 0x0F;
    switch (rl_i8255_mode_a(c)) {
    case 0:
        if (!(c->control & CU_IN))
            mask |= 0xF0;
        break;
    case 1:
        data |= bit(c->intr[0], 3);
        if (!a_input(c)) {
            data |= bit(c->obf[0], 7);
            mask |= 0x30;
        } else {
            data |= bit(c->ibf[0], 5);
            mask |= 0xC0;
        }
        break;
    default:
        b_mask = 0x07;
        data |= bit(c->intr[0], 3) | bit(c->ibf[0], 5) | bit(c->obf[0], 7);
        break;
    }
    if (rl_i8255_mode_b(c) == 0) {
        if (!(c->control & CL_IN))
            mask |= b_mask;
    } else {
        data |= bit(c->intr[1], 0);
        data |= bit(b_input(c) ? c->ibf[1] : c->obf[1], 1);
    }
    return (uint8_t)(data | (c->latch[2] & mask));
}

static void report_if(rl_i8255 *c, uint8_t old_pins, uint64_t ns, bool driven)
{
    c->now = ns;
    if (!handshake(c))
        return;
    uint8_t now = rl_i8255_pins_c(c);
    if ((driven || now != old_pins) && c->bus.out)
        c->bus.out(c->bus.user, RL_I8255_C, now, old_pins, ns);
}

static void report(rl_i8255 *c, uint8_t old_pins, uint64_t ns)
{
    report_if(c, old_pins, ns, true);
}

static void check_interrupt(rl_i8255 *c, unsigned group)
{
    if (group == 0 && rl_i8255_mode_a(c) == 2)
        c->intr[0] = (uint8_t)((c->inte1 && c->obf[0] && c->ack[0]) || (c->inte2 && c->ibf[0] && c->stb[0]));
    else if (group == 0 ? rl_i8255_mode_a(c) == 1 : rl_i8255_mode_b(c) == 1) {
        bool in = group == 0 ? a_input(c) : b_input(c);
        bool pin = in ? c->stb[group] : c->ack[group];
        c->intr[group] = (uint8_t)(c->inte[group] && pin && (in ? c->ibf[group] : c->obf[group]));
    }
}

static void init_flags(rl_i8255 *c)
{
    for (unsigned g = 0; g < 2; g++) {
        c->input[g] = 0;
        c->ibf[g] = 0;
        c->obf[g] = 1;
        c->inte[g] = 0;
        c->intr[g] = 0;
    }
    c->inte1 = 0;
    c->inte2 = 0;
}

static void init_pins(rl_i8255 *c)
{
    c->stb[0] = c->stb[1] = 1;
    c->ack[0] = c->ack[1] = 1;
}

static uint8_t in_mask(const rl_i8255 *c, unsigned port)
{
    switch (port) {
    case RL_I8255_A:
        return (c->control & A_IN) ? 0xFF : 0;
    case RL_I8255_B:
        return (c->control & B_IN) ? 0xFF : 0;
    default:
        return (uint8_t)(((c->control & CU_IN) ? 0xF0 : 0) | ((c->control & CL_IN) ? 0x0F : 0));
    }
}

bool rl_i8255_is_input(const rl_i8255 *c, unsigned port)
{
    if (port == 3)
        return (c->control & CU_IN) != 0;
    if (port == 4)
        return (c->control & CL_IN) != 0;
    return in_mask(c, port) != 0;
}

void rl_i8255_reset(rl_i8255 *c, uint8_t control, uint8_t a, uint8_t b, uint8_t cc, const rl_i8255_bus *bus)
{
    c->control = control;
    c->latch[0] = a;
    c->latch[1] = b;
    c->latch[2] = cc;
    c->bus = (rl_i8255_bus){ 0 };
    if (bus)
        c->bus = *bus;
    init_flags(c);
    init_pins(c);
    c->now = 0;
}

static bool group_input(const rl_i8255 *c, unsigned port)
{
    return port == RL_I8255_A ? (a_input(c) || rl_i8255_mode_a(c) == 2) : b_input(c);
}

static uint8_t read_c(const rl_i8255 *c)
{
    uint8_t data = 0, mask = 0, b_mask = 0x0F;
    switch (rl_i8255_mode_a(c)) {
    case 0:
        data |= c->latch[2] & (uint8_t)(c->control & CU_IN ? 0 : 0xF0);
        mask |= (c->control & CU_IN) ? 0xF0 : 0;
        break;
    case 1:
        data |= bit(c->intr[0], 3);
        if (!a_input(c)) {
            data |= bit(c->obf[0], 7) | bit(c->inte[0], 6);
            mask |= 0x30;
        } else {
            data |= bit(c->ibf[0], 5) | bit(c->inte[0], 4);
            mask |= 0xC0;
        }
        if (!(c->control & CU_IN)) {
            data |= c->latch[2] & mask;
            mask = 0;
        }
        break;
    default:
        b_mask = 0x07;
        data |= bit(c->intr[0], 3) | bit(c->inte2, 4) | bit(c->ibf[0], 5) | bit(c->inte1, 6) | bit(c->obf[0], 7);
        break;
    }
    if (rl_i8255_mode_b(c) == 0) {
        if (!(c->control & CL_IN))
            data |= c->latch[2] & b_mask;
        else
            mask |= b_mask;
    } else {
        data |= bit(c->inte[1], 2) | bit(c->intr[1], 0);
        data |= bit(b_input(c) ? c->ibf[1] : c->obf[1], 1);
    }
    if (mask && c->bus.in)
        data |= c->bus.in(c->bus.user, RL_I8255_C) & mask;
    return data;
}

uint8_t rl_i8255_read(const rl_i8255 *c, unsigned port)
{
    port %= 3;
    if (port == RL_I8255_C)
        return read_c(c);
    unsigned mode = port == RL_I8255_A ? rl_i8255_mode_a(c) : rl_i8255_mode_b(c);
    if (mode != 0)
        return group_input(c, port) ? c->input[port] : c->latch[port];
    uint8_t m = in_mask(c, port);
    uint8_t in = (m && c->bus.in) ? c->bus.in(c->bus.user, port) : 0;
    return (uint8_t)((c->latch[port] & ~m) | (in & m));
}

uint8_t rl_i8255_fetch(rl_i8255 *c, unsigned port, uint64_t ns)
{
    port %= 3;
    uint8_t v = rl_i8255_read(c, port);
    unsigned mode = port == RL_I8255_A ? rl_i8255_mode_a(c) : port == RL_I8255_B ? rl_i8255_mode_b(c) : 0;
    if (mode != 0 && group_input(c, port)) {
        uint8_t old = rl_i8255_pins_c(c);
        c->ibf[port] = 0;
        c->intr[port] = 0;
        c->input[port] = 0;
        report(c, old, ns);
    }
    return v;
}

static void set(rl_i8255 *c, unsigned port, uint8_t v, uint64_t ns)
{
    uint8_t old = c->latch[port];
    c->latch[port] = v;
    if (c->bus.out)
        c->bus.out(c->bus.user, port, v, old, ns);
}

void rl_i8255_write(rl_i8255 *c, unsigned port, uint8_t v, uint64_t ns)
{
    port %= 3;
    if (!handshake(c)) {
        set(c, port, v, ns);
        return;
    }
    uint8_t old = rl_i8255_pins_c(c);
    if (port == RL_I8255_C) {
        c->latch[2] = v;
        report(c, old, ns);
        return;
    }
    unsigned mode = port == RL_I8255_A ? rl_i8255_mode_a(c) : rl_i8255_mode_b(c);
    if (mode == 0) {
        set(c, port, v, ns);
        return;
    }
    if (port == RL_I8255_A ? (mode == 1 && a_input(c)) : b_input(c))
        return;
    uint8_t prev = c->latch[port];
    c->latch[port] = v;
    if (c->bus.out)
        c->bus.out(c->bus.user, port, v, prev, ns);
    c->obf[port] = 0;
    c->intr[port] = 0;
    report(c, old, ns);
}

void rl_i8255_set_pin(rl_i8255 *c, unsigned pin, bool level, uint64_t ns)
{
    uint8_t old = rl_i8255_pins_c(c);
    unsigned g = pin == RL_I8255_PIN_PC2 ? 1u : 0u;
    uint8_t *line = NULL;
    bool is_stb = false;
    switch (pin) {
    case RL_I8255_PIN_PC2:
        line = b_input(c) ? &c->stb[1] : &c->ack[1];
        is_stb = b_input(c);
        break;
    case RL_I8255_PIN_PC4:
        line = &c->stb[0];
        is_stb = true;
        break;
    case RL_I8255_PIN_PC6:
        line = &c->ack[0];
        break;
    default:
        c->now = ns;
        return;
    }
    bool low = !level;
    *line = level ? 1 : 0;
    bool active = g == 0 ? (rl_i8255_mode_a(c) == 2 || (rl_i8255_mode_a(c) == 1 && (is_stb ? a_input(c) : !a_input(c)))) : (rl_i8255_mode_b(c) == 1);
    bool acted = false;
    if (active && low) {
        if (is_stb) {
            c->input[g] = c->bus.in ? c->bus.in(c->bus.user, g == 0 ? RL_I8255_A : RL_I8255_B) : 0;
            c->ibf[g] = 1;
            acted = true;
        } else if (!c->obf[g]) {
            c->obf[g] = 1;
            acted = true;
        }
    }
    if (active)
        check_interrupt(c, g);
    report_if(c, old, ns, acted);
}

void rl_i8255_stb_a(rl_i8255 *c, bool level, uint64_t ns)
{
    rl_i8255_set_pin(c, RL_I8255_PIN_PC4, level, ns);
}

void rl_i8255_ack_a(rl_i8255 *c, bool level, uint64_t ns)
{
    rl_i8255_set_pin(c, RL_I8255_PIN_PC6, level, ns);
}

void rl_i8255_strobe_b(rl_i8255 *c, bool level, uint64_t ns)
{
    rl_i8255_set_pin(c, RL_I8255_PIN_PC2, level, ns);
}

void rl_i8255_write_control(rl_i8255 *c, uint8_t v, uint64_t ns)
{
    if (v & 0x80) {
        uint8_t before = rl_i8255_pins_c(c);
        c->control = v;
        init_flags(c);
        set(c, RL_I8255_A, 0, ns);
        set(c, RL_I8255_B, 0, ns);
        if (!handshake(c)) {
            set(c, RL_I8255_C, 0, ns);
            return;
        }
        c->latch[2] = 0;
        uint8_t pins = rl_i8255_pins_c(c);
        c->now = ns;
        if (pins != before && c->bus.out)
            c->bus.out(c->bus.user, RL_I8255_C, pins, before, ns);
        return;
    }
    unsigned n = (v >> 1) & 7u;
    uint8_t mask = (uint8_t)(1u << n);
    uint8_t value = (v & 1) ? (uint8_t)(c->latch[2] | mask) : (uint8_t)(c->latch[2] & ~mask);
    if (!handshake(c)) {
        set(c, RL_I8255_C, value, ns);
        return;
    }
    uint8_t old = rl_i8255_pins_c(c);
    c->latch[2] = value;
    uint8_t on = v & 1;
    unsigned ma = rl_i8255_mode_a(c);
    if (ma == 1 && n == (a_input(c) ? 4u : 6u)) {
        c->inte[0] = on;
        check_interrupt(c, 0);
    } else if (ma == 2 && n == 4) {
        c->inte2 = on;
        check_interrupt(c, 0);
    } else if (ma == 2 && n == 6) {
        c->inte1 = on;
        check_interrupt(c, 0);
    }
    if (rl_i8255_mode_b(c) == 1 && n == 2) {
        c->inte[1] = on;
        check_interrupt(c, 1);
    }
    report(c, old, ns);
}

size_t rl_i8255_state_size(void)
{
    return STATE_BYTES;
}

void rl_i8255_save(const rl_i8255 *c, uint8_t *out)
{
    out[0] = c->control;
    out[1] = c->latch[0];
    out[2] = c->latch[1];
    out[3] = c->latch[2];
    out[4] = c->input[0];
    out[5] = c->input[1];
    out[6] = c->ibf[0];
    out[7] = c->ibf[1];
    out[8] = c->obf[0];
    out[9] = c->obf[1];
    out[10] = c->inte[0];
    out[11] = c->inte[1];
    out[12] = c->inte1;
    out[13] = c->inte2;
    out[14] = c->intr[0];
    out[15] = c->intr[1];
    out[16] = c->stb[0];
    out[17] = c->stb[1];
    out[18] = c->ack[0];
    out[19] = c->ack[1];
}

bool rl_i8255_load(rl_i8255 *c, const uint8_t *in, size_t len)
{
    if (len != STATE_BYTES && len != STATE_BYTES_MODE0)
        return false;
    c->control = in[0];
    c->latch[0] = in[1];
    c->latch[1] = in[2];
    c->latch[2] = in[3];
    init_flags(c);
    init_pins(c);
    if (len == STATE_BYTES) {
        c->input[0] = in[4];
        c->input[1] = in[5];
        c->ibf[0] = in[6] & 1;
        c->ibf[1] = in[7] & 1;
        c->obf[0] = in[8] & 1;
        c->obf[1] = in[9] & 1;
        c->inte[0] = in[10] & 1;
        c->inte[1] = in[11] & 1;
        c->inte1 = in[12] & 1;
        c->inte2 = in[13] & 1;
        c->intr[0] = in[14] & 1;
        c->intr[1] = in[15] & 1;
        c->stb[0] = in[16] & 1;
        c->stb[1] = in[17] & 1;
        c->ack[0] = in[18] & 1;
        c->ack[1] = in[19] & 1;
    }
    return true;
}
