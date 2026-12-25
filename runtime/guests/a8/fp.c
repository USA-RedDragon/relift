/**
 * @file fp.c
 * @brief The floating point package of the HLE OS (os.h) at its fixed
 * entry points in $D800-$DFFF: six-byte BCD numbers (sign and excess-64
 * exponent of 100, then five bytes of two digits each, the first nonzero
 * unless the number is 0) in FR0 ($D4) and FR1 ($E0), as the OS manual
 * defines them. Addition, subtraction, multiplication and division work on
 * the digits as the ROM does and truncate as it does; AFP reads up to the
 * ROM's significant digits, FASC writes the ROM's plain and E formats
 * (plain from 0.01 to below 1E10). EXP, EXP10, LOG and LOG10 are computed
 * in IEEE double and cut to ten digits: the ROM evaluates polynomials, so
 * those four may differ from it in the last digits. C reports errors as on
 * the ROM.
 */
#include "os_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { FR0 = 0xD4, FRE = 0xDA, FR1 = 0xE0, FR2 = 0xE6, CIX = 0xF2, INBUFF = 0xF3, FLPTR = 0xFC, LBUFF = 0x0580,
       PLYARG = 0x05E0, FPSCR = 0x05E6 };

/** @brief A number being worked on: sign, exponent byte (excess 64) and base-100 digits, the first the units. */
typedef struct bcd {
    bool neg;
    int exp;
    uint8_t d[12];
} bcd;

static uint8_t from_bcd(uint8_t b) { return (uint8_t)((b >> 4) * 10u + (b & 15u)); }
static uint8_t to_bcd(uint8_t v) { return (uint8_t)((v / 10u) << 4 | v % 10u); }

static bcd load(const uint8_t *mem, uint16_t a)
{
    bcd x;
    memset(&x, 0, sizeof x);
    x.neg = (mem[a] & 0x80u) != 0;
    x.exp = mem[a] & 0x7F;
    for (unsigned i = 0; i < 5; i++)
        x.d[i] = from_bcd(mem[(uint16_t)(a + 1u + i)]);
    return x;
}

static bool is_zero(const bcd *x)
{
    for (unsigned i = 0; i < 5; i++)
        if (x->d[i])
            return false;
    return true;
}

/** @brief Normalizes (first digit nonzero) and checks the range: false on overflow; an underflow is 0. */
static bool normalize(bcd *x, unsigned digits)
{
    unsigned lead = 0;
    while (lead < digits && !x->d[lead])
        lead++;
    if (lead == digits) {
        memset(x, 0, sizeof *x);
        return true;
    }
    if (lead) {
        memmove(x->d, x->d + lead, digits - lead);
        memset(x->d + digits - lead, 0, lead);
        x->exp -= (int)lead;
    }
    if (x->exp > 0x70)
        return false;
    if (x->exp < 0x0F) {
        memset(x, 0, sizeof *x);
        return true;
    }
    return true;
}

static void store(os_run *r, uint16_t a, const bcd *x)
{
    if (is_zero(x)) {
        for (unsigned i = 0; i < 6; i++)
            wr(r, (uint16_t)(a + i), 0);
        return;
    }
    wr(r, a, (uint8_t)((x->neg ? 0x80u : 0u) | (unsigned)x->exp));
    for (unsigned i = 0; i < 5; i++)
        wr(r, (uint16_t)(a + 1u + i), to_bcd(x->d[i]));
}

/** @brief x + y with y shifted to x's exponent, truncating what falls off. */
static bool add(bcd x, bcd y, bcd *out)
{
    if (is_zero(&y)) {
        *out = x;
        return true;
    }
    if (is_zero(&x)) {
        *out = y;
        return true;
    }
    if (y.exp > x.exp || (y.exp == x.exp && memcmp(y.d, x.d, 5) > 0)) {
        bcd t = x;
        x = y;
        y = t;
    }
    int shift = x.exp - y.exp;
    int a[7] = {0}, b[7] = {0};
    for (int i = 0; i < 5; i++) {
        a[i + 1] = x.d[i];
        if (i + shift < 6)
            b[i + 1 + shift] = y.d[i];
    }
    if (x.neg == y.neg) {
        int carry = 0;
        for (int i = 6; i >= 0; i--) {
            int s = a[i] + b[i] + carry;
            a[i] = s % 100;
            carry = s / 100;
        }
    } else {
        int borrow = 0;
        for (int i = 6; i >= 0; i--) {
            int s = a[i] - b[i] - borrow;
            borrow = s < 0;
            a[i] = s < 0 ? s + 100 : s;
        }
    }
    bcd z;
    memset(&z, 0, sizeof z);
    z.neg = x.neg;
    z.exp = x.exp + 1;
    for (int i = 0; i < 6; i++)
        z.d[i] = (uint8_t)a[i];
    if (!normalize(&z, 6))
        return false;
    memset(z.d + 5, 0, 7);
    *out = z;
    return true;
}

static bool mul(bcd x, bcd y, bcd *out)
{
    if (is_zero(&x) || is_zero(&y)) {
        memset(out, 0, sizeof *out);
        return true;
    }
    int p[11] = {0};
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 5; j++)
            p[i + j + 1] += x.d[i] * y.d[j];
    for (int i = 10; i > 0; i--) {
        p[i - 1] += p[i] / 100;
        p[i] %= 100;
    }
    bcd z;
    memset(&z, 0, sizeof z);
    z.neg = x.neg != y.neg;
    z.exp = x.exp + y.exp - 64 + 1;
    for (int i = 0; i < 11; i++)
        z.d[i] = (uint8_t)p[i];
    if (!normalize(&z, 11))
        return false;
    memset(z.d + 5, 0, 7);
    *out = z;
    return true;
}

static bool divide(bcd x, bcd y, bcd *out)
{
    if (is_zero(&y))
        return false;
    if (is_zero(&x)) {
        memset(out, 0, sizeof *out);
        return true;
    }
    int rem[7] = {0}, dv[7] = {0};
    for (int i = 0; i < 5; i++) {
        rem[i + 1] = x.d[i];
        dv[i + 1] = y.d[i];
    }
    bcd z;
    memset(&z, 0, sizeof z);
    z.neg = x.neg != y.neg;
    z.exp = x.exp - y.exp + 64;
    for (int q = 0; q < 6; q++) {
        int digit = 0;
        for (;;) {
            int k = 0;
            while (k < 7 && rem[k] == dv[k])
                k++;
            if (k < 7 && rem[k] < dv[k])
                break;
            int borrow = 0;
            for (int i = 6; i >= 0; i--) {
                int s = rem[i] - dv[i] - borrow;
                borrow = s < 0;
                rem[i] = s < 0 ? s + 100 : s;
            }
            digit++;
        }
        z.d[q] = (uint8_t)digit;
        for (int i = 0; i < 6; i++)
            rem[i] = rem[i + 1];
        rem[6] = 0;
    }
    if (!normalize(&z, 6))
        return false;
    memset(z.d + 5, 0, 7);
    *out = z;
    return true;
}

/** @brief Packs significant decimal digits (value 0.digits * 10^e10) into a number, truncating to the digits that fit. */
static bool pack(bool neg, const uint8_t *digits, unsigned n, int e10, bcd *out)
{
    bcd z;
    memset(&z, 0, sizeof z);
    z.neg = neg;
    uint8_t dd[12] = {0};
    unsigned off = (e10 & 1) ? 1u : 0u;
    for (unsigned i = 0; i < n && i + off < 12; i++)
        dd[i + off] = digits[i];
    int e100 = (e10 + (int)off) / 2;
    for (unsigned i = 0; i < 5; i++)
        z.d[i] = (uint8_t)(dd[2 * i] * 10u + dd[2 * i + 1]);
    z.exp = 64 + e100 - 1;
    if (!normalize(&z, 5))
        return false;
    *out = z;
    return true;
}

static bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

/** @brief AFP: parses at INBUFF + CIX into FR0, CIX past the number; C set when there is no number. */
static void afp(os_run *r)
{
/// coverage: a8/os fp:0xD800
    uint16_t base = rdw(r, INBUFF);
    unsigned i = rd(r, CIX);
    while (rd(r, (uint16_t)(base + i)) == ' ' && i < 255)
        i++;
    bool neg = false;
    uint8_t c = rd(r, (uint16_t)(base + i));
    if (c == '-' || c == '+') {
        neg = c == '-';
        i++;
    }
    uint8_t digits[12];
    unsigned n = 0, any = 0;
    int e10 = 0;
    bool point = false;
    for (;; i++) {
        c = rd(r, (uint16_t)(base + i));
        if (c == '.' && !point) {
            point = true;
            continue;
        }
        if (!is_digit(c))
            break;
        any++;
        if (!n && c == '0') {
            if (point)
                e10--;
            continue;
        }
        if (n < 10)
            digits[n++] = (uint8_t)(c - '0');
        if (!point)
            e10++;
    }
    charge(r, 600 + 60 * (int64_t)any);
    if (!any) {
        r->c->fc = 1;
        return;
    }
    if (c == 'E') {
        unsigned j = i + 1;
        bool eneg = false;
        uint8_t s = rd(r, (uint16_t)(base + j));
        if (s == '-' || s == '+') {
            eneg = s == '-';
            j++;
        }
        if (is_digit(rd(r, (uint16_t)(base + j)))) {
            int ev = 0;
            while (is_digit(rd(r, (uint16_t)(base + j))) && j < 255) {
                ev = ev * 10 + (rd(r, (uint16_t)(base + j)) - '0');
                if (ev > 200)
                    ev = 200;
                j++;
            }
            e10 += eneg ? -ev : ev;
            i = j;
        }
    }
    bcd z;
    memset(&z, 0, sizeof z);
    if (n && !pack(neg, digits, n, e10, &z)) {
        r->c->fc = 1;
        return;
    }
    store(r, FR0, &z);
    wr(r, CIX, (uint8_t)i);
    r->c->fc = 0;
}

/** @brief FASC: FR0 as text at LBUFF, INBUFF pointing at it, the last character with bit 7 set. */
static void fasc(os_run *r)
{
/// coverage: a8/os fp:0xD8E6
    bcd x = load(r->mem, FR0);
    char out[32];
    unsigned n = 0;
    if (is_zero(&x)) {
        out[n++] = '0';
    } else {
        if (x.neg)
            out[n++] = '-';
        char dg[10];
        for (unsigned i = 0; i < 5; i++) {
            dg[2 * i] = (char)('0' + x.d[i] / 10u);
            dg[2 * i + 1] = (char)('0' + x.d[i] % 10u);
        }
        int first = dg[0] == '0' ? 1 : 0;
        int last = 9;
        while (last > first && dg[last] == '0')
            last--;
        int point = 2 * (x.exp - 64) + 2;
        if (x.exp >= 0x3F && x.exp <= 0x44) {
            if (point <= first) {
                out[n++] = '0';
                out[n++] = '.';
                for (int i = point; i < first; i++)
                    out[n++] = '0';
                for (int i = first; i <= last; i++)
                    out[n++] = dg[i];
            } else {
                for (int i = first; i < point || i <= last; i++) {
                    if (i == point)
                        out[n++] = '.';
                    out[n++] = i < 10 ? dg[i] : '0';
                }
            }
        } else {
            int e = point - first - 1;
            out[n++] = dg[first];
            if (last > first) {
                out[n++] = '.';
                for (int i = first + 1; i <= last; i++)
                    out[n++] = dg[i];
            }
            out[n++] = 'E';
            out[n++] = e < 0 ? '-' : '+';
            int ea = e < 0 ? -e : e;
            out[n++] = (char)('0' + ea / 10);
            out[n++] = (char)('0' + ea % 10);
        }
    }
    for (unsigned i = 0; i < n; i++)
        wr(r, (uint16_t)(LBUFF + i), (uint8_t)out[i] | (i + 1 == n ? 0x80u : 0u));
    wrw(r, INBUFF, LBUFF);
    charge(r, 1500);
}

static double to_double(const bcd *x)
{
    double v = 0;
    for (unsigned i = 0; i < 5; i++)
        v = v * 100.0 + x->d[i];
    v *= pow(100.0, (double)(x->exp - 64 - 4));
    return x->neg ? -v : v;
}

static bool from_double(double v, bcd *out)
{
    if (!isfinite(v))
        return false;
    if (v == 0) {
        memset(out, 0, sizeof *out);
        return true;
    }
    char s[40];
    snprintf(s, sizeof s, "%.14e", fabs(v));
    uint8_t digits[10];
    unsigned n = 0;
    for (const char *p = s; *p && *p != 'e' && n < 10; p++)
        if (is_digit((uint8_t)*p))
            digits[n++] = (uint8_t)(*p - '0');
    int e = atoi(strchr(s, 'e') + 1);
    return pack(v < 0, digits, n, e + 1, out);
}

static void ifp(os_run *r)
{
/// coverage: a8/os fp:0xD9AA
    unsigned v = rd(r, FR0) | rd(r, FR0 + 1) << 8;
    uint8_t digits[5];
    unsigned n = 0;
    char s[8];
    snprintf(s, sizeof s, "%u", v);
    for (const char *p = s; *p; p++)
        digits[n++] = (uint8_t)(*p - '0');
    bcd z;
    memset(&z, 0, sizeof z);
    if (v)
        (void)pack(false, digits, n, (int)n, &z);
    store(r, FR0, &z);
    charge(r, 400);
}

static void fpi(os_run *r)
{
/// coverage: a8/os fp:0xD9D2
    bcd x = load(r->mem, FR0);
    charge(r, 400);
    if (x.neg && !is_zero(&x)) {
        r->c->fc = 1;
        return;
    }
    unsigned long v = 0;
    int whole = x.exp - 64 + 1;
    if (whole > 3) {
        r->c->fc = 1;
        return;
    }
    for (int i = 0; i < whole && i < 5; i++)
        v = v * 100u + x.d[i];
    if (whole >= 0 && whole < 5 && x.d[whole] >= 50)
        v++;
    if (v > 0xFFFFu) {
        r->c->fc = 1;
        return;
    }
    wr(r, FR0, (uint8_t)v);
    wr(r, FR0 + 1, (uint8_t)(v >> 8));
    r->c->fc = 0;
}

static void result(os_run *r, bool ok, const bcd *z)
{
    if (ok)
        store(r, FR0, z);
    r->c->fc = !ok;
}

static void copy6(os_run *r, uint16_t from, uint16_t to)
{
    for (unsigned i = 0; i < 6; i++)
        wr(r, (uint16_t)(to + i), rd(r, (uint16_t)(from + i)));
    charge(r, 60);
}

static void plyevl(os_run *r)
{
/// coverage: a8/os fp:0xDD40
    rl_ctx *c = r->c;
    uint16_t p = (uint16_t)(c->x | c->y << 8);
    unsigned n = c->a;
    bcd x = load(r->mem, FR0);
    store(r, PLYARG, &x);
    bcd acc = load(r->mem, p);
    bool ok = true;
    for (unsigned i = 1; i < n && ok; i++) {
        ok = mul(acc, x, &acc);
        bcd k = load(r->mem, (uint16_t)(p + 6u * i));
        ok = ok && add(acc, k, &acc);
        charge(r, 2500);
    }
    result(r, ok, &acc);
}

bool os_fp(os_run *r, uint16_t pc)
{
    rl_ctx *c = r->c;
    bcd x, y, z;
    bool ok;
/// coverage:region a8/os kind=cases prefix=fp:
    switch (pc) {
    case RL_A8_AFP:
        afp(r);
        return true;
    case RL_A8_FASC:
        fasc(r);
        return true;
    case RL_A8_IFP:
        ifp(r);
        return true;
    case RL_A8_FPI:
        fpi(r);
        return true;
    case RL_A8_ZFR0:
        for (unsigned i = 0; i < 6; i++)
            wr(r, (uint16_t)(FR0 + i), 0);
        charge(r, 40);
        return true;
    case RL_A8_ZF1:
    case RL_A8_ZFL: {
        unsigned n = pc == RL_A8_ZF1 ? 6u : c->y;
        for (unsigned i = 0; i < n; i++)
            wr(r, (uint8_t)(c->x + i), 0);
        charge(r, 8 * (int64_t)n);
        return true;
    }
    case RL_A8_INTLBF:
        wrw(r, INBUFF, LBUFF);
        charge(r, 12);
        return true;
    case RL_A8_FSUB:
    case RL_A8_FADD:
        x = load(r->mem, FR0);
        y = load(r->mem, FR1);
        if (pc == RL_A8_FSUB && !is_zero(&y))
            y.neg = !y.neg;
        ok = add(x, y, &z);
        result(r, ok, &z);
        charge(r, 400);
        return true;
    case RL_A8_FMUL:
        ok = mul(load(r->mem, FR0), load(r->mem, FR1), &z);
        result(r, ok, &z);
        charge(r, 2400);
        return true;
    case RL_A8_FDIV:
        ok = divide(load(r->mem, FR0), load(r->mem, FR1), &z);
        result(r, ok, &z);
        charge(r, 3600);
        return true;
    case RL_A8_SKPSPC: {
        uint16_t base = rdw(r, INBUFF);
        unsigned i = rd(r, CIX);
        while (rd(r, (uint16_t)(base + i)) == ' ' && i < 255)
            i++;
        wr(r, CIX, (uint8_t)i);
        c->y = (uint8_t)i;
        charge(r, 20);
        return true;
    }
    case RL_A8_ISDIGT: {
        uint8_t ch = rd(r, (uint16_t)(rdw(r, INBUFF) + rd(r, CIX)));
        c->fc = !is_digit(ch);
        c->a = (uint8_t)(ch - '0');
        charge(r, 20);
        return true;
    }
    case RL_A8_NORMALIZE:
        x = load(r->mem, FR0);
        ok = normalize(&x, 5);
        result(r, ok, &x);
        charge(r, 100);
        return true;
    case RL_A8_PLYEVL:
        plyevl(r);
        return true;
    case RL_A8_FLD0R:
    case RL_A8_FLD1R:
        copy6(r, (uint16_t)(c->x | c->y << 8), pc == RL_A8_FLD0R ? FR0 : FR1);
        wrw(r, FLPTR, (uint16_t)(c->x | c->y << 8));
        return true;
    case RL_A8_FLD0P:
    case RL_A8_FLD1P:
        copy6(r, rdw(r, FLPTR), pc == RL_A8_FLD0P ? FR0 : FR1);
        return true;
    case RL_A8_FST0R:
        copy6(r, FR0, (uint16_t)(c->x | c->y << 8));
        wrw(r, FLPTR, (uint16_t)(c->x | c->y << 8));
        return true;
    case RL_A8_FST0P:
        copy6(r, FR0, rdw(r, FLPTR));
        return true;
    case RL_A8_FMOVE:
        copy6(r, FR0, FR1);
        return true;
    case RL_A8_EXP:
    case RL_A8_EXP10:
    case RL_A8_LOG:
    case RL_A8_LOG10: {
        x = load(r->mem, FR0);
        double v = to_double(&x);
        if (pc == RL_A8_LOG || pc == RL_A8_LOG10)
            ok = v > 0;
        else
            ok = true;
        if (ok) {
            v = pc == RL_A8_EXP ? exp(v) : pc == RL_A8_EXP10 ? pow(10.0, v) : pc == RL_A8_LOG ? log(v) : log10(v);
            ok = from_double(v, &z) && (v == 0 || fabs(v) < 1e98);
        }
        result(r, ok, &z);
        charge(r, 30000);
        return true;
    }
    default:
        break;
    }
/// coverage:end
    (void)FRE;
    (void)FR2;
    (void)FPSCR;
    return false;
}
