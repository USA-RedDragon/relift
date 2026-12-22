/**
 * @file kernel_libc.c
 * @brief The kernel's C library calls (A0h and B0h): string, memory and
 * number functions, the TTY (Printf, puts, putchar), the heap, rand and
 * setjmp. Facts: psx-spx "BIOS String Functions", "BIOS Memory Fill/Copy/
 * Compare", "BIOS Number/String/Character Conversion", "BIOS TTY Console",
 * "BIOS Memory Allocation" and "BIOS Misc Functions", including the bugs
 * the page lists: each bugged function here has the bug.
 *
 * inferred: the heap's block layout. psx-spx gives the handle, the 4-byte
 * rounding, that free sets bit 0 of the word at [buf-4], and that malloc
 * fails before InitHeap; the header's other bits and the search order are
 * a first-fit list of blocks whose header is the block's size with bit 0
 * set when free.
 */
#include "kernel_libc.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t rd(rl_ctx *c, uint32_t a, uint32_t size)
{
    uint32_t v = 0;
    rl_ps1_read(c->machine, a & 0x1FFFFFFFu, size, &v);
    return v;
}

static void wr(rl_ctx *c, uint32_t a, uint32_t size, uint32_t v) { rl_ps1_write(c->machine, a & 0x1FFFFFFFu, size, v); }

static uint8_t rb(rl_ctx *c, uint32_t a) { return (uint8_t)rd(c, a, 1); }
static void wb(rl_ctx *c, uint32_t a, uint8_t v) { wr(c, a, 1, v); }

static uint32_t g_rand = 1;
static uint32_t g_heap, g_heap_size;
static uint32_t g_strtok;
static uint32_t g_col;

/** @brief Writes a byte to the TTY: the host's standard error. */
static void tty_raw(uint8_t ch) { fputc(ch, stderr); }

/** @brief putchar: tab expands to the next multiple of 8 columns, LF to CR LF. */
static void tty_putc(uint8_t ch)
{
    if (ch == 9) {
        do {
            tty_raw(' ');
            g_col++;
        } while (g_col & 7u);
    } else if (ch == 10) {
        tty_raw(13);
        tty_raw(10);
        g_col = 0;
    } else {
        tty_raw(ch);
        g_col = ch == 13 ? 0 : ch >= 32 ? g_col + 1 : g_col;
    }
}

/** @brief Printf's formatter: psx-spx's escapes and prefixes. */
static uint32_t do_printf(rl_ctx *c, uint32_t fmt, uint32_t next_arg)
{
    uint32_t args[4] = {c->r[5], c->r[6], c->r[7], 0};
    uint32_t sp = c->r[29] + 16u;
    uint32_t n = 0, argi = 0;
    (void)next_arg;
#define ARG() (argi < 3 ? args[argi++] : rd(c, sp + 4u * (argi++ - 3u), 4))
    uint32_t count = 0;
    for (uint32_t p = fmt; rb(c, p); p++) {
        uint8_t ch = rb(c, p);
        if (ch != '%') {
            tty_putc(ch);
            count++;
            continue;
        }
        bool plus = false, space = false, left = false, alt = false, zero = false, half = false, haveprec = false;
        int32_t width = 0, prec = 0;
        for (;; p++) {
            uint8_t f = rb(c, p + 1);
            if (f == '+') plus = true;
            else if (f == ' ') space = true;
            else if (f == '-') left = true;
            else if (f == '#') alt = true;
            else if (f == '0') zero = true;
            else break;
        }
        p++;
        if (rb(c, p) == '*') {
            width = (int32_t)ARG();
            if (width < 0) {
                left = true;
                width = -width;
            }
            p++;
        } else {
            while (rb(c, p) >= '0' && rb(c, p) <= '9')
                width = width * 10 + (rb(c, p++) - '0');
        }
        /* The BIOS takes a '-' after the width as the left-justify flag too (ps1-tests cpu/access-time prints "%2d.%2-d" and its capture shows the value left-justified). */
        if (rb(c, p) == '-') {
            left = true;
            p++;
        }
        if (rb(c, p) == '.') {
            haveprec = true;
            p++;
            if (rb(c, p) == '*') {
                prec = (int32_t)ARG();
                p++;
            } else {
                while (rb(c, p) >= '0' && rb(c, p) <= '9')
                    prec = prec * 10 + (rb(c, p++) - '0');
            }
        }
        while (rb(c, p) == 'h' || rb(c, p) == 'l' || rb(c, p) == 'L') {
            if (rb(c, p) == 'h')
                half = true;
            if (rb(c, p) == 'l')
                half = false;
            p++;
        }
        uint8_t conv = rb(c, p);
        char buf[40];
        const char *s = buf;
        uint32_t len = 0;
        char sign = 0;
        bool numeric = false;
        switch (conv) {
        case 0:
            return count;
        case 'c':
            buf[0] = (char)ARG();
            len = 1;
            break;
        case 's': {
            uint32_t a = ARG();
            /* a string is read straight from guest memory below */
            uint32_t l = 0;
            while (rb(c, a + l) && !(haveprec && (int32_t)l >= prec))
                l++;
            int32_t pad = width > (int32_t)l ? width - (int32_t)l : 0;
            for (int32_t i = 0; !left && i < pad; i++, count++)
                tty_putc(' ');
            for (uint32_t i = 0; i < l; i++, count++)
                tty_putc(rb(c, a + i));
            for (int32_t i = 0; left && i < pad; i++, count++)
                tty_putc(' ');
            continue;
        }
        case 'i': case 'd': case 'D': case 'u': case 'U': case 'o': case 'O': case 'p': case 'x': case 'X': {
            uint32_t v = ARG();
            bool sgn = conv == 'i' || conv == 'd' || conv == 'D';
            uint32_t base = (conv == 'o' || conv == 'O') ? 8 : (conv == 'p' || conv == 'x' || conv == 'X') ? 16 : 10;
            if (half && conv != 'D' && conv != 'U' && conv != 'O' && conv != 'p')
                v = (uint32_t)(int32_t)(int16_t)v; /* sign-expands, also for the unsigned codes */
            if (sgn && (int32_t)v < 0) {
                sign = '-';
                v = -v;
            } else if (sgn && plus)
                sign = '+';
            else if (sgn && space)
                sign = ' ';
            const char *dig = conv == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            char t[40];
            int tn = 0;
            do {
                t[tn++] = dig[v % base];
                v /= base;
            } while (v);
            len = 0;
            for (int i = tn - 1; i >= 0; i--)
                buf[len++] = t[i];
            numeric = true;
            if (alt && base == 8 && buf[0] != '0') {
                memmove(buf + 1, buf, len);
                buf[0] = '0';
                len++;
            }
            if (alt && base == 16) {
                memmove(buf + 2, buf, len);
                buf[0] = '0';
                buf[1] = conv == 'X' ? 'X' : 'x';
                len += 2;
            }
            break;
        }
        case 'n': {
            uint32_t a = ARG();
            if (half)
                wr(c, a, 2, count);
            else
                wr(c, a, 4, count);
            continue;
        }
        case '%':
            buf[0] = '%';
            len = 1;
            break;
        default:
            buf[0] = (char)conv;
            len = 1;
            break;
        }
        (void)n;
        uint32_t total = len + (sign ? 1u : 0u);
        int32_t pad = width > (int32_t)total ? width - (int32_t)total : 0;
        if (!left && !(numeric && zero))
            for (int32_t i = 0; i < pad; i++, count++)
                tty_putc(' ');
        if (sign) {
            tty_putc((uint8_t)sign);
            count++;
        }
        if (numeric && zero && !left)
            for (int32_t i = 0; i < pad; i++, count++)
                tty_putc('0');
        for (uint32_t i = 0; i < len; i++, count++)
            tty_putc((uint8_t)s[i]);
        if (left)
            for (int32_t i = 0; i < pad; i++, count++)
                tty_putc(' ');
    }
#undef ARG
    return count;
}

static uint32_t digit_of(uint8_t ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if ((ch | 0x20u) >= 'a' && (ch | 0x20u) <= 'z')
        return (ch | 0x20u) - 'a' + 10u;
    return 9999999u;
}

static bool blank(uint8_t ch) { return (ch >= 9 && ch <= 13) || ch == ' '; }

/** @brief strtol and its relatives: the prefixes "0b", "0x" and "o" override the base, a "-" is taken unless unsigned. */
static uint32_t do_strtol(rl_ctx *c, uint32_t src, uint32_t end, uint32_t base, bool is_signed, bool zero_octal)
{
    if (!src)
        return 0;
    uint32_t p = src;
    while (blank(rb(c, p)))
        p++;
    bool neg = false;
    if (is_signed && rb(c, p) == '-') {
        neg = true;
        p++;
    }
    if (base < 2 || base > 36)
        base = 10;
    if (base <= 11 || true) {
        uint8_t a = rb(c, p), b = rb(c, p + 1) | 0x20u;
        if (a == '0' && b == 'b') {
            base = 2;
            p += 2;
        } else if (a == '0' && b == 'x') {
            base = 16;
            p += 2;
        } else if ((a | 0x20u) == 'o') {
            base = 8;
            p += 1;
        } else if (zero_octal && a == '0') {
            base = 8;
            p += 1;
        }
    }
    uint32_t v = 0;
    for (;; p++) {
        uint32_t d = digit_of(rb(c, p));
        if (d >= base)
            break;
        v = v * base + d;
    }
    if (end)
        wr(c, end, 4, p);
    return neg ? -v : v;
}

static void copy(rl_ctx *c, uint32_t dst, uint32_t src, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        wb(c, dst + i, rb(c, src + i));
}

/* Heap: blocks of [header word][payload], header = payload size | 1 when free. */
static uint32_t heap_alloc(rl_ctx *c, uint32_t base, uint32_t size_total, uint32_t want)
{
    want = (want + 3u) & ~3u;
    uint32_t p = base;
    while (p + 4u <= base + size_total) {
        uint32_t h = rd(c, p, 4), sz = h & ~3u;
        if (p + 4u + sz > base + size_total || (sz == 0 && !(h & 1u)))
            break;
        if (h & 1u) {
            /* merge following free blocks */
            for (uint32_t q = p + 4u + sz; q + 4u <= base + size_total && (rd(c, q, 4) & 1u); q = p + 4u + sz)
                sz += 4u + (rd(c, q, 4) & ~3u);
            wr(c, p, 4, sz | 1u);
            if (sz >= want) {
                if (sz >= want + 8u) {
                    wr(c, p + 4u + want, 4, (sz - want - 4u) | 1u);
                    sz = want;
                }
                wr(c, p, 4, sz);
                return p + 4u;
            }
        }
        p += 4u + sz;
    }
    return 0;
}

static uint32_t strlen_g(rl_ctx *c, uint32_t s)
{
    uint32_t n = 0;
    while (rb(c, s + n))
        n++;
    return n;
}

/**
 * @brief Runs one library call: cls 'A' or 'B', function number in $t1. On
 * true the call is done ($v0 set; $ra is where the vector returns to).
 */
bool ps1_kernel_libc(rl_ctx *c, char cls, uint32_t fn)
{
    uint32_t a0 = c->r[4], a1 = c->r[5], a2 = c->r[6], a3 = c->r[7];
    (void)a3;
    if (cls == 'B') {
        switch (fn) {
        case 0x3F: fn = 0x3E; cls = 'A'; break; /* puts */
        case 0x3D: fn = 0x3C; cls = 'A'; break; /* putchar */
        case 0x3C: fn = 0x3B; cls = 'A'; break; /* getchar */
        case 0x3E: fn = 0x3D; cls = 'A'; break; /* gets */
        default: break;
        }
    }
    if (cls != 'A')
        return false;
    switch (fn) {
    case 0x3F: /* Printf */
        c->r[2] = do_printf(c, a0, 0);
        return true;
    /* coverage: ps1/modes bios.A0.3E */
    case 0x3E: /* puts */
        if (!a0) {
            for (const char *z = "<NULL>"; *z; z++)
                tty_putc((uint8_t)*z);
        } else {
            for (uint32_t i = 0; rb(c, a0 + i); i++)
                tty_putc(rb(c, a0 + i));
        }
        c->r[2] = 0;
        return true;
    case 0x3C: /* putchar */
        tty_putc((uint8_t)a0);
        c->r[2] = 0;
        return true;
    case 0x3B: /* getchar: nothing is typed on the TTY */
        c->r[2] = 0;
        return true;
    case 0x2A: /* memcpy */
        c->r[2] = a0;
        if (a0 && a2 <= 0x7FFFFFFFu)
            copy(c, a0, a1, a2);
        return true;
    case 0x27: /* bcopy(src, dst, len) */
        c->r[2] = a0;
        if (a0 && a2 <= 0x7FFFFFFFu)
            copy(c, a1, a0, a2);
        return true;
    case 0x2B: /* memset */
        c->r[2] = (a0 && a2 <= 0x7FFFFFFFu && a2) ? a0 : 0;
        if (a0 && a2 <= 0x7FFFFFFFu)
            for (uint32_t i = 0; i < a2; i++)
                wb(c, a0 + i, (uint8_t)a1);
        return true;
    case 0x28: /* bzero */
        c->r[2] = (a0 && a1 <= 0x7FFFFFFFu && a1) ? a0 : 0;
        if (a0 && a1 <= 0x7FFFFFFFu)
            for (uint32_t i = 0; i < a1; i++)
                wb(c, a0 + i, 0);
        return true;
    case 0x2C: /* memmove: the backwards variant moves len+1 bytes */
        c->r[2] = a0;
        if (!a0 || a2 > 0x7FFFFFFFu)
            return true;
        if (a1 < a0 && a0 >= a1 + a2) {
            for (uint32_t i = a2 + 1u; i-- > 0;)
                wb(c, a0 + i, rb(c, a1 + i));
        } else {
            copy(c, a0, a1, a2);
        }
        return true;
    case 0x2D: /* memcmp: returns the difference of the bytes after the first mismatch */
    case 0x29: /* bcmp */
        c->r[2] = 0;
        if (!a0 || !a1 || a2 > 0x7FFFFFFFu)
            return true;
        for (uint32_t i = 0; i < a2; i++)
            if (rb(c, a0 + i) != rb(c, a1 + i)) {
                c->r[2] = (uint32_t)((int32_t)rb(c, a0 + i + 1) - (int32_t)rb(c, a1 + i + 1));
                break;
            }
        return true;
    case 0x2E: /* memchr */
        c->r[2] = 0;
        if (a0 && a2 <= 0x7FFFFFFFu)
            for (uint32_t i = 0; i < a2; i++)
                if (rb(c, a0 + i) == (uint8_t)a1) {
                    c->r[2] = a0 + i;
                    break;
                }
        return true;
    case 0x15: /* strcat */
        if (!a0 || !a1)
            return (c->r[2] = 0, true);
        copy(c, a0 + strlen_g(c, a0), a1, strlen_g(c, a1) + 1u);
        c->r[2] = a0;
        return true;
    case 0x16: { /* strncat: at most max(0,maxlen)+1 source characters, the last replaced by 0 */
        if (!a0 || !a1)
            return (c->r[2] = 0, true);
        uint32_t d = a0 + strlen_g(c, a0), maxsrc = ((int32_t)a2 > 0 ? a2 : 0) + 1u, i = 0;
        for (; i < maxsrc && rb(c, a1 + i); i++)
            wb(c, d + i, rb(c, a1 + i));
        if (i >= maxsrc)
            i = maxsrc - 1u;
        wb(c, d + i, 0);
        c->r[2] = a0;
        return true;
    }
    case 0x17: /* strcmp */
    case 0x18: { /* strncmp */
        if (!a0 || !a1) {
            c->r[2] = a0 == a1 ? 0 : !a0 ? 0xFFFFFFFFu : 1u;
            return true;
        }
        uint32_t lim = fn == 0x18 ? a2 : 0xFFFFFFFFu;
        c->r[2] = 0;
        for (uint32_t i = 0; i < lim; i++) {
            int32_t x = (int8_t)rb(c, a0 + i), y = (int8_t)rb(c, a1 + i);
            if (x != y) {
                c->r[2] = (uint32_t)(x - y);
                break;
            }
            if (!x)
                break;
        }
        return true;
    }
    case 0x19: /* strcpy */
        if (!a0 || !a1)
            return (c->r[2] = 0, true);
        copy(c, a0, a1, strlen_g(c, a1) + 1u);
        c->r[2] = a0;
        return true;
    case 0x1A: { /* strncpy */
        if (!a0 || !a1)
            return (c->r[2] = 0, true);
        uint32_t i = 0;
        for (; i < a2 && rb(c, a1 + i); i++)
            wb(c, a0 + i, rb(c, a1 + i));
        for (; i < a2; i++)
            wb(c, a0 + i, 0);
        c->r[2] = a0;
        return true;
    }
    case 0x1B: /* strlen */
        c->r[2] = a0 ? strlen_g(c, a0) : 0;
        return true;
    /// coverage: ps1/modes bios.A0.group.string
    case 0x1C: case 0x1E: /* index, strchr */
    case 0x1D: case 0x1F: { /* rindex, strrchr */
        c->r[2] = 0;
        if (!a0)
            return true;
        bool last = fn == 0x1D || fn == 0x1F;
        for (uint32_t i = 0;; i++) {
            uint8_t ch = rb(c, a0 + i);
            if (ch == (uint8_t)a1) {
                c->r[2] = a0 + i;
                if (!last)
                    break;
            }
            if (!ch)
                break;
        }
        return true;
    }
    case 0x20: { /* strpbrk: returns src when nothing matches, unless src is empty */
        c->r[2] = 0;
        if (!a0)
            return true;
        if (!rb(c, a0))
            return true;
        c->r[2] = a0;
        for (uint32_t i = 0; rb(c, a0 + i); i++)
            for (uint32_t j = 0; rb(c, a1 + j); j++)
                if (rb(c, a0 + i) == rb(c, a1 + j))
                    return (c->r[2] = a0 + i, true);
        return true;
    }
    case 0x21: case 0x22: { /* strspn, strcspn: as psx-spx describes them: the first occurrence of a character that is (strspn) or is not (strcspn) in the list */
        uint32_t i = 0;
        for (; rb(c, a0 + i); i++) {
            bool in = false;
            for (uint32_t j = 0; rb(c, a1 + j); j++)
                in |= rb(c, a0 + i) == rb(c, a1 + j);
            if (in == (fn == 0x21))
                break;
        }
        c->r[2] = i;
        return true;
    }
    case 0x23: { /* strtok: the first call copies the string to a 100h-byte buffer in kernel variables */
        enum { BUF = 0xB000 };
        if (a0) {
            uint32_t n = strlen_g(c, a0);
            copy(c, BUF, a0, n + 1u);
            g_strtok = BUF;
        }
        if (!g_strtok || !rb(c, g_strtok))
            return (c->r[2] = 0, g_strtok = 0, true);
        uint32_t start = g_strtok, p = start;
        uint32_t nl = strlen_g(c, a1);
        while (rb(c, p)) {
            bool sep = false;
            for (uint32_t j = 0; j < nl; j++)
                sep |= rb(c, p) == rb(c, a1 + j);
            if (sep)
                break;
            p++;
        }
        if (rb(c, p)) {
            uint8_t s = rb(c, p);
            wb(c, p, 0);
            p++;
            /* inferred: the skip of following separators works only for a one-character list (psx-spx's two examples) */
            if (nl == 1)
                while (rb(c, p) == s)
                    p++;
        }
        g_strtok = p;
        c->r[2] = start;
        return true;
    }
    case 0x24: { /* strstr: after a failed partial match it goes on at the current position, not the old one plus 1 */
        c->r[2] = 0;
        uint32_t n = strlen_g(c, a1);
        uint32_t s = a0, k = 0;
        if (!n)
            return (c->r[2] = a0, true);
        while (rb(c, s)) {
            if (rb(c, s) == rb(c, a1 + k)) {
                s++;
                if (++k == n)
                    return (c->r[2] = s - n, true);
            } else if (k) {
                k = 0;
            } else {
                s++;
            }
        }
        return true;
    }
    case 0x0E: case 0x0F: /* abs, labs */
        c->r[2] = (int32_t)a0 < 0 ? -a0 : a0;
        return true;
    case 0x0A: { /* todigit */
        uint8_t ch = (uint8_t)a0;
        c->r[2] = digit_of(ch);
        return true;
    }
    case 0x25: case 0x26: { /* toupper, tolower: for 00h..7Fh */
        uint32_t ch = a0 & 0xFFu;
        if (fn == 0x25 && ch >= 'a' && ch <= 'z')
            ch -= 32;
        if (fn == 0x26 && ch >= 'A' && ch <= 'Z')
            ch += 32;
        c->r[2] = ch;
        return true;
    }
    case 0x0C: c->r[2] = do_strtol(c, a0, a1, a2, false, false); return true;
    case 0x0D: c->r[2] = do_strtol(c, a0, a1, a2, true, false); return true;
    case 0x10: case 0x11: c->r[2] = do_strtol(c, a0, 0, 10, true, true); return true;
    case 0x12: { /* atob(src, num_dst): [dst] = value, $v0 = the end address */
        uint32_t end = 0x1F800000u + 0x3F0u; /* a scratch word for the end address */
        uint32_t v = do_strtol(c, a0, end, 10, true, false);
        c->r[2] = rd(c, end, 4);
        wr(c, a1, 4, v);
        return true;
    }
    case 0x2F: /* rand */
        g_rand = g_rand * 0x41C64E6Du + 0x3039u;
        c->r[2] = (g_rand >> 16) & 0x7FFFu;
        return true;
    case 0x30: /* srand */
        g_rand = a0;
        c->r[2] = 0;
        return true;
    case 0x13: /* setjmp(buf) */
        wr(c, a0, 4, c->r[31]);
        wr(c, a0 + 4, 4, c->r[29]);
        wr(c, a0 + 8, 4, c->r[30]);
        for (uint32_t i = 0; i < 8; i++)
            wr(c, a0 + 12 + 4 * i, 4, c->r[16 + i]);
        wr(c, a0 + 0x2C, 4, c->r[28]);
        c->r[2] = 0;
        return true;
    case 0x14: /* longjmp(buf, param): param is not clamped */
        c->r[31] = rd(c, a0, 4);
        c->r[29] = rd(c, a0 + 4, 4);
        c->r[30] = rd(c, a0 + 8, 4);
        for (uint32_t i = 0; i < 8; i++)
            c->r[16 + i] = rd(c, a0 + 12 + 4 * i, 4);
        c->r[28] = rd(c, a0 + 0x2C, 4);
        c->r[2] = a1;
        return true;
    case 0x39: /* InitHeap(addr, size): one free block */
        g_heap = a0;
        g_heap_size = a1;
        if (a1 >= 8u)
            wr(c, a0, 4, (a1 - 4u) | 1u);
        c->r[2] = 0;
        return true;
    case 0x33: /* malloc */
        c->r[2] = g_heap ? heap_alloc(c, g_heap, g_heap_size, a0) : 0;
        return true;
    case 0x34: /* free: sets bit 0 of [buf-4] */
        wr(c, a0 - 4u, 4, rd(c, a0 - 4u, 4) | 1u);
        c->r[2] = 0;
        return true;
    case 0x37: { /* calloc */
        uint32_t n = a0 * a1, p = g_heap ? heap_alloc(c, g_heap, g_heap_size, n) : 0;
        for (uint32_t i = 0; p && i < n; i++)
            wb(c, p + i, 0);
        c->r[2] = p;
        return true;
    }
    case 0x38: { /* realloc: copies new_size bytes from the old block */
        if (!a0) {
            c->r[2] = g_heap ? heap_alloc(c, g_heap, g_heap_size, a1) : 0;
        } else if (!a1) {
            wr(c, a0 - 4u, 4, rd(c, a0 - 4u, 4) | 1u);
            c->r[2] = 0;
        } else {
            uint32_t p = g_heap ? heap_alloc(c, g_heap, g_heap_size, a1) : 0;
            if (p)
                copy(c, p, a0, a1);
            wr(c, a0 - 4u, 4, rd(c, a0 - 4u, 4) | 1u);
            c->r[2] = p;
        }
        return true;
    }
    default:
        return false;
    }
}
