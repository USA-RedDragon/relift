#include "pic.h"

void rl_pc98_pic_reset(rl_pc98_pic *p)
{
    rl_i8259_reset(&p->chip[0]);
    rl_i8259_reset(&p->chip[1]);
    p->chip[1].slave = true;
}

void rl_pc98_pic_bios_defaults(rl_pc98_pic *p)
{
    rl_pc98_pic_reset(p);
    p->chip[0].icw[0] = 0x11;
    p->chip[0].icw[1] = 0x08;
    p->chip[0].icw[2] = 0x80;
    p->chip[0].icw[3] = 0x1D;
    p->chip[0].imr = 0x7D;
    p->chip[1].icw[0] = 0x11;
    p->chip[1].icw[1] = 0x10;
    p->chip[1].icw[2] = 0x07;
    p->chip[1].icw[3] = 0x09;
    p->chip[1].imr = 0x71;
}

void rl_pc98_pic_write0(rl_pc98_pic *p, unsigned chip, uint8_t data)
{
    rl_i8259_write0(&p->chip[chip & 1], data);
}

void rl_pc98_pic_write1(rl_pc98_pic *p, unsigned chip, uint8_t data)
{
    rl_i8259_write1(&p->chip[chip & 1], data);
}

uint8_t rl_pc98_pic_read0(rl_pc98_pic *p, unsigned chip)
{
    return rl_i8259_read0(&p->chip[chip & 1]);
}

uint8_t rl_pc98_pic_read1(const rl_pc98_pic *p, unsigned chip)
{
    return rl_i8259_read1(&p->chip[chip & 1]);
}

void rl_pc98_pic_raise(rl_pc98_pic *p, unsigned line)
{
    rl_i8259_raise(&p->chip[(line >> 3) & 1], line & 7);
}

void rl_pc98_pic_clear(rl_pc98_pic *p, unsigned line)
{
    rl_i8259_clear(&p->chip[(line >> 3) & 1], line & 7);
}

void rl_pc98_pic_set_line(rl_pc98_pic *p, unsigned line, bool level)
{
    rl_i8259_set_line(&p->chip[(line >> 3) & 1], line & 7, level);
}

static uint8_t slave_int(const rl_pc98_pic *p)
{
    const rl_i8259 *s = &p->chip[1];
    return rl_i8259_unmasked_requests(s) ? (uint8_t)(1u << (s->icw[2] & 7)) : 0;
}

bool rl_pc98_pic_pending(const rl_pc98_pic *p)
{
    int n = rl_i8259_peek(&p->chip[0], slave_int(p));
    if (n < 0)
        return false;
    if (rl_i8259_is_cascade_pin(&p->chip[0], (unsigned)n))
        return rl_i8259_peek(&p->chip[1], 0) >= 0;
    return true;
}

rl_pc98_pic_ack rl_pc98_pic_acknowledge(rl_pc98_pic *p)
{
    rl_i8259 *m = &p->chip[0];
    rl_i8259 *s = &p->chip[1];
    if (!rl_pc98_pic_pending(p))
        return (rl_pc98_pic_ack){ -1, (uint8_t)((m->icw[1] & 0xF8) | 7) };
    rl_i8259_ack a = rl_i8259_acknowledge(m, slave_int(p));
    if (a.kind != RL_I8259_ACK_CASCADE)
        return (rl_pc98_pic_ack){ a.line, a.vector };
    rl_i8259_ack sa = rl_i8259_acknowledge(s, 0);
    return (rl_pc98_pic_ack){ 8 + sa.line, sa.vector };
}
