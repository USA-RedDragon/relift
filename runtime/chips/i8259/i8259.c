#include "i8259.h"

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
    OCW3_ESMM = 0x40,
    STATE_BYTES = 14
};

static bool chip_level(const rl_i8259 *c)
{
    return (c->icw[0] & ICW1_LTIM) != 0;
}

static bool chip_aeoi(const rl_i8259 *c)
{
    return (c->icw[0] & ICW1_IC4) && (c->icw[3] & ICW4_AEOI);
}

static uint8_t chip_requests(const rl_i8259 *c)
{
    return (uint8_t)(c->irr | (chip_level(c) ? c->lines : 0));
}

static uint8_t blocking_isr(const rl_i8259 *c)
{
    return (c->ocw3 & OCW3_SMM) ? (uint8_t)(c->isr & ~c->imr) : c->isr;
}

void rl_i8259_reset(rl_i8259 *c)
{
    memset(c, 0, sizeof *c);
    c->imr = 0xFF;
}

static void ocw2(rl_i8259 *c, uint8_t data)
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

void rl_i8259_write0(rl_i8259 *c, uint8_t data)
{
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

void rl_i8259_write1(rl_i8259 *c, uint8_t data)
{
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

static int chip_highest(const rl_i8259 *c)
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

static void level_ack(rl_i8259 *c, unsigned n)
{
    c->irr = (uint8_t)(c->irr & ~(1u << n));
    if (chip_aeoi(c)) {
        if (c->rotate_aeoi)
            c->pry = (uint8_t)((n + 1) & 7);
    } else {
        c->isr = (uint8_t)(c->isr | (1u << n));
    }
}

uint8_t rl_i8259_read0(rl_i8259 *c)
{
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

uint8_t rl_i8259_read1(const rl_i8259 *c)
{
    return c->imr;
}

void rl_i8259_raise(rl_i8259 *c, unsigned pin)
{
    c->irr |= (uint8_t)(1u << (pin & 7));
}

void rl_i8259_clear(rl_i8259 *c, unsigned pin)
{
    c->irr = (uint8_t)(c->irr & ~(1u << (pin & 7)));
}

void rl_i8259_set_line(rl_i8259 *c, unsigned pin, bool level)
{
    uint8_t bit = (uint8_t)(1u << (pin & 7));
    bool was = (c->lines & bit) != 0;
    if (level)
        c->lines |= bit;
    else
        c->lines = (uint8_t)(c->lines & ~bit);
    if (level && !was && !chip_level(c))
        c->irr |= bit;
}

uint8_t rl_i8259_unmasked_requests(const rl_i8259 *c)
{
    return (uint8_t)(chip_requests(c) & ~c->imr);
}

bool rl_i8259_is_cascade_pin(const rl_i8259 *c, unsigned pin)
{
    return !c->slave && !(c->icw[0] & ICW1_SNGL) && (c->icw[2] & (1u << (pin & 7)));
}

int rl_i8259_peek(const rl_i8259 *c, uint8_t cascade_in)
{
    uint8_t mir = chip_requests(c);
    for (unsigned i = 0; i < 8; i++) {
        if ((cascade_in & (1u << i)) && rl_i8259_is_cascade_pin(c, i))
            mir |= (uint8_t)(1u << i);
    }
    mir = (uint8_t)(mir & ~c->imr);
    if (!mir)
        return -1;
    mir |= blocking_isr(c);
    unsigned num = c->pry;
    while (!(mir & (1u << num)))
        num = (num + 1) & 7;
    if (rl_i8259_is_cascade_pin(c, num))
        return (cascade_in & (1u << num)) ? (int)num : -1;
    if (c->isr & (1u << num))
        return -1;
    return (int)num;
}

bool rl_i8259_int_output(const rl_i8259 *c, uint8_t cascade_in)
{
    return rl_i8259_peek(c, cascade_in) >= 0;
}

rl_i8259_ack rl_i8259_acknowledge(rl_i8259 *c, uint8_t cascade_in)
{
    int n = rl_i8259_peek(c, cascade_in);
    if (n < 0)
        return (rl_i8259_ack){ RL_I8259_ACK_SPURIOUS, -1, (uint8_t)((c->icw[1] & 0xF8) | 7) };
    bool cascade = rl_i8259_is_cascade_pin(c, (unsigned)n);
    level_ack(c, (unsigned)n);
    return (rl_i8259_ack){ cascade ? RL_I8259_ACK_CASCADE : RL_I8259_ACK_VECTOR, n, (uint8_t)((c->icw[1] & 0xF8) | n) };
}

size_t rl_i8259_state_size(void)
{
    return STATE_BYTES;
}

void rl_i8259_save(const rl_i8259 *c, uint8_t *out)
{
    memcpy(out, c->icw, 4);
    out[4] = c->imr;
    out[5] = c->isr;
    out[6] = c->irr;
    out[7] = c->ocw3;
    out[8] = c->pry;
    out[9] = c->write_icw;
    out[10] = c->lines;
    out[11] = c->rotate_aeoi;
    out[12] = c->poll;
    out[13] = c->slave;
}

bool rl_i8259_load(rl_i8259 *c, const uint8_t *in, size_t len)
{
    if (len != STATE_BYTES || in[8] > 7 || in[9] > 3)
        return false;
    memcpy(c->icw, in, 4);
    c->imr = in[4];
    c->isr = in[5];
    c->irr = in[6];
    c->ocw3 = in[7];
    c->pry = in[8];
    c->write_icw = in[9];
    c->lines = in[10];
    c->rotate_aeoi = in[11] != 0;
    c->poll = in[12] != 0;
    c->slave = in[13] != 0;
    return true;
}
