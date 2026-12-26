/**
 * @file support.c
 * @brief Helpers of the native methods: class names and lookup, output, Java's decimal form of floating-point values and its
 * minimum and maximum.
 */
#include "jvm.h"

#include <stdio.h>
#include <stdlib.h>

static const char *const primitive_names[][2] = {
    {"Z", "boolean"}, {"B", "byte"}, {"C", "char"},   {"S", "short"}, {"I", "int"},
    {"J", "long"},    {"F", "float"}, {"D", "double"}, {"V", "void"},
};

const char *rl_jvm_primitive_name(const rl_j_class *cls)
{
    for (size_t i = 0; i < sizeof primitive_names / sizeof primitive_names[0]; i++)
        if (strcmp(cls->name, primitive_names[i][0]) == 0)
            return primitive_names[i][1];
    return cls->name;
}

const rl_j_class *rl_jvm_primitive_class(const char *keyword)
{
    for (size_t i = 0; i < sizeof primitive_names / sizeof primitive_names[0]; i++)
        if (strcmp(keyword, primitive_names[i][1]) == 0) {
            const rl_j_class *c = rl_jvm_find_class(primitive_names[i][0]);
            return c && c->flags & RL_J_CLASS_PRIMITIVE ? c : NULL;
        }
    return NULL;
}

const rl_j_class *rl_jvm_find_class(const char *name)
{
    const rl_j_program *p = rl_jvm_g.img->prog;
    for (uint32_t i = 0; i < p->class_count; i++)
        if (strcmp(p->classes[i]->name, name) == 0)
            return p->classes[i];
    return NULL;
}

rl_j_ref rl_jvm_class_name(rl_j_env *e, const rl_j_class *cls)
{
    if (cls->flags & RL_J_CLASS_PRIMITIVE) {
        const char *k = rl_jvm_primitive_name(cls);
        return rl_j_string_mutf8(e, k, (uint32_t)strlen(k));
    }
    size_t n = strlen(cls->name);
    char *buf = malloc(n + 1);
    if (!buf) {
        rl_j_throw_new(e, rl_jvm_g.img->prog->lib->out_of_memory, NULL);
        return 0;
    }
    for (size_t i = 0; i < n; i++)
        buf[i] = cls->name[i] == '/' ? '.' : cls->name[i];
    rl_j_ref s = rl_j_string_mutf8(e, buf, (uint32_t)n);
    free(buf);
    return s;
}

void rl_jvm_write(rl_j_env *e, int32_t fd, rl_j_ref b, int32_t off, int32_t len)
{
    int32_t n = rl_j_array_length(e, b);
    if (e->exc)
        return;
    if (off < 0 || len < 0 || off > n - len) {
        rl_j_throw_index(e, off, n);
        return;
    }
    fwrite(rl_j_obj(b) + RL_J_ARRAY_DATA + off, 1, (size_t)len, fd == 2 ? stderr : stdout);
}

/**
 * @brief Java's form of a finite nonzero value whose decimal digits are digits (no leading or trailing zeros) and
 * whose value is 0.digits times ten to exp10.
 */
static size_t java_form(char *out, bool neg, const char *digits, int exp10)
{
    size_t k = 0;
    int nd = (int)strlen(digits);
    if (neg)
        out[k++] = '-';
    int sci = exp10 - 1;
    if (sci >= -3 && sci < 7) {
        if (exp10 <= 0) {
            out[k++] = '0';
            out[k++] = '.';
            for (int i = 0; i < -exp10; i++)
                out[k++] = '0';
            for (int i = 0; i < nd; i++)
                out[k++] = digits[i];
        } else {
            for (int i = 0; i < exp10; i++)
                out[k++] = i < nd ? digits[i] : '0';
            out[k++] = '.';
            if (nd > exp10)
                for (int i = exp10; i < nd; i++)
                    out[k++] = digits[i];
            else
                out[k++] = '0';
        }
    } else {
        out[k++] = digits[0];
        out[k++] = '.';
        if (nd > 1)
            for (int i = 1; i < nd; i++)
                out[k++] = digits[i];
        else
            out[k++] = '0';
        k += (size_t)sprintf(out + k, "E%d", sci);
    }
    out[k] = 0;
    return k;
}

/** @brief The digits and exponent of printf's %.*e form of x with prec digits after the point. */
static int sci_digits(double x, int prec, char *digits)
{
    char buf[64];
    snprintf(buf, sizeof buf, "%.*e", prec, x);
    size_t n = 0;
    char *p = buf;
    for (; *p && *p != 'e'; p++)
        if (*p >= '0' && *p <= '9')
            digits[n++] = *p;
    while (n > 1 && digits[n - 1] == '0')
        n--;
    digits[n] = 0;
    return atoi(p + 1) + 1;
}

static rl_j_ref special(rl_j_env *e, double x)
{
    const char *s = isnan(x) ? "NaN" : x > 0 ? "Infinity" : "-Infinity";
    return rl_j_string_mutf8(e, s, (uint32_t)strlen(s));
}

static rl_j_ref zero(rl_j_env *e, bool neg) { return rl_j_string_mutf8(e, neg ? "-0.0" : "0.0", neg ? 4u : 3u); }

rl_j_ref rl_jvm_double_string(rl_j_env *e, double d)
{
    if (isnan(d) || isinf(d))
        return special(e, d);
    if (d == 0)
        return zero(e, signbit(d));
    double x = fabs(d);
    char digits[40], out[64];
    int prec = 0;
    for (; prec < 17; prec++) {
        char buf[64];
        snprintf(buf, sizeof buf, "%.*e", prec, x);
        if (strtod(buf, NULL) == x)
            break;
    }
    if (prec == 0)
        prec = 1;
    int exp10 = sci_digits(x, prec, digits);
    size_t n = java_form(out, d < 0, digits, exp10);
    return rl_j_string_mutf8(e, out, (uint32_t)n);
}

rl_j_ref rl_jvm_float_string(rl_j_env *e, float f)
{
    if (isnan(f) || isinf(f))
        return special(e, f);
    if (f == 0)
        return zero(e, signbit(f));
    float x = fabsf(f);
    char digits[40], out[64];
    int prec = 0;
    for (; prec < 9; prec++) {
        char buf[64];
        snprintf(buf, sizeof buf, "%.*e", prec, (double)x);
        if (strtof(buf, NULL) == x)
            break;
    }
    if (prec == 0)
        prec = 1;
    int exp10 = sci_digits(x, prec, digits);
    size_t n = java_form(out, f < 0, digits, exp10);
    return rl_j_string_mutf8(e, out, (uint32_t)n);
}

float rl_jvm_fmax(float a, float b)
{
    if (isnan(a) || isnan(b))
        return NAN;
    if (a == 0 && b == 0)
        return signbit(a) ? b : a;
    return a >= b ? a : b;
}

float rl_jvm_fmin(float a, float b)
{
    if (isnan(a) || isnan(b))
        return NAN;
    if (a == 0 && b == 0)
        return signbit(a) ? a : b;
    return a <= b ? a : b;
}

double rl_jvm_dmax(double a, double b)
{
    if (isnan(a) || isnan(b))
        return NAN;
    if (a == 0 && b == 0)
        return signbit(a) ? b : a;
    return a >= b ? a : b;
}

double rl_jvm_dmin(double a, double b)
{
    if (isnan(a) || isnan(b))
        return NAN;
    if (a == 0 && b == 0)
        return signbit(a) ? a : b;
    return a <= b ? a : b;
}
