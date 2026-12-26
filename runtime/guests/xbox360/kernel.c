/**
 * @file kernel.c
 * @brief The kernel exports this layer implements, by library and ordinal:
 * xboxkrnl.exe's DbgPrint for now. Each is a host function the thunk of its
 * import is bound to; it reads its arguments from r3 up and returns to LR.
 */
#include "xbox360.h"

#include <stdio.h>
#include <string.h>

/** @brief The register arguments: r3 to r10. */
#define REG_ARGS 8u

static uint64_t arg(rl_ctx *c, unsigned i) { return i < REG_ARGS ? c->r[3 + i] : 0; }

static void emit(char *out, size_t cap, size_t *n, char ch)
{
    if (*n + 1 < cap)
        out[*n] = ch;
    ++*n;
}

static void emit_num(char *out, size_t cap, size_t *n, uint64_t v, unsigned base, bool neg, bool upper, int width,
                     char pad)
{
    char tmp[24];
    int k = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        tmp[k++] = digits[v % base];
        v /= base;
    } while (v);
    if (neg)
        tmp[k++] = '-';
    for (int w = k; w < width; w++)
        emit(out, cap, n, pad);
    while (k)
        emit(out, cap, n, tmp[--k]);
}

size_t rl_xbox360_format(rl_ctx *c, uint8_t *mem, uint32_t fmt, unsigned first, char *out, size_t cap)
{
    size_t n = 0;
    unsigned ai = first;
    for (uint32_t at = fmt;; at++) {
        char ch = (char)mem[at];
        if (!ch)
            break;
        if (ch != '%') {
            emit(out, cap, &n, ch);
            continue;
        }
        char pad = ' ';
        int width = 0;
        ch = (char)mem[++at];
        if (ch == '0') {
            pad = '0';
            ch = (char)mem[++at];
        }
        while (ch >= '0' && ch <= '9') {
            width = width * 10 + (ch - '0');
            ch = (char)mem[++at];
        }
        bool wide = false;
        while (ch == 'l' || ch == 'h' || ch == 'I') {
            if (ch == 'l' && mem[at + 1] == 'l')
                wide = true;
            ch = (char)mem[++at];
        }
        if (!ch)
            break;
        if (ch == '%') {
            emit(out, cap, &n, '%');
            continue;
        }
        if (ai >= first + REG_ARGS) {
            rl_guest_fatal(c, "xbox360", "DbgPrint with more than %u register arguments", REG_ARGS);
            break;
        }
        uint64_t v = arg(c, ai++);
        uint64_t u = wide ? v : (uint32_t)v;
        switch (ch) {
        case 's':
            for (uint32_t s = (uint32_t)v; mem[s]; s++)
                emit(out, cap, &n, (char)mem[s]);
            break;
        case 'c': emit(out, cap, &n, (char)v); break;
        case 'd':
        case 'i': {
            int64_t sv = wide ? (int64_t)v : (int64_t)(int32_t)v;
            emit_num(out, cap, &n, sv < 0 ? (uint64_t)-sv : (uint64_t)sv, 10, sv < 0, false, width, pad);
            break;
        }
        case 'u': emit_num(out, cap, &n, u, 10, false, false, width, pad); break;
        case 'x': emit_num(out, cap, &n, u, 16, false, false, width, pad); break;
        case 'X': emit_num(out, cap, &n, u, 16, false, true, width, pad); break;
        case 'p': emit_num(out, cap, &n, (uint32_t)v, 16, false, false, 8, '0'); break;
        default: emit(out, cap, &n, '%'); emit(out, cap, &n, ch); break;
        }
    }
    if (cap)
        out[n < cap ? n : cap - 1] = 0;
    return n;
}

/** @brief xboxkrnl.exe ordinal 3, DbgPrint: formats to stdout and answers STATUS_SUCCESS. */
static uint64_t dbg_print(rl_ctx *c, uint8_t *mem)
{
    char buf[4096];
    size_t n = rl_xbox360_format(c, mem, (uint32_t)c->r[3], 1, buf, sizeof buf);
    fwrite(buf, 1, n < sizeof buf ? n : sizeof buf - 1, stdout);
    fflush(stdout);
    c->r[3] = 0;
    return c->lr;
}

typedef struct export_def {
    const char *library;
    uint32_t ordinal;
    const char *name;
    rl_fn fn;
} export_def;

/// coverage:region xbox360/kernel kind=entries args=2
static const export_def g_exports[] = {
    {"xboxkrnl.exe", 3, "DbgPrint", dbg_print},
};
/// coverage:end

static const export_def *lookup(const char *library, uint32_t ordinal)
{
    for (size_t i = 0; i < sizeof g_exports / sizeof g_exports[0]; i++)
        if (g_exports[i].ordinal == ordinal && !strcmp(g_exports[i].library, library))
            return &g_exports[i];
    return NULL;
}

rl_fn rl_xbox360_kernel_find(const char *library, uint32_t ordinal)
{
    const export_def *e = lookup(library, ordinal);
    return e ? e->fn : NULL;
}

const char *rl_xbox360_export_name(const char *library, uint32_t ordinal)
{
    const export_def *e = lookup(library, ordinal);
    return e ? e->name : NULL;
}
