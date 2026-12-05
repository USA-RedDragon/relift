/* The second SPU floating-point probe: what the first left unmeasured.

   One SPU program, run by the PPU loader once per case set (the set in
   r4, the thread's second argument), so an instruction the hardware lacks
   can stop only its own run. Each run streams records by DMA to the
   effective address in r3, as the first probe does: a header quadword
   {tag, count, extra, 0}, then `count` quadwords; tag 0 ends the run.

   Sets:
   0  dfceq   (ISA 1.2 page 226, optional)
   1  dfcmeq  (page 227, optional)
   2  dfcgt   (page 228, optional)
   3  dfcmgt  (page 229, optional)
   4  dftsv   (page 230, optional) over every I7 bit alone and all seven
   5  fi with estimates whose exponent is 0 or 1 (page 219)
   6  cflts, cfltu, csflt, cuflt at every I8 the ISA calls undefined
      (pages 220 to 223): raw words, since the assembler encodes only
      defined scales.

   Before the instruction under test each set writes a marker record
   (tag 255) so the PPU's log shows the set began even if the
   instruction stops the SPU; a set that finishes writes a done record
   (tag 254) last, which the PPU waits for. Inline assembly and .long words only. */

#include <stdint.h>

typedef unsigned int qw __attribute__((vector_size(16)));
typedef unsigned long long u64;
typedef u64 qd __attribute__((vector_size(16)));

enum {
    T_DFCEQ = 1,
    T_DFCMEQ,
    T_DFCGT,
    T_DFCMGT,
    T_DFTSV,
    T_FI_LOW,
    T_CFLTS,
    T_CFLTU,
    T_CSFLT,
    T_CUFLT,
    T_DONE = 254,
    T_MARK = 255,
};

#define BLOCK 16384

static qw buf[BLOCK / 16] __attribute__((aligned(128)));
static uint32_t fill;
static uint64_t ea;

#define WRCH(ch, v) __asm__ volatile("wrch %0,%1" : : "i"(ch), "r"((qw){(uint32_t)(v), 0, 0, 0}))

static void flush(void)
{
    if (fill == 0)
        return;
    uint32_t size = fill * 16;
    WRCH(16, (uint32_t)(uintptr_t)buf); /* MFC_LSA */
    WRCH(17, (uint32_t)(ea >> 32));     /* MFC_EAH */
    WRCH(18, (uint32_t)ea);             /* MFC_EAL */
    WRCH(19, size);                     /* MFC_Size */
    WRCH(20, 5);                        /* MFC_TagID */
    WRCH(21, 0x20);                     /* MFC_Cmd: put */
    WRCH(22, 1u << 5);                  /* MFC_WrTagMask */
    WRCH(23, 2);                        /* MFC_WrTagUpdate: all */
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

static void mark(uint32_t set)
{
    header(T_MARK, 0, set);
    flush(); /* reaches main memory before the instruction runs */
}

static qw fpscr(void)
{
    qw r;
    __asm__ volatile("fscrrd %0" : "=r"(r));
    return r;
}

static void clear_fpscr(void)
{
    qw z = {0, 0, 0, 0};
    __asm__ volatile("fscrwr %0" : : "r"(z));
}

static const u64 D[] = {
    0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull,
    0x8000000000000001ull, 0x000FFFFFFFFFFFFFull, 0x0010000000000000ull,
    0x3FF0000000000000ull, 0xBFF0000000000000ull, 0x3FF0000000000001ull,
    0x7FEFFFFFFFFFFFFFull, 0x7FF0000000000000ull, 0xFFF0000000000000ull,
    0x7FF8000000000000ull, 0xFFF8000000001234ull, 0x7FF0000000000001ull,
    0x7FF4000000005678ull,
};
#define ND (sizeof D / sizeof D[0])

/* One RR double compare over every pair of D: a, b, result, FPSCR. */
#define DCMP(TAG, MNEM)                                                    \
    static void set_##MNEM(void)                                           \
    {                                                                      \
        mark(TAG);                                                         \
        for (unsigned i = 0; i < ND; i++)                                  \
            for (unsigned j = 0; j < ND; j += 2) {                         \
                qd a = {D[i], D[(i + 7) % ND]};                            \
                qd b = {D[j], D[j + 1]};                                   \
                qd r;                                                      \
                clear_fpscr();                                             \
                __asm__ volatile(#MNEM " %0,%1,%2" : "=r"(r) : "r"(a), "r"(b)); \
                header(TAG, 4, 0);                                         \
                q((qw)a);                                                  \
                q((qw)b);                                                  \
                q((qw)r);                                                  \
                q(fpscr());                                                \
            }                                                              \
    }

DCMP(T_DFCEQ, dfceq)
DCMP(T_DFCMEQ, dfcmeq)
DCMP(T_DFCGT, dfcgt)
DCMP(T_DFCMGT, dfcmgt)

/* dftsv takes I7 as an immediate: each mask is its own instruction. */
#define TSV(M)                                                             \
    do {                                                                   \
        qd r;                                                              \
        clear_fpscr();                                                     \
        __asm__ volatile("dftsv %0,%1," #M : "=r"(r) : "r"(a));            \
        header(T_DFTSV, 3, M);                                             \
        q((qw)a);                                                          \
        q((qw)r);                                                          \
        q(fpscr());                                                        \
    } while (0)

static void set_dftsv(void)
{
    mark(T_DFTSV);
    for (unsigned i = 0; i < ND; i += 2) {
        qd a = {D[i], D[i + 1]};
        TSV(64); TSV(32); TSV(16); TSV(8); TSV(4); TSV(2); TSV(1); TSV(127); TSV(0);
    }
}

/* fi with estimates of exponent 0 and 1: every sign, base and step
   pattern class, over operand fractions. */
static void set_fi_low(void)
{
    mark(T_FI_LOW);
    static const uint32_t bs[] = {0x000, 0x001, 0x3FF, 0x200};
    static const uint32_t bases[] = {0x0000, 0x0001, 0x1000, 0x1FFF};
    static const uint32_t ys[] = {0x00000, 0x00001, 0x40000, 0x7FFFF};
    for (uint32_t s = 0; s < 2; s++)
        for (uint32_t e = 0; e < 2; e++)
            for (unsigned b = 0; b < 4; b++) {
                qw est, op, r;
                for (int k = 0; k < 4; k++) {
                    est[k] = s << 31 | e << 23 | bases[b] << 10 | bs[k];
                    op[k] = 0x3F800000 | ys[(b + k) & 3];
                }
                clear_fpscr();
                __asm__ volatile("fi %0,%1,%2" : "=r"(r) : "r"(op), "r"(est));
                header(T_FI_LOW, 4, 0);
                q(op);
                q(est);
                q(r);
                q(fpscr());
            }
}

/* The conversions at undefined scales, as raw words: RT=$80, RA=$81.
   cflts 0111011000, cfltu 0111011001, csflt 0111011010, cuflt
   0111011011, then I8, RA, RT. Defined: cflts/cfltu I8 46..173 (scale
   173 - I8 in 0..127), csflt/cuflt I8 28..155 (155 - I8). Undefined: the
   rest, 0..45 and 174..255 for the float-to-integer forms, 0..27 and
   156..255 for the others. Every one is generated as its own word. */
#define CONVWORD(op, i8) ((op) << 22 | ((i8) & 0xFF) << 14 | 81 << 7 | 80)

#include "conv_cases.h"

static void set_conv(void)
{
    mark(T_CFLTS);
    static const uint32_t in[] = {
        0x00000000, 0x80000000, 0x00000001, 0x00800000, 0x3F800000, 0xBF800000,
        0x4F000000, 0x7F7FFFFF, 0x7FFFFFFF, 0xFFFFFFFF, 0x12345678, 0x87654321,
    };
    for (unsigned k = 0; k < sizeof in / sizeof in[0]; k += 4) {
        qw a = {in[k], in[k + 1], in[k + 2], in[k + 3]};
        CONV_CASES;
    }
}

int main(uint64_t out, uint64_t set)
{
    ea = out;
    clear_fpscr();
    switch ((uint32_t)set) {
    case 0: set_dfceq(); break;
    case 1: set_dfcmeq(); break;
    case 2: set_dfcgt(); break;
    case 3: set_dfcmgt(); break;
    case 4: set_dftsv(); break;
    case 5: set_fi_low(); break;
    case 6: set_conv(); break;
    }
    header(T_DONE, 0, (uint32_t)set);
    header(0, 0, 0);
    flush();
    return 0;
}