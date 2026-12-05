/* The SPU floating-point probe: what the SPU ISA leaves to the
   implementation, measured on a PS3's Cell. Run it on a console that runs
   homebrew; its output is the known answers the model needs.

   Output: binary records of 16-byte quadwords, streamed by DMA to main
   memory at the effective address the PPU passes in r3 (the SPU thread's
   first argument), in 16 KiB blocks. Each record starts with a header
   quadword {tag, count of quadwords that follow, 0, 0}; the tags are
   below. About 2.7 MB in all, as hex text; the PPU side
   (`probe_ppu.c`) prints each record as one line of hex words.

   Cases:
   - frest and frsqest over every base index: the 13 fraction bits the
     estimate tables key on (ISA page 215), at exponents 127 and 128, each
     with two low-bit patterns, so the table and its step show; the
     FPSCR after each (DBZ);
   - frest and frsqest at a zero exponent with and without a fraction,
     both signs, and at exponents 1, 126, 253, 254 and 255;
   - fi on a sample of (operand, estimate) pairs, to fix its rounding;
   - the double-precision cases the ISA lets an implementation choose
     (page 198): denormal operands (forced to zero or not, the DENORM
     flag), NaN operands (propagated or the default QNaN, the NaN flag),
     for dfa, dfm, dfma, frds and fesd, in all four rounding modes;
   - cflts and cfltu at every scale from 0 to 45 (the assembler's
     operand; I8 = 173 - scale, all defined), over the classes of input.

   Inline assembly only: the toolchain has no spu_intrinsics.h, and the
   instructions must be exactly these. Exits the SPU thread (stop 0x102) when done. */

#include <stdint.h>

typedef unsigned int qw __attribute__((vector_size(16)));

enum {
    T_FREST = 1,
    T_FRSQEST,
    T_FI_FREST,
    T_FI_FRSQEST,
    T_DFA,
    T_DFM,
    T_DFMA,
    T_FRDS,
    T_FESD,
    T_CFL, /* followed by I8 in the header's third word */
};

#define BLOCK 16384

static qw buf[BLOCK / 16] __attribute__((aligned(128)));
static uint32_t fill;
static uint64_t ea;
static uint32_t tag;

/* MFC channels (Cell handbook, SPU channel map). */
#define MFC_LSA 16
#define MFC_EAH 17
#define MFC_EAL 18
#define MFC_SIZE 19
#define MFC_TAGID 20
#define MFC_CMD 21
#define MFC_WR_TAG_MASK 22
#define MFC_WR_TAG_UPDATE 23
#define MFC_RD_TAG_STAT 24
#define MFC_PUT 0x20

#define WRCH(ch, v) __asm__ volatile("wrch %0,%1" : : "i"(ch), "r"((qw){(uint32_t)(v), 0, 0, 0}))

static void flush(void)
{
    if (fill == 0)
        return;
    uint32_t size = fill * 16;
    WRCH(MFC_LSA, (uint32_t)(uintptr_t)buf);
    WRCH(MFC_EAH, (uint32_t)(ea >> 32));
    WRCH(MFC_EAL, (uint32_t)ea);
    WRCH(MFC_SIZE, size);
    WRCH(MFC_TAGID, tag);
    WRCH(MFC_CMD, MFC_PUT);
    WRCH(MFC_WR_TAG_MASK, 1u << tag);
    WRCH(MFC_WR_TAG_UPDATE, 2); /* all */
    qw st;
    __asm__ volatile("rdch %0,$ch24" : "=r"(st));
    (void)st;
    ea += size;
    fill = 0;
}

static void q(qw v)
{
    buf[fill++] = v;
    if (fill == BLOCK / 16)
        flush();
}

static void header(uint32_t t, uint32_t n, uint32_t extra)
{
    q((qw){t, n, extra, 0});
}

static qw splat(uint32_t x)
{
    return (qw){x, x, x, x};
}

static qw fpscr(void)
{
    qw r;
    __asm__ volatile("fscrrd %0" : "=r"(r));
    return r;
}

static void clear_fpscr(void)
{
    qw z = splat(0);
    __asm__ volatile("fscrwr %0" : : "r"(z));
}

static void set_fpscr(qw v)
{
    __asm__ volatile("fscrwr %0" : : "r"(v));
}

static qw frest(qw a)
{
    qw r;
    __asm__ volatile("frest %0,%1" : "=r"(r) : "r"(a));
    return r;
}

static qw frsqest(qw a)
{
    qw r;
    __asm__ volatile("frsqest %0,%1" : "=r"(r) : "r"(a));
    return r;
}

static qw fi(qw a, qw b)
{
    qw r;
    __asm__ volatile("fi %0,%1,%2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}

/* One estimate record: input, result, FPSCR. */
static void estimate(uint32_t t, qw in, qw r)
{
    header(t, 3, 0);
    q(in);
    q(r);
    q(fpscr());
}

static void estimates(void)
{
    /* Four inputs per call, one per slot: fraction index i (the top 13
       fraction bits), the low 10 bits a fixed pattern. */
    static const uint32_t exps[] = {127, 128};
    static const uint32_t lows[] = {0x000, 0x3FF};
    for (unsigned e = 0; e < 2; e++)
        for (unsigned l = 0; l < 2; l++)
            for (uint32_t i = 0; i < 8192; i += 4) {
                qw in;
                for (int k = 0; k < 4; k++)
                    in[k] = exps[e] << 23 | (i + k) << 10 | lows[l];
                clear_fpscr();
                estimate(T_FREST, in, frest(in));
                clear_fpscr();
                estimate(T_FRSQEST, in, frsqest(in));
            }
    static const uint32_t edge[] = {
        0x00000000, 0x80000000, 0x00000001, 0x807FFFFF, 0x00400000, 0x00800000,
        0x80800000, 0x3F000000, 0x7E800000, 0x7F000000, 0x7F7FFFFF, 0x7F800000,
        0x7FFFFFFF, 0xFFFFFFFF, 0x7FC00000, 0x00FFFFFF,
    };
    for (unsigned k = 0; k < sizeof edge / sizeof edge[0]; k += 4) {
        qw in = {edge[k], edge[k + 1], edge[k + 2], edge[k + 3]};
        clear_fpscr();
        estimate(T_FREST, in, frest(in));
        clear_fpscr();
        estimate(T_FRSQEST, in, frsqest(in));
    }
}

static void interpolations(void)
{
    /* fi with the estimate of the same operand (the documented use), at
       spread fraction indices and low bits. */
    uint32_t x = 0x3F800000;
    for (int n = 0; n < 2048; n++) {
        x = x * 1664525u + 1013904223u;
        qw in;
        for (int k = 0; k < 4; k++)
            in[k] = (127u + (uint32_t)k) << 23 | ((x >> (k * 3)) & 0x7FFFFF);
        qw e = frest(in);
        qw r = fi(in, e);
        header(T_FI_FREST, 3, 0);
        q(in);
        q(e);
        q(r);
        e = frsqest(in);
        r = fi(in, e);
        header(T_FI_FRSQEST, 3, 0);
        q(in);
        q(e);
        q(r);
    }
}

typedef unsigned long long u64;
typedef u64 qd __attribute__((vector_size(16)));

/* One double record: a, b, c, result (as two doublewords each), FPSCR;
   the rounding mode in the header. */
static void dline(uint32_t t, uint32_t rn, qd a, qd b, qd c, qd r)
{
    qw f = fpscr();
    header(t, 5, rn);
    q((qw)a);
    q((qw)b);
    q((qw)c);
    q((qw)r);
    q(f);
}

static void doubles(void)
{
    static const u64 d[] = {
        0x0000000000000001ull, 0x8000000000000001ull, 0x000FFFFFFFFFFFFFull,
        0x0010000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull,
        0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull,
        0x7FF0000000000001ull, 0xFFF8000000001234ull, 0x7FF4000000005678ull,
        0x0000000000000000ull, 0x8000000000000000ull, 0x3CA0000000000000ull,
        0x36A0000000000000ull,
    };
    const unsigned n = sizeof d / sizeof d[0];
    for (uint32_t rn = 0; rn < 4; rn++) {
        /* RN0 in bits 20:21 and RN1 in bits 22:23 of the FPSCR (page 200),
           IBM bit numbers of the 128-bit register: the first word. */
        qw mode = {rn << 10 | rn << 8, 0, 0, 0};
        for (unsigned i = 0; i < n; i++)
            for (unsigned j = 0; j < n; j += 2) {
                qd a = {d[i], d[(i + 5) % n]};
                qd b = {d[j], d[j + 1]};
                qd c = {d[(j + 3) % n], d[(i + j) % n]};
                qd r;
                set_fpscr(mode);
                __asm__ volatile("dfa %0,%1,%2" : "=r"(r) : "r"(a), "r"(b));
                dline(T_DFA, rn, a, b, c, r);
                set_fpscr(mode);
                __asm__ volatile("dfm %0,%1,%2" : "=r"(r) : "r"(a), "r"(b));
                dline(T_DFM, rn, a, b, c, r);
                set_fpscr(mode);
                r = c;
                __asm__ volatile("dfma %0,%1,%2" : "+r"(r) : "r"(a), "r"(b));
                dline(T_DFMA, rn, a, b, c, r);
            }
        for (unsigned i = 0; i < n; i += 2) {
            qd a = {d[i], d[i + 1]};
            qd z = {0, 0};
            qd r;
            set_fpscr(mode);
            __asm__ volatile("frds %0,%1" : "=r"(r) : "r"(a));
            dline(T_FRDS, rn, a, z, z, r);
        }
    }
    static const uint32_t s[] = {
        0x00000001, 0x807FFFFF, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7F800001,
        0xFFC01234, 0x7FA00000, 0x00800000, 0x3F800000, 0x00000000, 0x80000000,
    };
    for (unsigned i = 0; i < sizeof s / sizeof s[0]; i += 2) {
        qw in = {s[i], 0, s[i + 1], 0};
        qd r;
        clear_fpscr();
        __asm__ volatile("fesd %0,%1" : "=r"(r) : "r"(in));
        header(T_FESD, 3, 0);
        q(in);
        q((qw)r);
        q(fpscr());
    }
}

/* cflts and cfltu at scales 0 to 45: the assembler takes the scale and
   encodes I8 = 173 - scale, so each scale is its own instruction. */
#define CFL(I)                                                               \
    do {                                                                     \
        qw rs, ru;                                                           \
        __asm__ volatile("cflts %0,%1," #I : "=r"(rs) : "r"(in));           \
        __asm__ volatile("cfltu %0,%1," #I : "=r"(ru) : "r"(in));           \
        header(T_CFL, 3, I);                                                 \
        q(in);                                                               \
        q(rs);                                                               \
        q(ru);                                                               \
    } while (0)

static void conversions(void)
{
    static const uint32_t c[] = {
        0x00000000, 0x80000000, 0x00000001, 0x807FFFFF, 0x00800000, 0x80800000,
        0x3F800000, 0xBF800000, 0x4F000000, 0xCF000000, 0x5F000000, 0x7F000000,
        0x7F800000, 0xFF800000, 0x7FFFFFFF, 0xFFFFFFFF,
    };
    for (unsigned k = 0; k < sizeof c / sizeof c[0]; k += 4) {
        qw in = {c[k], c[k + 1], c[k + 2], c[k + 3]};
        CFL(0); CFL(1); CFL(2); CFL(3); CFL(4); CFL(5); CFL(6); CFL(7);
        CFL(8); CFL(9); CFL(10); CFL(11); CFL(12); CFL(13); CFL(14); CFL(15);
        CFL(16); CFL(17); CFL(18); CFL(19); CFL(20); CFL(21); CFL(22); CFL(23);
        CFL(24); CFL(25); CFL(26); CFL(27); CFL(28); CFL(29); CFL(30); CFL(31);
        CFL(32); CFL(33); CFL(34); CFL(35); CFL(36); CFL(37); CFL(38); CFL(39);
        CFL(40); CFL(41); CFL(42); CFL(43); CFL(44); CFL(45);
    }
}

int main(uint64_t out)
{
    ea = out;
    tag = 5;
    estimates();
    interpolations();
    doubles();
    conversions();
    header(0, 0, 0); /* the end */
    flush();
    return 0;
}