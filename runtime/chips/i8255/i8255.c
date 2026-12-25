#include "i8255.h"

enum { A_IN = 0x10, CU_IN = 0x08, B_IN = 0x02, CL_IN = 0x01, STATE_BYTES = 4 };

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
}

uint8_t rl_i8255_read(const rl_i8255 *c, unsigned port)
{
    port %= 3;
    uint8_t m = in_mask(c, port);
    uint8_t in = (m && c->bus.in) ? c->bus.in(c->bus.user, port) : 0;
    return (uint8_t)((c->latch[port] & ~m) | (in & m));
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
    set(c, port % 3, v, ns);
}

void rl_i8255_write_control(rl_i8255 *c, uint8_t v, uint64_t ns)
{
    if (v & 0x80) {
        c->control = v;
        for (unsigned p = 0; p < 3; p++)
            set(c, p, 0, ns);
        return;
    }
    uint8_t bit = (uint8_t)(1u << ((v >> 1) & 7));
    set(c, RL_I8255_C, (v & 1) ? (uint8_t)(c->latch[2] | bit) : (uint8_t)(c->latch[2] & ~bit), ns);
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
}

bool rl_i8255_load(rl_i8255 *c, const uint8_t *in, size_t len)
{
    if (len != STATE_BYTES)
        return false;
    c->control = in[0];
    c->latch[0] = in[1];
    c->latch[1] = in[2];
    c->latch[2] = in[3];
    return true;
}
