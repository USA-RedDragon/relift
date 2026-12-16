/* SysV x86-64 va_list: GP offset, FP offset, stack cursor, register save area.
 * Never pass a guest va_list or a guest format string to host libc. */
typedef struct {
    uint64_t stack, save;
    unsigned gp;
} sysv_words;

static int sysv_word(rl_ctx *c, uint8_t *mem, sysv_words *ap, uint64_t *v)
{
    uint64_t at;
    if (ap->gp < 48) {
        if (ap->save > UINT64_MAX - ap->gp) {
            embed_fault(c, MEMORY);
            return 0;
        }
        at = ap->save + ap->gp;
        ap->gp += 8;
    } else {
        at = ap->stack;
        ap->stack += 8;
    }
    if (!embed_access(c, at, 8, 0, 1))
        return 0;
    *v = rl_ld64(mem, at);
    return 1;
}

typedef struct {
    uint8_t *mem;
    uint64_t addr, cap, used;
} sysv_wout;

static int sysv_emit_wchar(sysv_wout *dst, uint32_t ch)
{
    if (dst->used >= dst->cap - 1)
        return 0;
    rl_st32(dst->mem, dst->addr + dst->used * 4, ch);
    ++dst->used;
    return 1;
}

static int sysv_emit_number(sysv_wout *dst, uint64_t v, uint32_t spec, unsigned width, int zero, int wide)
{
    int sign = spec == 'i' || spec == 'd';
    if (!wide)
        v = sign ? (uint64_t)(int64_t)(int32_t)v : (uint32_t)v;
    int neg = sign && (v >> 63);
    if (neg)
        v = 0 - v;
    const char *digits = spec == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
    unsigned radix = spec == 'x' || spec == 'X' ? 16 : spec == 'o' ? 8 : 10;
    char buf[24];
    unsigned n = 0;
    do {
        buf[n++] = digits[v % radix];
        v /= radix;
    } while (v);
    if (neg && zero && !sysv_emit_wchar(dst, '-'))
        return 0;
    while (width > n + (unsigned)neg) {
        if (!sysv_emit_wchar(dst, zero ? '0' : ' '))
            return 0;
        --width;
    }
    if (neg && !zero && !sysv_emit_wchar(dst, '-'))
        return 0;
    while (n)
        if (!sysv_emit_wchar(dst, buf[--n]))
            return 0;
    return 1;
}

/* C-locale integer, character and string conversions. Reject other formats
 * rather than consume the wrong register class or write through %n. */
static void sysv_vswprintf_at(rl_ctx *c, uint8_t *mem, uint64_t addr, uint64_t cap, uint64_t fmt, uint64_t list)
{
    sysv_wout dst = {mem, addr, cap, 0};
    c->r[0] = UINT32_MAX;
    if (!dst.cap || !sysv_wide_range(c, dst.addr, dst.cap, 1) || !embed_access(c, list, 24, 0, 1))
        return;
    sysv_words ap = {rl_ld64(mem, list + 8), rl_ld64(mem, list + 16), rl_ld32(mem, list)};
    if (ap.gp > 48 || ap.gp % 8)
        goto unsupported;
    for (;;) {
        if (!embed_access(c, fmt, 4, 0, 1))
            return;
        uint32_t ch = rl_ld32(mem, fmt);
        fmt += 4;
        if (!ch) {
            rl_st32(mem, dst.addr + 4 * dst.used, 0);
            c->r[0] = dst.used;
            return;
        }
        if (ch != '%') {
            if (!sysv_emit_wchar(&dst, ch))
                return;
            continue;
        }
        unsigned width = 0, length = 0;
        int zero = 0;
        for (;;) {
            if (!embed_access(c, fmt, 4, 0, 1))
                return;
            ch = rl_ld32(mem, fmt);
            fmt += 4;
            if (ch == 'l' && length < 2) {
                ++length;
            } else if (!length && ch >= '0' && ch <= '9') {
                if (!width && ch == '0')
                    zero = 1;
                if (width > (INT32_MAX - (ch - '0')) / 10)
                    goto unsupported;
                width = width * 10 + ch - '0';
            } else {
                break;
            }
        }
        if (ch == '%' && !width && !zero && !length) {
            if (!sysv_emit_wchar(&dst, '%'))
                return;
            continue;
        }
        uint64_t v;
        if (ch == 'd' || ch == 'i' || ch == 'x' || ch == 'X' || ch == 'o' || ch == 'u') {
            if (!sysv_word(c, mem, &ap, &v) || !sysv_emit_number(&dst, v, ch, width, zero, length != 0))
                return;
            continue;
        }
        if ((ch != 's' && ch != 'c') || width || zero || length > 1)
            goto unsupported;
        if (!sysv_word(c, mem, &ap, &v))
            return;
        if (ch == 'c') {
            if (!length && (uint8_t)v > 127)
                goto unsupported;
            if (!sysv_emit_wchar(&dst, length ? (uint32_t)v : (uint8_t)v))
                return;
            continue;
        }
        unsigned step = length ? 4 : 1;
        for (;; v += step) {
            if (!embed_access(c, v, step, 0, 1))
                return;
            uint32_t unit = length ? rl_ld32(mem, v) : mem[v];
            if (!unit)
                break;
            if (!length && unit > 127)
                goto unsupported;
            if (!sysv_emit_wchar(&dst, unit))
                return;
        }
    }
unsupported:
    embed_fault(c, IMPORT);
}

static void sysv_vswprintf(rl_ctx *c, uint8_t *mem)
{
    sysv_vswprintf_at(c, mem, c->r[7], c->r[6], c->r[2], c->r[1]);
}

/* __vswprintf_chk(dst, maxlen, flag, slen, fmt, ap): what a fortifying
 * distribution compiler (Ubuntu, Debian) emits for vswprintf. glibc aborts
 * when the buffer holds fewer than maxlen units. */
static void sysv_vswprintf_chk(rl_ctx *c, uint8_t *mem)
{
    if (c->r[1] < c->r[6])
        embed_fault(c, IMPORT);
    else
        sysv_vswprintf_at(c, mem, c->r[7], c->r[6], c->r[8], c->r[9]);
}
