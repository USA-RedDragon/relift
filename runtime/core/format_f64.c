/**
 * @file format_f64.c
 * The exact radix shift kernel is adapted from musl 1.2.5 fmt_fp,
 * revision 0784374d561435f7c787a555aeab8ede699ed298. See NOTICE-musl-fmt-fp.
 */
#include "relift/format_f64.h"

#include <string.h>

enum {
    LIMB_BASE = 1000000000,
    LIMB_DIGITS = 9,
    INTEGER_LIMBS = (309 + LIMB_DIGITS - 1) / LIMB_DIGITS,
    FRACTION_LIMBS = (1074 + LIMB_DIGITS - 1) / LIMB_DIGITS,
    LIMBS = INTEGER_LIMBS + FRACTION_LIMBS,
    HEX_DIGITS = 13,
};

typedef struct {
    char *out;
    size_t limit;
    size_t length;
} writer;

typedef struct {
    char digits[LIMBS * LIMB_DIGITS];
    int length;
    int exponent;
} decimal;

static int min_int(int a, int b) { return a < b ? a : b; }

static void write_span(writer *w, const char *digits, int n)
{
    if (w->length < w->limit) {
        size_t room = w->limit - w->length;
        size_t copy = (size_t)n < room ? (size_t)n : room;
        if (digits)
            memcpy(w->out + w->length, digits, copy);
        else
            memset(w->out + w->length, '0', copy);
    }
    w->length += (size_t)n;
}

static void write_char(writer *w, char c) { write_span(w, &c, 1); }

static void write_exponent(writer *w, char marker, int exponent, int min_digits)
{
    char buf[4];
    int i = sizeof(buf);
    unsigned magnitude = (unsigned)(exponent < 0 ? -exponent : exponent);
    write_char(w, marker);
    write_char(w, exponent < 0 ? '-' : '+');
    do {
        buf[--i] = (char)('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude || (int)sizeof(buf) - i < min_digits);
    write_span(w, buf + i, (int)sizeof(buf) - i);
}

static void write_hex(writer *w, uint64_t mantissa, int exponent, int precision, bool alternate, bool upper)
{
    const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (precision == RL_FORMAT_F64_DEFAULT) {
        precision = HEX_DIGITS;
        while (precision && (mantissa & 15) == 0) {
            mantissa >>= 4;
            --precision;
        }
    } else if (precision < HEX_DIGITS) {
        int shift = 4 * (HEX_DIGITS - precision);
        uint64_t half = UINT64_C(1) << (shift - 1);
        uint64_t tail = mantissa & ((half << 1) - 1);
        mantissa >>= shift;
        if (tail > half || (tail == half && (mantissa & 1))) ++mantissa;
    }
    int exact = min_int(precision, HEX_DIGITS);
    write_span(w, upper ? "0X" : "0x", 2);
    write_char(w, alphabet[mantissa >> (4 * exact)]);
    if (precision || alternate) write_char(w, '.');
    for (int i = exact - 1; i >= 0; --i) write_char(w, alphabet[(mantissa >> (4 * i)) & 15]);
    write_span(w, NULL, precision - exact);
    write_exponent(w, upper ? 'P' : 'p', exponent, 1);
}

static void zero_decimal(decimal *v)
{
    v->digits[0] = '0';
    v->length = 1;
    v->exponent = 0;
}

static void trim_decimal(decimal *v)
{
    while (v->length > 1 && v->digits[v->length - 1] == '0') --v->length;
}

/**
 * Limb INTEGER_LIMBS-1 contains the units digit. There are at most 309 integral
 * digits and 1074 fractional places. Multiplication only uses the integral
 * limbs; division by at most 2^9 per step makes each carry an exact limb.
 */
static void decode_decimal(decimal *v, uint64_t mantissa, int binary_exp)
{
    if (!mantissa) {
        zero_decimal(v);
        return;
    }
    uint32_t limbs[LIMBS];
    int first = INTEGER_LIMBS - 1;
    int end = INTEGER_LIMBS;
    limbs[first] = (uint32_t)(mantissa % LIMB_BASE);
    if (mantissa >= LIMB_BASE) limbs[--first] = (uint32_t)(mantissa / LIMB_BASE);
    while (binary_exp > 0) {
        int shift = min_int(binary_exp, 29);
        uint32_t carry = 0;
        for (int i = end - 1; i >= first; --i) {
            uint64_t x = ((uint64_t)limbs[i] << shift) + carry;
            limbs[i] = (uint32_t)(x % LIMB_BASE);
            carry = (uint32_t)(x / LIMB_BASE);
        }
        if (carry) limbs[--first] = carry;
        while (!limbs[end - 1]) --end;
        binary_exp -= shift;
    }
    while (binary_exp < 0) {
        int shift = min_int(-binary_exp, LIMB_DIGITS);
        uint32_t carry = 0;
        uint32_t mask = (UINT32_C(1) << shift) - 1;
        for (int i = first; i < end; ++i) {
            uint32_t remainder = limbs[i] & mask;
            limbs[i] = (limbs[i] >> shift) + carry;
            carry = (LIMB_BASE >> shift) * remainder;
        }
        if (carry) limbs[end++] = carry;
        if (!limbs[first]) ++first;
        binary_exp += shift;
    }
    int n = 0;
    v->exponent = LIMB_DIGITS * (INTEGER_LIMBS - first) - 1;
    for (int i = first; i < end; ++i) {
        uint32_t digit = 100000000;
        uint32_t x = limbs[i];
        if (i == first) {
            while (x < digit) {
                digit /= 10;
                --v->exponent;
            }
        }
        for (; digit; digit /= 10) {
            v->digits[n++] = (char)('0' + x / digit);
            x %= digit;
        }
    }
    v->length = n;
    trim_decimal(v);
}

/** The digits are exact and have no trailing zeroes, so any suffix beyond a 5 is sticky. */
static void round_decimal(decimal *v, int keep)
{
    if (keep >= v->length) return;
    if (keep < 0) {
        zero_decimal(v);
        return;
    }
    char discarded = v->digits[keep];
    bool up = discarded > '5' ||
              (discarded == '5' && (v->length > keep + 1 || (keep && ((v->digits[keep - 1] - '0') & 1))));
    if (up) {
        while (keep && v->digits[keep - 1] == '9') --keep;
        if (!keep) {
            v->digits[0] = '1';
            v->length = 1;
            ++v->exponent;
            return;
        }
        ++v->digits[keep - 1];
    }
    if (!keep) {
        zero_decimal(v);
        return;
    }
    v->length = keep;
    trim_decimal(v);
}

static void write_digits(writer *w, const decimal *v, int start, int count)
{
    if (start < 0) {
        int n = min_int(-start, count);
        write_span(w, NULL, n);
        start += n;
        count -= n;
    }
    if (count && start < v->length) {
        int n = min_int(v->length - start, count);
        write_span(w, v->digits + start, n);
        count -= n;
    }
    write_span(w, NULL, count);
}

static void write_decimal(writer *w, const decimal *v, int precision, bool scientific, bool alternate, bool upper)
{
    int integral = scientific ? 1 : v->exponent + 1;
    if (integral > 0)
        write_digits(w, v, 0, integral);
    else
        write_char(w, '0');
    if (precision || alternate) write_char(w, '.');
    write_digits(w, v, integral, precision);
    if (scientific) write_exponent(w, upper ? 'E' : 'e', v->exponent, 2);
}

int rl_format_f64(char *out, size_t cap, uint64_t bits, char conversion, int precision, bool alternate)
{
    if (cap && !out) return -1;
    if (cap) *out = '\0';
    if (precision < RL_FORMAT_F64_DEFAULT || precision > RL_FORMAT_F64_MAX_PRECISION) return -1;

    bool upper = conversion == 'F' || conversion == 'E' || conversion == 'G' || conversion == 'A';
    char spec = upper ? (char)(conversion - 'A' + 'a') : conversion;
    if (spec != 'f' && spec != 'e' && spec != 'g' && spec != 'a') return -1;

    writer w = { out, cap ? cap - 1 : 0, 0 };
    if (bits >> 63) write_char(&w, '-');
    int biased = (int)((bits >> 52) & 2047);
    uint64_t mantissa = bits & UINT64_C(0xfffffffffffff);
    if (biased == 2047) {
        write_span(&w, mantissa ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf"), 3);
    } else {
        if (biased) mantissa |= UINT64_C(1) << 52;
        int exponent = biased ? biased - 1023 : mantissa ? -1022 : 0;
        if (spec == 'a') {
            write_hex(&w, mantissa, exponent, precision, alternate, upper);
        } else {
            decimal v;
            decode_decimal(&v, mantissa, exponent - 52);
            int p = precision == RL_FORMAT_F64_DEFAULT ? 6 : precision;
            bool scientific = spec == 'e';
            if (spec == 'g') {
                if (!p) p = 1;
                round_decimal(&v, p);
                scientific = v.exponent < -4 || v.exponent >= p;
                if (!alternate) p = v.length;
                p -= scientific ? 1 : v.exponent + 1;
                if (p < 0) p = 0;
            } else {
                round_decimal(&v, p + (scientific ? 1 : v.exponent + 1));
            }
            write_decimal(&w, &v, p, scientific, alternate, upper);
        }
    }
    if (cap) out[w.length < w.limit ? w.length : w.limit] = '\0';
    return (int)w.length;
}
