/* x86-64 glibc exposes the three ctype table pointers in locale_t. Keep
 * everything a guest can dereference in its own memory. Only C/POSIX. */

static int sysv_text(rl_ctx *c, uint8_t *mem, uint64_t p, const char *s)
{
    for (;;) {
        if (!embed_access(c, p, 1, 0, 1) || mem[p++] != (uint8_t)*s)
            return 0;
        if (!*s++)
            return 1;
    }
}

static uint64_t sysv_make_locale(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    uint64_t p = heap_alloc(im, 256 + 384 * 10);
    if (!p) {
        embed_fault(c, RESOURCE);
        return 0;
    }
    memset(mem + p, 0, 256 + 384 * 10);
    uint64_t classes = p + 256, lower = classes + 384 * 2, upper = lower + 384 * 4;
    rl_st64(mem, p + 104, classes + 128 * 2);
    rl_st64(mem, p + 112, lower + 128 * 4);
    rl_st64(mem, p + 120, upper + 128 * 4);
    memcpy(mem + p + 232, "C\0.\0\xff\0ANSI_X3.4-1968", 21);
    for (unsigned i = 0; i < 13; ++i)
        rl_st64(mem, p + 128 + i * 8, p + 232);
    for (unsigned i = 0; i < 384; ++i) {
        int x = (int)i - 128;
        if (x < -1)
            x += 256;
        int up = x >= 'A' && x <= 'Z', low = x >= 'a' && x <= 'z', digit = x >= '0' && x <= '9';
        int alpha = up || low, graph = x >= 33 && x <= 126, blank = x == 32 || x == 9;
        int space = x == 32 || (x >= 9 && x <= 13), hex = digit || (up && x <= 'F') || (low && x <= 'f');
        int ctrl = (x >= 0 && x < 32) || x == 127, alnum = alpha || digit;
        uint16_t bits = (up << 8) | (low << 9) | (alpha << 10) | (digit << 11) | (hex << 12) | (space << 13) |
                        ((graph || x == 32) << 14) | (graph << 15) | blank | (ctrl << 1) | ((graph && !alnum) << 2) | (alnum << 3);
        rl_st16(mem, classes + 2 * i, bits);
        rl_st32(mem, lower + 4 * i, up ? x + 32 : x);
        rl_st32(mem, upper + 4 * i, low ? x - 32 : x);
    }
    return p;
}

static void sysv_newlocale(rl_ctx *c, uint8_t *mem)
{
    uint64_t name = c->r[6];
    if (!sysv_text(c, mem, name, "C") && !sysv_text(c, mem, name, "POSIX")) {
        embed_fault(c, IMPORT);
        return;
    }
    c->r[0] = c->r[2] ? c->r[2] : sysv_make_locale(c, mem);
}

static void sysv_duplocale(rl_ctx *c, uint8_t *mem)
{
    if (c->r[7] == UINT64_MAX || embed_access(c, c->r[7], 232, 0, 8))
        c->r[0] = sysv_make_locale(c, mem);
}

static void sysv_freelocale(rl_ctx *c, uint8_t *mem) { heap_free(c, c->r[7]); }

static void sysv_uselocale(rl_ctx *c, uint8_t *mem)
{
    uint64_t p = c->thread->tp + TLS_STRIDE - 16;
    uint64_t old = rl_ld64(mem, p);
    c->r[0] = old ? old : UINT64_MAX;
    if (c->r[7] && (c->r[7] == UINT64_MAX || embed_access(c, c->r[7], 232, 0, 8)))
        rl_st64(mem, p, c->r[7]);
}

static void sysv_nl_langinfo_l(rl_ctx *c, uint8_t *mem)
{
    uint32_t id = c->r[7];
    uint64_t p = c->r[6];
    if (!embed_access(c, p, 256, 0, 8))
        return;
    if (id == 0xe)
        c->r[0] = p + 238;
    else if (id == 0x10000)
        c->r[0] = p + 234;
    else if (id == 0x10001 || id == 0x10002 || (id >= 0x40000 && id <= 0x40006))
        c->r[0] = p + 233;
    else if (id >= 0x40007 && id <= 0x4000e)
        c->r[0] = p + 236;
    else
        embed_fault(c, IMPORT);
}

static const char *const sysv_classes[] = {"alnum", "alpha", "blank", "cntrl", "digit", "graph", "lower", "print", "punct", "space", "upper", "xdigit"};
static void sysv_wctype_l(rl_ctx *c, uint8_t *mem)
{
    c->r[0] = 0;
    for (unsigned i = 0; i < COUNT(sysv_classes); ++i)
        if (sysv_text(c, mem, c->r[7], sysv_classes[i])) {
            c->r[0] = 1 + i;
            return;
        }
}

static void sysv_iswctype_l(rl_ctx *c, uint8_t *mem)
{
    uint64_t id = c->r[6];
    if (!id || id > COUNT(sysv_classes)) {
        embed_fault(c, IMPORT);
        return;
    }
    static const unsigned bits[] = {3, 10, 0, 1, 11, 15, 9, 14, 2, 13, 8, 12};
    uint32_t x = c->r[7];
    uint64_t p = c->r[2] + 256 + (128 + (uint64_t)x) * 2;
    c->r[0] = x < 128 && embed_access(c, p, 2, 0, 2) && (rl_ld16(mem, p) & (1u << bits[id - 1]));
}

static void sysv_wctob(rl_ctx *c, uint8_t *mem)
{
    uint32_t x = c->r[7];
    c->r[0] = x < 128 ? x : UINT32_MAX;
}

static void sysv_mb_cur_max(rl_ctx *c, uint8_t *mem) { c->r[0] = 1; }

static void sysv_transcode(rl_ctx *c, uint8_t *mem, int narrow, int restart)
{
    uint64_t dst = c->r[7], ref = c->r[6], n = dst ? c->r[restart == 2 ? 1 : 2] : UINT64_MAX;
    if (restart == 2 && c->r[2] < n)
        n = c->r[2];
    if (restart && !embed_access(c, ref, 8, dst != 0, 1))
        return;
    uint64_t src = restart ? rl_ld64(mem, ref) : ref;
    unsigned in = narrow ? 4 : 1, out = narrow ? 1 : 4;
    uint64_t i = 0;
    for (; i < n; ++i, src += in) {
        if (!embed_access(c, src, in, 0, 1))
            return;
        uint32_t x = narrow ? rl_ld32(mem, src) : mem[src];
        if (x > 127) {
            rl_st32(mem, c->thread->tp + TLS_STRIDE - 4, 84); /* Linux EILSEQ */
            i = UINT64_MAX;
            break;
        }
        if (dst) {
            if (!embed_access(c, dst + i * out, out, 1, 1))
                return;
            if (narrow)
                mem[dst + i] = (uint8_t)x;
            else
                rl_st32(mem, dst + 4 * i, x);
        }
        if (!x) {
            src = 0;
            break;
        }
    }
    if (restart && dst)
        rl_st64(mem, ref, src);
    c->r[0] = i;
}

static void sysv_wcsnrtombs(rl_ctx *c, uint8_t *mem) { sysv_transcode(c, mem, 1, 2); }
static void sysv_mbsnrtowcs(rl_ctx *c, uint8_t *mem) { sysv_transcode(c, mem, 0, 2); }
static void sysv_wcsrtombs(rl_ctx *c, uint8_t *mem) { sysv_transcode(c, mem, 1, 1); }
static void sysv_mbsrtowcs(rl_ctx *c, uint8_t *mem) { sysv_transcode(c, mem, 0, 1); }
static void sysv_mbstowcs(rl_ctx *c, uint8_t *mem) { sysv_transcode(c, mem, 0, 0); }

static void sysv_towlower_l(rl_ctx *c, uint8_t *mem)
{
    uint32_t x = c->r[7];
    c->r[0] = x >= 'A' && x <= 'Z' ? x + 32 : x;
}

static void sysv_towupper_l(rl_ctx *c, uint8_t *mem)
{
    uint32_t x = c->r[7];
    c->r[0] = x >= 'a' && x <= 'z' ? x - 32 : x;
}
