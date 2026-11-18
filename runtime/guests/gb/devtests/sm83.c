/**
 * @file sm83.c
 * @brief The test-only SM83 bodies (sm83.h), after rustyboi's
 * cpu/opcodes.rs (MIT, https://github.com/USA-RedDragon/rustyboi).
 */
#include "sm83.h"

#define ZF 0x80
#define NF 0x40
#define HF 0x20
#define CF 0x10

#define RD(a) b->read(b->ctx, (uint16_t)(a))
#define WR(a, v) b->write(b->ctx, (uint16_t)(a), (uint8_t)(v))
#define IMM() RD(r->pc++)
#define HL ((uint16_t)(r->h << 8 | r->l))

int tsm83_is_control(uint8_t op)
{
    switch (op) {
    case 0x10: case 0x76: case 0xF3: case 0xFB:
    case 0xD3: case 0xDB: case 0xDD: case 0xE3: case 0xE4: case 0xEB: case 0xEC: case 0xED: case 0xF4: case 0xFC: case 0xFD:
        return 1;
    default:
        return 0;
    }
}

static uint8_t *reg8(tsm83_regs *r, int i)
{
    switch (i) {
    case 0: return &r->b;
    case 1: return &r->c;
    case 2: return &r->d;
    case 3: return &r->e;
    case 4: return &r->h;
    case 5: return &r->l;
    default: return &r->a;
    }
}

static int cond(const tsm83_regs *r, int cc)
{
    switch (cc) {
    case 0: return !(r->f & ZF);
    case 1: return (r->f & ZF) != 0;
    case 2: return !(r->f & CF);
    default: return (r->f & CF) != 0;
    }
}

static uint16_t rr_get(const tsm83_regs *r, int i)
{
    switch (i) {
    case 0: return (uint16_t)(r->b << 8 | r->c);
    case 1: return (uint16_t)(r->d << 8 | r->e);
    case 2: return HL;
    default: return r->sp;
    }
}

static void rr_set(tsm83_regs *r, int i, uint16_t v)
{
    switch (i) {
    case 0: r->b = (uint8_t)(v >> 8); r->c = (uint8_t)v; break;
    case 1: r->d = (uint8_t)(v >> 8); r->e = (uint8_t)v; break;
    case 2: r->h = (uint8_t)(v >> 8); r->l = (uint8_t)v; break;
    default: r->sp = v;
    }
}

static uint8_t inc8(tsm83_regs *r, uint8_t v)
{
    v++;
    r->f = (uint8_t)((r->f & CF) | (v == 0 ? ZF : 0) | ((v & 0xF) == 0 ? HF : 0));
    return v;
}

static uint8_t dec8(tsm83_regs *r, uint8_t v)
{
    v--;
    r->f = (uint8_t)((r->f & CF) | NF | (v == 0 ? ZF : 0) | ((v & 0xF) == 0xF ? HF : 0));
    return v;
}

static void alu(tsm83_regs *r, int op, uint8_t v)
{
    uint8_t a = r->a;
    unsigned c = (r->f & CF) ? 1u : 0u, res;
    switch (op) {
    case 0:
        res = (unsigned)a + v;
        r->a = (uint8_t)res;
        r->f = (uint8_t)((r->a == 0 ? ZF : 0) | (((a & 0xF) + (v & 0xF)) > 0xF ? HF : 0) | (res > 0xFF ? CF : 0));
        break;
    case 1:
        res = (unsigned)a + v + c;
        r->a = (uint8_t)res;
        r->f = (uint8_t)((r->a == 0 ? ZF : 0) | (((a & 0xF) + (v & 0xF) + c) > 0xF ? HF : 0) | (res > 0xFF ? CF : 0));
        break;
    case 2:
        r->a = (uint8_t)(a - v);
        r->f = (uint8_t)((r->a == 0 ? ZF : 0) | NF | ((a & 0xF) < (v & 0xF) ? HF : 0) | (a < v ? CF : 0));
        break;
    case 3:
        r->a = (uint8_t)(a - v - c);
        r->f = (uint8_t)((r->a == 0 ? ZF : 0) | NF | ((a & 0xFu) < (v & 0xFu) + c ? HF : 0) | ((unsigned)a < (unsigned)v + c ? CF : 0));
        break;
    case 4:
        r->a = a & v;
        r->f = (uint8_t)((r->a == 0 ? ZF : 0) | HF);
        break;
    case 5:
        r->a = a ^ v;
        r->f = r->a == 0 ? ZF : 0;
        break;
    case 6:
        r->a = a | v;
        r->f = r->a == 0 ? ZF : 0;
        break;
    default:
        r->f = (uint8_t)((a == v ? ZF : 0) | NF | ((a & 0xF) < (v & 0xF) ? HF : 0) | (a < v ? CF : 0));
        break;
    }
}

/** @brief The CB rotate, shift and swap kernels; the carry out in *carry. */
static uint8_t shift(int kind, uint8_t v, int *carry)
{
    int cin = *carry;
    switch (kind) {
    case 0: *carry = v >> 7; return (uint8_t)(v << 1 | v >> 7);
    case 1: *carry = v & 1; return (uint8_t)(v >> 1 | v << 7);
    case 2: *carry = v >> 7; return (uint8_t)(v << 1 | cin);
    case 3: *carry = v & 1; return (uint8_t)(v >> 1 | cin << 7);
    case 4: *carry = v >> 7; return (uint8_t)(v << 1);
    case 5: *carry = v & 1; return (uint8_t)(v >> 1 | (v & 0x80));
    case 6: *carry = 0; return (uint8_t)(v << 4 | v >> 4);
    default: *carry = v & 1; return (uint8_t)(v >> 1);
    }
}

static int body_cb(const tsm83_bus *b, tsm83_regs *r)
{
    uint8_t cb = IMM();
    int x = cb >> 6, y = (cb >> 3) & 7, z = cb & 7;
    int mem = z == 6;
    uint8_t v = mem ? RD(HL) : *reg8(r, z);
    switch (x) {
    case 0: {
        int carry = (r->f & CF) ? 1 : 0;
        v = shift(y, v, &carry);
        r->f = (uint8_t)((v == 0 ? ZF : 0) | (carry ? CF : 0));
        break;
    }
    case 1:
        r->f = (uint8_t)((r->f & CF) | HF | ((v >> y) & 1 ? 0 : ZF));
        return mem ? 12 : 8;
    case 2: v = (uint8_t)(v & ~(1u << y)); break;
    default: v = (uint8_t)(v | (1u << y)); break;
    }
    if (mem) {
        WR(HL, v);
        return 16;
    }
    *reg8(r, z) = v;
    return 8;
}

static void push16(const tsm83_bus *b, tsm83_regs *r, uint16_t v)
{
    r->sp = (uint16_t)(r->sp - 2);
    WR(r->sp + 1, v >> 8);
    WR(r->sp, v & 0xFF);
}

static uint16_t pop16(const tsm83_bus *b, tsm83_regs *r)
{
    uint8_t lo = RD(r->sp), hi = RD(r->sp + 1);
    r->sp = (uint16_t)(r->sp + 2);
    return (uint16_t)(hi << 8 | lo);
}

static uint16_t sp_offset(tsm83_regs *r, uint8_t imm)
{
    uint16_t sp = r->sp, o = (uint16_t)(int16_t)(int8_t)imm;
    r->f = (uint8_t)((((sp & 0xFF) + (o & 0xFF)) > 0xFF ? CF : 0) | (((sp & 0xF) + (o & 0xF)) > 0xF ? HF : 0));
    return (uint16_t)(sp + o);
}

int tsm83_body(const tsm83_bus *b, tsm83_regs *r, uint8_t op)
{
    uint16_t t;
    uint8_t v, lo, hi;
    if (tsm83_is_control(op))
        return -1;
    if (op >= 0x40 && op < 0x80) {
        int d = (op >> 3) & 7, s = op & 7;
        if (s == 6) {
            *reg8(r, d) = RD(HL);
            return 8;
        }
        if (d == 6) {
            WR(HL, *reg8(r, s));
            return 8;
        }
        *reg8(r, d) = *reg8(r, s);
        return 4;
    }
    if (op >= 0x80 && op < 0xC0) {
        if ((op & 7) == 6) {
            alu(r, (op >> 3) & 7, RD(HL));
            return 8;
        }
        alu(r, (op >> 3) & 7, *reg8(r, op & 7));
        return 4;
    }
    if (op < 0x40) {
        int d = op >> 3, p = op >> 4;
        switch (op & 7) {
        case 4:
            if (d == 6) {
                v = RD(HL);
                WR(HL, inc8(r, v));
                return 12;
            }
            *reg8(r, d) = inc8(r, *reg8(r, d));
            return 4;
        case 5:
            if (d == 6) {
                v = RD(HL);
                WR(HL, dec8(r, v));
                return 12;
            }
            *reg8(r, d) = dec8(r, *reg8(r, d));
            return 4;
        case 6:
            v = IMM();
            if (d == 6) {
                WR(HL, v);
                return 12;
            }
            *reg8(r, d) = v;
            return 8;
        default:
            break;
        }
        switch (op & 0xF) {
        case 1:
            lo = IMM();
            hi = IMM();
            rr_set(r, p, (uint16_t)(hi << 8 | lo));
            return 12;
        case 3:
            t = rr_get(r, p);
            b->idu(b->ctx, t);
            rr_set(r, p, (uint16_t)(t + 1));
            return 8;
        case 0xB:
            t = rr_get(r, p);
            b->idu(b->ctx, t);
            rr_set(r, p, (uint16_t)(t - 1));
            return 8;
        case 9: {
            uint16_t h = HL, o = rr_get(r, p);
            uint32_t res = (uint32_t)h + o;
            rr_set(r, 2, (uint16_t)res);
            r->f = (uint8_t)((r->f & ZF) | (((h & 0xFFF) + (o & 0xFFF)) > 0xFFF ? HF : 0) | (res > 0xFFFF ? CF : 0));
            return 8;
        }
        default:
            break;
        }
    }
    if (op >= 0xC0 && (op & 7) == 6) {
        alu(r, (op >> 3) & 7, IMM());
        return 8;
    }
    if (op >= 0xC0 && (op & 7) == 7) {
        b->internal(b->ctx);
        r->sp--;
        WR(r->sp, r->pc >> 8);
        r->sp--;
        WR(r->sp, r->pc & 0xFF);
        r->pc = (uint16_t)(op & 0x38);
        return 16;
    }
    switch (op) {
    case 0x00: return 4;
    case 0x02: WR(rr_get(r, 0), r->a); return 8;
    case 0x12: WR(rr_get(r, 1), r->a); return 8;
    case 0x0A: r->a = RD(rr_get(r, 0)); return 8;
    case 0x1A: r->a = RD(rr_get(r, 1)); return 8;
    case 0x22: t = HL; WR(t, r->a); rr_set(r, 2, (uint16_t)(t + 1)); return 8;
    case 0x32: t = HL; WR(t, r->a); rr_set(r, 2, (uint16_t)(t - 1)); return 8;
    case 0x2A: t = HL; r->a = RD(t); rr_set(r, 2, (uint16_t)(t + 1)); return 8;
    case 0x3A: t = HL; r->a = RD(t); rr_set(r, 2, (uint16_t)(t - 1)); return 8;
    case 0x07: v = r->a >> 7; r->a = (uint8_t)(r->a << 1 | v); r->f = v ? CF : 0; return 4;
    case 0x0F: v = r->a & 1; r->a = (uint8_t)(r->a >> 1 | v << 7); r->f = v ? CF : 0; return 4;
    case 0x17: v = r->a >> 7; r->a = (uint8_t)(r->a << 1 | ((r->f & CF) ? 1 : 0)); r->f = v ? CF : 0; return 4;
    case 0x1F: v = r->a & 1; r->a = (uint8_t)(r->a >> 1 | ((r->f & CF) ? 0x80 : 0)); r->f = v ? CF : 0; return 4;
    case 0x08:
        lo = IMM();
        hi = IMM();
        t = (uint16_t)(hi << 8 | lo);
        WR(t, r->sp & 0xFF);
        WR(t + 1, r->sp >> 8);
        return 20;
    case 0x27: {
        uint8_t a = r->a, adj = 0;
        int n = (r->f & NF) != 0, carry = (r->f & CF) != 0;
        if ((r->f & HF) || (!n && (a & 0xF) > 9))
            adj |= 0x06;
        if (carry || (!n && a > 0x99)) {
            adj |= 0x60;
            carry = 1;
        }
        a = n ? (uint8_t)(a - adj) : (uint8_t)(a + adj);
        r->a = a;
        r->f = (uint8_t)((a == 0 ? ZF : 0) | (r->f & NF) | (carry ? CF : 0));
        return 4;
    }
    case 0x2F: r->a = (uint8_t)~r->a; r->f |= NF | HF; return 4;
    case 0x37: r->f = (uint8_t)((r->f & ZF) | CF); return 4;
    case 0x3F: r->f = (uint8_t)((r->f & (ZF | CF)) ^ CF); return 4;
    case 0x18: v = IMM(); r->pc = (uint16_t)(r->pc + (int8_t)v); return 12;
    case 0x20: case 0x28: case 0x30: case 0x38:
        v = IMM();
        if (cond(r, (op >> 3) & 3)) {
            r->pc = (uint16_t)(r->pc + (int8_t)v);
            return 12;
        }
        return 8;
    case 0xC3:
        lo = IMM();
        hi = IMM();
        r->pc = (uint16_t)(hi << 8 | lo);
        return 16;
    case 0xC2: case 0xCA: case 0xD2: case 0xDA:
        if (cond(r, (op >> 3) & 3)) {
            lo = RD(r->pc);
            hi = RD(r->pc + 1);
            r->pc = (uint16_t)(hi << 8 | lo);
            return 16;
        }
        r->pc = (uint16_t)(r->pc + 2);
        return 12;
    case 0xE9: r->pc = HL; return 4;
    case 0xCD: case 0xC4: case 0xCC: case 0xD4: case 0xDC:
        lo = IMM();
        hi = IMM();
        if (op != 0xCD && !cond(r, (op >> 3) & 3))
            return 12;
        b->internal(b->ctx);
        push16(b, r, r->pc);
        r->pc = (uint16_t)(hi << 8 | lo);
        return 24;
    case 0xC9: r->pc = pop16(b, r); return 16;
    case 0xD9: r->pc = pop16(b, r); r->ime = 1; return 16;
    case 0xC0: case 0xC8: case 0xD0: case 0xD8:
        if (!cond(r, (op >> 3) & 3))
            return 8;
        b->internal(b->ctx);
        r->pc = pop16(b, r);
        return 20;
    case 0xC5: case 0xD5: case 0xE5: case 0xF5:
        t = op == 0xF5 ? (uint16_t)(r->a << 8 | r->f) : rr_get(r, (op >> 4) - 0xC);
        b->idu(b->ctx, r->sp);
        b->internal(b->ctx);
        push16(b, r, t);
        return 16;
    case 0xC1: case 0xD1: case 0xE1: rr_set(r, (op >> 4) - 0xC, pop16(b, r)); return 12;
    case 0xF1: t = pop16(b, r); r->a = (uint8_t)(t >> 8); r->f = t & 0xF0; return 12;
    case 0xCB: return body_cb(b, r);
    case 0xE0: v = IMM(); WR(0xFF00 | v, r->a); return 12;
    case 0xF0: v = IMM(); r->a = RD(0xFF00 | v); return 12;
    case 0xE2: WR(0xFF00 | r->c, r->a); return 8;
    case 0xF2: r->a = RD(0xFF00 | r->c); return 8;
    case 0xEA: lo = IMM(); hi = IMM(); WR(hi << 8 | lo, r->a); return 16;
    case 0xFA: lo = IMM(); hi = IMM(); r->a = RD(hi << 8 | lo); return 16;
    case 0xE8: r->sp = sp_offset(r, IMM()); return 16;
    case 0xF8: rr_set(r, 2, sp_offset(r, IMM())); return 12;
    case 0xF9: r->sp = HL; return 8;
    default: return -1;
    }
}
