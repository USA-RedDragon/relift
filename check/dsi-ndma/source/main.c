#include <nds.h>
#include <fat.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define VERSION "relift-ndma 3"
#define CSV_NAME "relift-ndma3.csv"
#define RUNS 5u
#define WAIT_LIMIT (1u << 23)
#define SAVE_EVERY 8u
#define TIMED_OUT 4u
#define BIG 4096u
#define CH 0u
#define CH2 1u

#define R32(a) (*(vu32 *)(a))
#define NDMA_GCNT R32(0x04004100)
#define NDMA_SAD(x) R32(0x04004104 + (x) * 0x1C)
#define NDMA_DAD(x) R32(0x04004108 + (x) * 0x1C)
#define NDMA_TCNT(x) R32(0x0400410C + (x) * 0x1C)
#define NDMA_WCNT(x) R32(0x04004110 + (x) * 0x1C)
#define NDMA_BCNT(x) R32(0x04004114 + (x) * 0x1C)
#define NDMA_FDATA(x) R32(0x04004118 + (x) * 0x1C)
#define NDMA_CNT(x) R32(0x0400411C + (x) * 0x1C)
#define SCFG_CLK9 (*(vu16 *)0x04004004)
#define SCFG_EXT9 R32(0x04004008)
#define ON (1u << 31)
#define IMMEDIATE (0x10u << 24)
#define FILL (3u << 13)

static u32 src[BIG] __attribute__((aligned(32)));
static u32 dst[BIG] __attribute__((aligned(32)));
static u32 dst2[BIG] __attribute__((aligned(32)));

static FILE *out;
static unsigned idx;
static unsigned shown;

typedef struct result {
    u32 loop;
    u32 dma;
    u32 busy;
} result;

static void line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void line(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (out)
        fputs(b, out);
}

/** @brief Writes the finished cases to the card; the card driver needs interrupts, so never call this with IME clear. */
static void save(void)
{
    if (out && !(fflush(out) == 0 && fsync(fileno(out)) == 0))
        iprintf("SD WRITE ERROR at case %u\n", idx);
}

static void next_case(void)
{
    if (++idx % SAVE_EVERY == 0)
        save();
    if (idx % 10 == 0)
        iprintf("%u cases done\n", idx);
}

ITCM_CODE static u32 now(void)
{
    u32 hi, lo, hi2;
    do {
        hi = TIMER_DATA(1);
        lo = TIMER_DATA(0);
        hi2 = TIMER_DATA(1);
    } while (hi != hi2);
    return hi << 16 | lo;
}

ITCM_CODE static void spin(u32 k)
{
    __asm__ volatile("1: subs %0, %0, #1\n bne 1b\n" : "+r"(k) : : "cc");
}

ITCM_CODE static void dtcm_loop(u32 k)
{
    volatile u32 cell = 0;
    for (; k; k--)
        (void)cell;
}

ITCM_CODE static void io_loop(u32 k)
{
    for (; k; k--)
        (void)REG_VCOUNT;
}

ITCM_CODE static void set_clock(u32 fast)
{
    u16 v = SCFG_CLK9;
    SCFG_CLK9 = fast ? (u16)(v | 1u) : (u16)(v & ~1u);
    __asm__ volatile("nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n");
}

static void setup(u32 ch, u32 *s, u32 *d, u32 words)
{
    NDMA_SAD(ch) = (u32)s;
    NDMA_DAD(ch) = (u32)d;
    NDMA_TCNT(ch) = words;
    NDMA_WCNT(ch) = words;
    NDMA_FDATA(ch) = 0xA5A5A5A5u;
}

enum { L_NONE, L_SPIN, L_DTCM, L_IO };

ITCM_CODE static void run_loop(u32 kind, u32 k)
{
    if (kind == L_SPIN)
        spin(k);
    else if (kind == L_DTCM)
        dtcm_loop(k);
    else if (kind == L_IO)
        io_loop(k);
}

ITCM_CODE static result once(u32 gcnt, u32 cnt, u32 bcnt, u32 words, u32 loop_kind, u32 k, u32 second)
{
    result r = {0, 0, 0};
    NDMA_GCNT = gcnt;
    if (words) {
        setup(CH, src, dst, words);
        NDMA_BCNT(CH) = bcnt;
    }
    if (second) {
        setup(CH2, src, dst2, words);
        NDMA_BCNT(CH2) = bcnt;
    }
    u32 ime = REG_IME;
    REG_IME = 0;
    u32 t0 = now();
    if (second)
        NDMA_CNT(CH2) = cnt | IMMEDIATE | ON;
    if (words)
        NDMA_CNT(CH) = cnt | IMMEDIATE | ON;
    run_loop(loop_kind, k);
    u32 t1 = now();
    r.busy = (words && (NDMA_CNT(CH) & ON)) ? 1u : 0u;
    if (second && (NDMA_CNT(CH2) & ON))
        r.busy |= 2u;
    u32 left = WAIT_LIMIT;
    while (((NDMA_CNT(CH) & ON) || (NDMA_CNT(CH2) & ON)) && --left)
        ;
    u32 t2 = now();
    REG_IME = ime;
    if (!left) {
        NDMA_CNT(CH) = 0;
        NDMA_CNT(CH2) = 0;
        r.busy |= TIMED_OUT;
    }
    r.loop = t1 - t0;
    r.dma = t2 - t0;
    return r;
}

static void emit(const char *name, u32 clk, u32 gcnt, u32 cnt, u32 bcnt, u32 words, u32 loop_kind, u32 k,
                 u32 second)
{
    result best = {~0u, ~0u, 0};
    for (unsigned i = 0; i < RUNS; i++) {
        DC_FlushAll();
        result r = once(gcnt, cnt, bcnt, words, loop_kind, k, second);
        if (r.dma < best.dma)
            best.dma = r.dma;
        if (r.loop < best.loop)
            best.loop = r.loop;
        best.busy |= r.busy;
    }
    static const char *const kinds[] = {"none", "spin", "dtcm", "io"};
    line("9,%u,%s,%lu,%08lx,%08lx,%08lx,%lu,%s,%lu,%u,%lu,%lu,%lu\n", idx, name, (unsigned long)clk,
         (unsigned long)gcnt, (unsigned long)cnt, (unsigned long)bcnt, (unsigned long)words, kinds[loop_kind],
         (unsigned long)k, second ? 2u : 1u, (unsigned long)best.loop, (unsigned long)best.dma,
         (unsigned long)best.busy);
    if (shown < 18) {
        iprintf("%3u %-10.10s %lu %6lu %6lu\n", idx, name, (unsigned long)clk, (unsigned long)best.loop,
                (unsigned long)best.dma);
        shown++;
    }
    next_case();
}

static u32 blk(u32 words) { return (u32)(__builtin_ctz(words) & 15) << 16; }

static void suite(u32 clk)
{
    set_clock(clk);
    shown = 0;
    iprintf("\nclock %s\n", clk ? "134 MHz" : "67 MHz");
    static const u32 sizes[] = {1, 8, 64, 1024, 4096};
    static const u32 blocks[] = {1, 8, 32, 4096};
    for (unsigned b = 0; b < 4; b++)
        for (unsigned s = 0; s < 5; s++) {
            u32 bk = blocks[b] > sizes[s] ? sizes[s] : blocks[b];
            emit("copy", clk, 0, blk(bk), 0, sizes[s], L_NONE, 0, 0);
        }
    emit("fill", clk, 0, FILL | blk(1024), 0, 1024, L_NONE, 0, 0);
    emit("fill", clk, 0, FILL | blk(1), 0, 1024, L_NONE, 0, 0);
    static const u32 intervals[] = {1, 2, 16, 256};
    for (unsigned p = 0; p < 4; p++)
        for (unsigned i = 0; i < 4; i++)
            emit("interval", clk, 0, blk(8), intervals[i] | p << 16, 256, L_NONE, 0, 0);
    static const u32 spins[] = {500, 2000, 8000};
    for (unsigned i = 0; i < 3; i++) {
        emit("loop", clk, 0, 0, 0, 0, L_SPIN, spins[i], 0);
        emit("loop", clk, 0, 0, 0, 0, L_DTCM, spins[i], 0);
        emit("loop", clk, 0, 0, 0, 0, L_IO, spins[i], 0);
        for (unsigned b = 0; b < 4; b++) {
            emit("stall", clk, 0, blk(blocks[b]), 0, BIG, L_SPIN, spins[i], 0);
            emit("stall", clk, 0, blk(blocks[b]), 0, BIG, L_DTCM, spins[i], 0);
            emit("stall", clk, 0, blk(blocks[b]), 0, BIG, L_IO, spins[i], 0);
        }
    }
    static const u32 cycles[] = {0, 1, 2, 4, 8, 12, 15};
    for (unsigned c = 0; c < 7; c++) {
        u32 g = cycles[c] << 16 | ON;
        emit("rr", clk, g, blk(1), 0, BIG, L_IO, 2000, 0);
        emit("rr", clk, g, blk(8), 0, BIG, L_IO, 2000, 0);
        emit("rr", clk, g, blk(1), 0, BIG, L_SPIN, 2000, 0);
        emit("rr2", clk, g, blk(1), 0, 1024, L_NONE, 0, 1);
        emit("rr2", clk, g, blk(8), 0, 1024, L_NONE, 0, 1);
    }
    emit("fixed2", clk, 0, blk(1), 0, 1024, L_NONE, 0, 1);
    emit("fixed2", clk, 0, blk(8), 0, 1024, L_NONE, 0, 1);
    emit("fixedio", clk, 0, blk(1), 0, BIG, L_IO, 2000, 0);
    NDMA_GCNT = 0;
}

static u32 dtcm_cell[64] DTCM_DATA;
static u32 itcm_cell[64] __attribute__((section(".itcm.cell"), aligned(4)));

ITCM_CODE static void k_alu(u32 k)
{
    u32 a = 1;
    __asm__ volatile("1: add %1, %1, %1\n add %1, %1, #1\n eor %1, %1, %0\n subs %0, %0, #1\n bne 1b\n"
                     : "+r"(k), "+r"(a)
                     :
                     : "cc");
}

ITCM_CODE static void k_mul(u32 k)
{
    u32 a = 3, b = 5;
    __asm__ volatile("1: mul %1, %2, %1\n mul %1, %2, %1\n subs %0, %0, #1\n bne 1b\n"
                     : "+r"(k), "+r"(a)
                     : "r"(b)
                     : "cc");
}

ITCM_CODE static void k_load(u32 k, const volatile u32 *p)
{
    u32 v;
    __asm__ volatile("1: ldr %1, [%2]\n ldr %1, [%2, #4]\n subs %0, %0, #1\n bne 1b\n"
                     : "+r"(k), "=&r"(v)
                     : "r"(p)
                     : "cc", "memory");
}

ITCM_CODE static void k_store(u32 k, volatile u32 *p)
{
    __asm__ volatile("1: str %0, [%1]\n str %0, [%1, #4]\n subs %0, %0, #1\n bne 1b\n"
                     : "+r"(k)
                     : "r"(p)
                     : "cc", "memory");
}

/** @brief The uncached main RAM mirror of the DSi that holds the same bytes as p. */
static volatile u32 *mirror(const u32 *p) { return (volatile u32 *)(((u32)p & 0x00FFFFFFu) | 0x0C000000u); }

/** @brief Opens the 16 MiB mirror at 0x0C000000 in protection region 3, uncached and unbuffered; the SDK start code leaves it closed. */
static void open_mirror(void)
{
    u32 access;
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 2" : "=r"(access));
    access = (access & ~0xF000u) | 0x3000u;
    __asm__ volatile("mcr p15, 0, %0, c5, c0, 2\n mcr p15, 0, %1, c6, c3, 0" : : "r"(access), "r"(0x0C00002Fu));
}

enum { K_ALU, K_MUL, K_DTCM, K_ITCM, K_MAINC, K_MAINU, K_IO, K_STMAIN, K_KINDS };

ITCM_CODE static u32 clk_once(u32 kind, u32 k)
{
    volatile u32 *uncached = mirror(dst2);
    u32 ime = REG_IME;
    REG_IME = 0;
    u32 t0 = now();
    switch (kind) {
    case K_ALU:
        k_alu(k);
        break;
    case K_MUL:
        k_mul(k);
        break;
    case K_DTCM:
        k_load(k, dtcm_cell);
        break;
    case K_ITCM:
        k_load(k, itcm_cell);
        break;
    case K_MAINC:
        k_load(k, src);
        break;
    case K_MAINU:
        k_load(k, uncached);
        break;
    case K_IO:
        k_load(k, (const volatile u32 *)0x04000208);
        break;
    default:
        k_store(k, dst);
        break;
    }
    u32 t = now() - t0;
    REG_IME = ime;
    return t;
}

ITCM_CODE static u32 switch_once(u32 to, u32 probe)
{
    u16 v = SCFG_CLK9;
    u16 w = to ? (u16)(v | 1u) : (u16)(v & ~1u);
    u32 ime = REG_IME;
    REG_IME = 0;
    u32 t0 = now();
    SCFG_CLK9 = w;
    if (probe)
        k_alu(probe);
    u32 t = now() - t0;
    REG_IME = ime;
    return t;
}

static void clock_suite(u32 clk0)
{
    static const char *const names[K_KINDS] = {"alu", "mul", "dtcm", "itcm", "mainc", "mainu", "io", "stmain"};
    static const u32 counts[] = {256, 4096};
    iprintf("\nclock cases\n");
    for (u32 clk = 0; clk < 2; clk++) {
        set_clock(clk);
        for (u32 kind = 0; kind < K_KINDS; kind++)
            for (unsigned c = 0; c < 2; c++) {
                u32 best = ~0u;
                for (unsigned i = 0; i < RUNS; i++) {
                    DC_FlushAll();
                    u32 t = clk_once(kind, counts[c]);
                    if (t < best)
                        best = t;
                }
                line("9,%u,clk-%s,%lu,0,0,0,0,%s,%lu,0,%lu,0,0\n", idx, names[kind], (unsigned long)clk,
                     names[kind], (unsigned long)counts[c], (unsigned long)best);
                if (c == 1)
                    iprintf("%3u %-6s %lu %6lu\n", idx, names[kind], (unsigned long)clk, (unsigned long)best);
                next_case();
            }
    }
    static const u32 probes[] = {0, 1, 4, 16, 64};
    for (u32 to = 0; to < 2; to++)
        for (unsigned p = 0; p < 5; p++) {
            u32 best = ~0u;
            for (unsigned i = 0; i < RUNS; i++) {
                set_clock(!to);
                u32 t = switch_once(to, probes[p]);
                if (t < best)
                    best = t;
            }
            line("9,%u,switch,%lu,0,0,0,0,alu,%lu,0,%lu,0,0\n", idx, (unsigned long)to, (unsigned long)probes[p],
                 (unsigned long)best);
            next_case();
        }
    set_clock(clk0 & 1u);
}

static void wait_start(void)
{
    for (;;) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_START)
            return;
    }
}

int main(void)
{
    consoleDemoInit();
    defaultExceptionHandler();
    iprintf("%s\n", VERSION);
    u32 dsi = isDSiMode() ? 1u : 0u;
    u32 ext9 = dsi ? SCFG_EXT9 : 0;
    u32 clk0 = dsi ? SCFG_CLK9 : 0;
    iprintf("dsi_mode=%lu ext9=%08lx clk=%04lx\n", (unsigned long)dsi, (unsigned long)ext9, (unsigned long)clk0);
    const char *path = NULL;
    if (fatInitDefault()) {
        static const char *const paths[] = {"sd:/" CSV_NAME, "fat:/" CSV_NAME, "/" CSV_NAME};
        for (unsigned i = 0; i < 3 && !out; i++)
            if ((out = fopen(paths[i], "w")))
                path = paths[i];
    }
    iprintf("file: %s\n", path ? path : "NONE (no SD access)");
    line("# %s: ARM9 NDMA timing on a DSi in DSi mode. Times are ticks of timers 0 and 1 cascaded at 33.513982 "
         "MHz, the minimum of %u runs.\n",
         VERSION, RUNS);
    line("# dsi_mode=%lu scfg_ext9=%08lx scfg_clk9=%04lx\n", (unsigned long)dsi, (unsigned long)ext9,
         (unsigned long)clk0);
    line("# loop_ticks: from before the NDMA start to the end of the CPU loop (ITCM code); dma_ticks: to the end "
         "of the last NDMA channel; busy: channels still running when the loop ended (1 ch0, 2 ch1), 4 timed out\n");
    u32 dc, ic, wb;
    __asm__ volatile("mrc p15, 0, %0, c2, c0, 0\n mrc p15, 0, %1, c2, c0, 1\n mrc p15, 0, %2, c3, c0, 0\n"
                     : "=r"(dc), "=r"(ic), "=r"(wb));
    line("# cp15 dcache_regions=%02lx icache_regions=%02lx wbuf_regions=%02lx; mainu reads %08lx\n", (unsigned long)dc,
         (unsigned long)ic, (unsigned long)wb, (unsigned long)(u32)mirror(dst2));
    for (unsigned r = 0; r < 8; r++) {
        u32 v = 0;
        switch (r) {
        case 0: __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(v)); break;
        case 1: __asm__ volatile("mrc p15, 0, %0, c6, c1, 0" : "=r"(v)); break;
        case 2: __asm__ volatile("mrc p15, 0, %0, c6, c2, 0" : "=r"(v)); break;
        case 3: __asm__ volatile("mrc p15, 0, %0, c6, c3, 0" : "=r"(v)); break;
        case 4: __asm__ volatile("mrc p15, 0, %0, c6, c4, 0" : "=r"(v)); break;
        case 5: __asm__ volatile("mrc p15, 0, %0, c6, c5, 0" : "=r"(v)); break;
        case 6: __asm__ volatile("mrc p15, 0, %0, c6, c6, 0" : "=r"(v)); break;
        default: __asm__ volatile("mrc p15, 0, %0, c6, c7, 0" : "=r"(v)); break;
        }
        line("# mpu region %u = %08lx\n", r, (unsigned long)v);
    }
    line("cpu,idx,name,clk,gcnt,cnt,bcnt,words,loop,k,channels,loop_ticks,dma_ticks,busy\n");
    if (!dsi || !(ext9 & (1u << 16)) || !(ext9 & (1u << 31))) {
        line("# not measured: needs DSi mode with SCFG_EXT9 bits 16 and 31 set\n");
        iprintf("\nNOT IN DSi MODE (or NDMA locked).\nNothing measured. Start this file\nin DSi mode.\n");
    } else {
        for (unsigned i = 0; i < BIG; i++)
            src[i] = i * 0x01010101u;
        DC_FlushAll();
        open_mirror();
        u32 same = 0;
        for (unsigned i = 0; i < BIG; i++)
            same += mirror(src)[i] == src[i];
        line("# mirror words equal: %lu of %u\n", (unsigned long)same, BIG);
        iprintf("mirror %lu of %u\n", (unsigned long)same, BIG);
        save();
        TIMER_CR(0) = 0;
        TIMER_CR(1) = 0;
        TIMER_DATA(0) = 0;
        TIMER_DATA(1) = 0;
        TIMER_CR(1) = TIMER_ENABLE | TIMER_CASCADE;
        TIMER_CR(0) = TIMER_ENABLE | TIMER_DIV_1;
        clock_suite(clk0);
        save();
        suite(0);
        suite(1);
        set_clock(clk0 & 1u);
        line("# done: %u cases\n", idx);
    }
    bool saved = out && fclose(out) == 0;
    iprintf("\nDONE: %u cases.\n%s %s\nPower off, take the SD card out\nand send the file.\n", idx,
            saved ? "Wrote" : "Could NOT write", path ? path : CSV_NAME);
    wait_start();
    return 0;
}
