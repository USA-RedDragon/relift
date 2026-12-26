/**
 * @file clib.c
 * @brief The debug output path: SceLibKernel's sceClibPrintf, which formats
 * like C's printf with the guest's variadic arguments (r1 to r3, then the
 * stack, 64-bit values in an even register pair or at an 8-byte aligned
 * stack slot as the ARM procedure call standard passes them) and writes the
 * text to the debug output and the log. Returns the number of bytes.
 *
 * And the memory and string functions of psp2/kernel/clib.h that newlib's
 * start-up calls: sceClibMemset, sceClibMemcpy, sceClibMemmove (each returns
 * dst) and sceClibStrnlen. They run on guest memory; a range that is not
 * mapped stops the program with a report, as the console's fault would.
 */
#include "vita.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief The variadic arguments of the running import, from argument index i on. */
typedef struct varg {
    rl_ctx *c;
    unsigned i;
} varg;

static uint32_t next32(varg *v) { return vita_arg(v->c, v->i++); }

static uint64_t next64(varg *v)
{
    if (v->i & 1u)
        v->i++;
    uint64_t lo = vita_arg(v->c, v->i++);
    uint64_t hi = vita_arg(v->c, v->i++);
    return lo | hi << 32;
}

/** @brief Appends n bytes of s to out (size cap, length *len), keeping it terminated. */
static void put(char *out, size_t cap, size_t *len, const char *s, size_t n)
{
    for (size_t k = 0; k < n; k++, (*len)++)
        if (*len + 1 < cap)
            out[*len] = s[k];
    out[*len + 1 < cap ? *len : cap - 1] = 0;
}

/** @brief Formats fmt (a guest string) with the guest arguments from index first into out; the full length. */
static size_t format(rl_ctx *c, uint32_t fmt, unsigned first, char *out, size_t cap)
{
    varg v = { c, first };
    size_t len = 0;
    out[0] = 0;
    for (uint32_t a = fmt;; a++) {
        char ch;
        if (!vita_read(a, &ch, 1) || !ch)
            break;
        if (ch != '%') {
            put(out, cap, &len, &ch, 1);
            continue;
        }
        char spec[32] = "%";
        size_t sn = 1;
        int lng = 0;
        char conv = 0;
        for (;;) {
            if (!vita_read(++a, &ch, 1) || !ch) {
                a--;
                break;
            }
            if (ch == '*') {
                int w = (int)next32(&v);
                sn += (size_t)snprintf(spec + sn, sizeof spec - sn, "%d", w);
                continue;
            }
            if (ch == 'l') {
                lng++;
                continue;
            }
            if (ch == 'h' || ch == 'z' || ch == 'j' || ch == 't')
                continue;
            if (strchr("-+ #0123456789.", ch)) {
                if (sn + 1 < sizeof spec - 4)
                    spec[sn++] = ch;
                continue;
            }
            conv = ch;
            break;
        }
        if (!conv)
            break;
        char buf[512];
        int n = 0;
        spec[sn] = 0;
        switch (conv) {
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            char f[40];
            snprintf(f, sizeof f, "%sll%c", spec, conv);
            uint64_t x = lng >= 2 ? next64(&v) : next32(&v);
            if (lng < 2 && (conv == 'd' || conv == 'i'))
                x = (uint64_t)(int64_t)(int32_t)x;
            n = snprintf(buf, sizeof buf, f, (long long)x);
            break;
        }
        case 'c': {
            char f[40];
            snprintf(f, sizeof f, "%sc", spec);
            n = snprintf(buf, sizeof buf, f, (int)(char)next32(&v));
            break;
        }
        case 'p': {
            n = snprintf(buf, sizeof buf, "0x%x", next32(&v));
            break;
        }
        case 's': {
            char s[256];
            uint32_t p = next32(&v);
            if (!p || !vita_read_str(p, s, sizeof s))
                snprintf(s, sizeof s, "(null)");
            char f[40];
            snprintf(f, sizeof f, "%ss", spec);
            n = snprintf(buf, sizeof buf, f, s);
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G': {
            uint64_t bits = next64(&v);
            double d;
            memcpy(&d, &bits, sizeof d);
            char f[40];
            snprintf(f, sizeof f, "%s%c", spec, conv);
            n = snprintf(buf, sizeof buf, f, d);
            break;
        }
        case '%':
            buf[0] = '%';
            n = 1;
            break;
        default:
            buf[0] = '%';
            buf[1] = conv;
            n = 2;
            break;
        }
        if (n > 0)
            put(out, cap, &len, buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
    }
    return len;
}

static int clib_printf(rl_ctx *c, vita_thread *t)
{
    (void)t;
    char out[4096];
    size_t n = format(c, c->r[0], 1, out, sizeof out);
    size_t shown = n < sizeof out ? n : sizeof out - 1;
    if (vita_p.debug_out)
        vita_p.debug_out(out, shown);
    rl_log(RL_LOG_DEBUG, "vita", "sceClibPrintf: %.*s", (int)shown, out);
    c->r[0] = (uint32_t)n;
    return RL_OK;
}

/** @brief Stops for a bad range of fn at addr (size bytes). */
static int bad_range(rl_ctx *c, const char *fn, uint32_t addr, uint32_t size)
{
    char what[160];
    snprintf(what, sizeof what, "%s touches unmapped memory: 0x%08x, 0x%x bytes", fn, addr, size);
    return vita_stop(c, what);
}

static int clib_memset(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t dst = c->r[0], n = c->r[2];
    if (!vita_mem_ok(dst, n, true))
        return bad_range(c, "sceClibMemset", dst, n);
    uint8_t chunk[1024];
    memset(chunk, (int)(c->r[1] & 0xFFu), sizeof chunk);
    for (uint32_t done = 0; done < n;) {
        uint32_t k = n - done < sizeof chunk ? n - done : (uint32_t)sizeof chunk;
        vita_write(dst + done, chunk, k);
        done += k;
    }
    return RL_OK;
}

/** @brief Copies n bytes from src to dst in guest memory as memmove does. */
static int move(rl_ctx *c, const char *fn)
{
    uint32_t dst = c->r[0], src = c->r[1], n = c->r[2];
    if (!vita_mem_ok(src, n, false))
        return bad_range(c, fn, src, n);
    if (!vita_mem_ok(dst, n, true))
        return bad_range(c, fn, dst, n);
    uint8_t *buf = n ? malloc(n) : NULL;
    if (n && !buf)
        return bad_range(c, fn, src, n);
    vita_read(src, buf, n);
    vita_write(dst, buf, n);
    free(buf);
    return RL_OK;
}

static int clib_memcpy(rl_ctx *c, vita_thread *t)
{
    (void)t;
    return move(c, "sceClibMemcpy");
}

static int clib_memmove(rl_ctx *c, vita_thread *t)
{
    (void)t;
    return move(c, "sceClibMemmove");
}

static int clib_strnlen(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t s = c->r[0], max = c->r[1], n = 0;
    for (char ch; n < max; n++) {
        if (!vita_read(s + n, &ch, 1))
            return bad_range(c, "sceClibStrnlen", s + n, 1);
        if (!ch)
            break;
    }
    c->r[0] = n;
    return RL_OK;
}

/// coverage: vita/imports SceLibKernel:0xFA26BC62 SceLibKernel:0x632980D7 SceLibKernel:0x14E9DBD7 SceLibKernel:0x736753C8 SceLibKernel:0xAC595E68
const vita_hle vita_hle_clib[] = {
    { VITA_LIB_SCELIBKERNEL, 0xFA26BC62u, "sceClibPrintf", clib_printf },
    { VITA_LIB_SCELIBKERNEL, 0x632980D7u, "sceClibMemset", clib_memset },
    { VITA_LIB_SCELIBKERNEL, 0x14E9DBD7u, "sceClibMemcpy", clib_memcpy },
    { VITA_LIB_SCELIBKERNEL, 0x736753C8u, "sceClibMemmove", clib_memmove },
    { VITA_LIB_SCELIBKERNEL, 0xAC595E68u, "sceClibStrnlen", clib_strnlen },
};
const uint32_t vita_hle_clib_count = sizeof vita_hle_clib / sizeof vita_hle_clib[0];