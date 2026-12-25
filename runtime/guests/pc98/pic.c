#include "pic.h"

#include <string.h>

enum {
    ICW1_IC4 = 0x01,
    ICW1_SNGL = 0x02,
    ICW1_LTIM = 0x08,
    ICW1_INIT = 0x10,
    ICW4_AEOI = 0x02,
    OCW2_L = 0x07,
    OCW2_EOI = 0x20,
    OCW2_SL = 0x40,
    OCW2_R = 0x80,
    OCW3_RIS = 0x01,
    OCW3_RR = 0x02,
    OCW3_P = 0x04,
    OCW3_SMM = 0x20,
    OCW3_ESMM = 0x40
};

static bool chip_level(const rl_pc98_pic_chip *c)
{
    return (c->icw[0] & ICW1_LTIM) != 0;
}

static bool chip_aeoi(const rl_pc98_pic_chip *c)
{
    return (c->icw[0] & ICW1_IC4) && (c->icw[3] & ICW4_AEOI);
}

static uint8_t chip_requests(const rl_pc98_pic_chip *c)
{
    return (uint8_t)(c->irr | (chip_level(c) ? c->lines : 0));
}

static uint8_t blocking_isr(const rl_pc98_pic_chip *c)
{
    return (c->ocw3 & OCW3_SMM) ? (uint8_t)(c->isr & ~c->imr) : c->isr;
}

void rl_pc98_pic_reset(rl_pc98_pic *p)
{
    memset(p, 0, sizeof *p);
    p->chip[0].imr = 0xFF;
    p->chip[1].imr = 0xFF;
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

static void ocw2(rl_pc98_pic_chip *c, uint8_t data)
{
    unsigned code = data >> 5;
    if (code == 4) {
        c->rotate_aeoi = true;
        return;
    }
    if (code == 0) {
        c->rotate_aeoi = false;
        return;
    }
    if (code == 2)
        return;
    unsigned level;
    if (data & OCW2_SL) {
        level = data & OCW2_L;
    } else {
        if (c->isr == 0)
            return;
        level = c->pry;
        while (!(c->isr & (1u << level)))
            level = (level + 1) & 7;
    }
    if (data & OCW2_R)
        c->pry = (uint8_t)((level + 1) & 7);
    if (data & OCW2_EOI)
        c->isr = (uint8_t)(c->isr & ~(1u << level));
}

void rl_pc98_pic_write0(rl_pc98_pic *p, unsigned chip, uint8_t data)
{
    rl_pc98_pic_chip *c = &p->chip[chip & 1];
    c->write_icw = 0;
    if (data & ICW1_INIT) {
        c->icw[0] = data;
        c->icw[3] = 0;
        c->imr = 0;
        c->isr = 0;
        c->irr = 0;
        c->lines = 0;
        c->ocw3 = 0;
        c->pry = 0;
        c->rotate_aeoi = false;
        c->poll = false;
        c->write_icw = 1;
    } else if (data & 0x08) {
        uint8_t old = c->ocw3;
        uint8_t n = data;
        if (!(data & OCW3_RR))
            n = (uint8_t)((n & ~OCW3_RIS) | (old & OCW3_RIS));
        if (!(data & OCW3_ESMM))
            n = (uint8_t)((n & ~OCW3_SMM) | (old & OCW3_SMM));
        c->ocw3 = (uint8_t)(n & ~OCW3_P);
        if (data & OCW3_P)
            c->poll = true;
    } else {
        ocw2(c, data);
    }
}

void rl_pc98_pic_write1(rl_pc98_pic *p, unsigned chip, uint8_t data)
{
    rl_pc98_pic_chip *c = &p->chip[chip & 1];
    if (c->write_icw == 0) {
        c->imr = data;
        return;
    }
    unsigned n = c->write_icw;
    bool ic4 = (c->icw[0] & ICW1_IC4) != 0;
    c->icw[n] = data;
    if (n == 1)
        c->write_icw = (uint8_t)((c->icw[0] & ICW1_SNGL) ? (ic4 ? 3 : 0) : 2);
    else if (n == 2)
        c->write_icw = (uint8_t)(ic4 ? 3 : 0);
    else
        c->write_icw = 0;
}

static int chip_highest(const rl_pc98_pic_chip *c)
{
    uint8_t mir = (uint8_t)(chip_requests(c) & ~c->imr);
    if (!mir)
        return -1;
    uint8_t scan = (uint8_t)(mir | blocking_isr(c));
    unsigned n = c->pry;
    while (!(scan & (1u << n)))
        n = (n + 1) & 7;
    if (c->isr & (1u << n))
        return -1;
    return (int)n;
}

static void level_ack(rl_pc98_pic_chip *c, unsigned n)
{
    c->irr = (uint8_t)(c->irr & ~(1u << n));
    if (chip_aeoi(c)) {
        if (c->rotate_aeoi)
            c->pry = (uint8_t)((n + 1) & 7);
    } else {
        c->isr = (uint8_t)(c->isr | (1u << n));
    }
}

uint8_t rl_pc98_pic_read0(rl_pc98_pic *p, unsigned chip)
{
    rl_pc98_pic_chip *c = &p->chip[chip & 1];
    if (c->poll) {
        c->poll = false;
        int n = chip_highest(c);
        if (n < 0)
            return 0;
        level_ack(c, (unsigned)n);
        return (uint8_t)(0x80 | n);
    }
    return (c->ocw3 & OCW3_RIS) ? c->isr : chip_requests(c);
}

uint8_t rl_pc98_pic_read1(const rl_pc98_pic *p, unsigned chip)
{
    return p->chip[chip & 1].imr;
}

void rl_pc98_pic_raise(rl_pc98_pic *p, unsigned line)
{
    p->chip[(line >> 3) & 1].irr |= (uint8_t)(1u << (line & 7));
}

void rl_pc98_pic_clear(rl_pc98_pic *p, unsigned line)
{
    rl_pc98_pic_chip *c = &p->chip[(line >> 3) & 1];
    c->irr = (uint8_t)(c->irr & ~(1u << (line & 7)));
}

void rl_pc98_pic_set_line(rl_pc98_pic *p, unsigned line, bool level)
{
    rl_pc98_pic_chip *c = &p->chip[(line >> 3) & 1];
    uint8_t bit = (uint8_t)(1u << (line & 7));
    bool was = (c->lines & bit) != 0;
    if (level)
        c->lines |= bit;
    else
        c->lines = (uint8_t)(c->lines & ~bit);
    if (level && !was && !chip_level(c))
        c->irr |= bit;
}

typedef struct pending {
    bool valid;
    bool slave;
    unsigned num;
} pending;

static pending find_pending(const rl_pc98_pic *p)
{
    const rl_pc98_pic_chip *m = &p->chip[0];
    const rl_pc98_pic_chip *s = &p->chip[1];
    pending none = { false, false, 0 };
    uint8_t sir = (uint8_t)(chip_requests(s) & ~s->imr);
    uint8_t slave_bit = (uint8_t)(1u << (s->icw[2] & 7));
    uint8_t mir = chip_requests(m);
    if (sir)
        mir |= slave_bit;
    mir = (uint8_t)(mir & ~m->imr);
    if (!mir)
        return none;
    mir |= blocking_isr(m);
    unsigned num = m->pry;
    while (!(mir & (1u << num)))
        num = (num + 1) & 7;
    uint8_t bit = (uint8_t)(1u << num);
    bool cascaded = !(m->icw[0] & ICW1_SNGL) && (m->icw[2] & bit);
    if (cascaded) {
        if (!sir)
            return none;
        uint8_t scan = (uint8_t)(sir | blocking_isr(s));
        unsigned sn = s->pry;
        while (!(scan & (1u << sn)))
            sn = (sn + 1) & 7;
        if (s->isr & (1u << sn))
            return none;
        return (pending){ true, true, sn };
    }
    if (m->isr & bit)
        return none;
    return (pending){ true, false, num };
}

bool rl_pc98_pic_pending(const rl_pc98_pic *p)
{
    return find_pending(p).valid;
}

rl_pc98_pic_ack rl_pc98_pic_acknowledge(rl_pc98_pic *p)
{
    pending pe = find_pending(p);
    rl_pc98_pic_chip *m = &p->chip[0];
    rl_pc98_pic_chip *s = &p->chip[1];
    if (!pe.valid)
        return (rl_pc98_pic_ack){ -1, (uint8_t)((m->icw[1] & 0xF8) | 7) };
    if (!pe.slave) {
        level_ack(m, pe.num);
        return (rl_pc98_pic_ack){ (int)pe.num, (uint8_t)((m->icw[1] & 0xF8) | pe.num) };
    }
    unsigned cascade = s->icw[2] & 7;
    m->irr = (uint8_t)(m->irr & ~(1u << cascade));
    if (!chip_aeoi(m))
        m->isr = (uint8_t)(m->isr | (1u << cascade));
    else if (m->rotate_aeoi)
        m->pry = (uint8_t)((cascade + 1) & 7);
    level_ack(s, pe.num);
    return (rl_pc98_pic_ack){ (int)(8 + pe.num), (uint8_t)((s->icw[1] & 0xF8) | pe.num) };
}
