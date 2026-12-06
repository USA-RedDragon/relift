/**
 * The MDEC oracle test program. It loads a quant table and psx-spx's
 * standard scale table, then decodes run-length streams it makes itself
 * (pseudo-random coefficients from a fixed seed, so both runs see the same
 * words), one case per decode command:
 *   1 mono 4-bit, qscale 1, CPU feeds and reads
 *   2 mono 8-bit signed, qscale 8, CPU
 *   3 colour 15-bit, qscale 2, CPU
 *   4 colour 24-bit, qscale 4, CPU
 *   5 colour 15-bit signed with bit 15 set, qscale 12, DMA0 in and DMA1 out
 *   6 colour 24-bit, qscale 31, DMA
 *   7 mono 8-bit, qscale 63, DMA
 *   8 mono 8-bit, qscale 0 (psx-spx: no quant table, no zigzag), CPU
 * Each stream is padded with FE00h to whole 20h-word DMA blocks. The CPU
 * path writes a word while the input FIFO is not full and reads one while
 * the output FIFO is not empty, until it has every output word.
 */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define OUT ((volatile u32 *)0x1F801000)
#define MDEC0 (*(volatile u32 *)0x1F801820)
#define MDEC1 (*(volatile u32 *)0x1F801824)
#define DPCR (*(volatile u32 *)0x1F8010F0)
#define MADR(c) (*(volatile u32 *)(0x1F801080 + 16 * (c)))
#define BCR(c) (*(volatile u32 *)(0x1F801084 + 16 * (c)))
#define CHCR(c) (*(volatile u32 *)(0x1F801088 + 16 * (c)))

static const u16 scale[64] = {
    0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x7D8A, 0x6A6D, 0x471C, 0x18F8, 0xE707,
    0xB8E3, 0x9592, 0x8275, 0x7641, 0x30FB, 0xCF04, 0x89BE, 0x89BE, 0xCF04, 0x30FB, 0x7641, 0x6A6D, 0xE707,
    0x8275, 0xB8E3, 0x471C, 0x7D8A, 0x18F8, 0x9592, 0x5A82, 0xA57D, 0xA57D, 0x5A82, 0x5A82, 0xA57D, 0xA57D,
    0x5A82, 0x471C, 0x8275, 0x18F8, 0x6A6D, 0x9592, 0xE707, 0x7D8A, 0xB8E3, 0x30FB, 0x89BE, 0x7641, 0xCF04,
    0xCF04, 0x7641, 0x89BE, 0x30FB, 0x18F8, 0xB8E3, 0x6A6D, 0x8275, 0x7D8A, 0x9592, 0x471C, 0xE707,
};

static u32 seed = 0x1234567u;

static u32 rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

static u16 stream[2048] __attribute__((aligned(4)));
static u32 outbuf[1536];

/** @brief Makes nblocks run-length blocks at qscale into stream; returns the words, padded to whole 20h-word blocks. */
static u32 make(u32 nblocks, u32 q)
{
    u32 n = 0;
    for (u32 b = 0; b < nblocks; b++) {
        if (rnd() & 1)
            stream[n++] = 0xFE00;
        stream[n++] = (u16)(q << 10 | (rnd() & 0x3FF));
        u32 k = 0;
        u32 ac = 4 + rnd() % 20;
        for (u32 i = 0; i < ac; i++) {
            u32 run = rnd() % 4;
            if (k + run + 1 > 63)
                break;
            k += run + 1;
            u32 v = rnd() & 0x3FF;
            if (rnd() & 1)
                v = (v & 0x20F) | ((v & 0x200) ? 0x1F0 : 0);
            stream[n++] = (u16)(run << 10 | v);
        }
        stream[n++] = 0xFE00;
    }
    while (n % 64)
        stream[n++] = 0xFE00;
    return n / 2;
}

static void cmd(u32 c) { MDEC0 = c; }

static void tables(void)
{
    MDEC1 = 0x80000000u;
    MDEC1 = 0x60000000u;
    cmd(0x40000001u);
    for (u32 i = 0; i < 32; i++) {
        u32 w = 0;
        for (u32 k = 0; k < 4; k++) {
            u32 j = (i * 4 + k) & 63;
            u32 q = j == 0 ? 2 : 10 + j / 2 + (i >= 16 ? 3 : 0);
            w |= q << (8 * k);
        }
        cmd(w);
    }
    cmd(0x60000000u);
    for (u32 i = 0; i < 64; i += 2)
        cmd((u32)scale[i] | (u32)scale[i + 1] << 16);
}

/** @brief Decode command for depth (0 4-bit, 1 8-bit, 2 24-bit, 3 15-bit), signed, bit 15, words. */
static u32 dcmd(u32 depth, u32 sgn, u32 b15, u32 words) { return 1u << 29 | depth << 27 | sgn << 26 | b15 << 25 | words; }

static void by_cpu(u32 c, u32 words, u32 outwords)
{
    while (MDEC1 & (1u << 29)) {
    }
    cmd(c);
    const u32 *src = (const u32 *)stream;
    u32 w = 0, r = 0;
    for (u32 guard = 0; r < outwords && guard < 4000000u; guard++) {
        u32 s = MDEC1;
        if (w < words && !(s & (1u << 30)))
            MDEC0 = src[w++];
        else if (!(s & (1u << 31)))
            outbuf[r++] = MDEC0;
    }
}

static void by_dma(u32 c, u32 words, u32 outwords)
{
    while (MDEC1 & (1u << 29)) {
    }
    cmd(c);
    MADR(1) = (u32)outbuf & 0xFFFFFF;
    BCR(1) = 0x20 | (outwords / 0x20) << 16;
    CHCR(1) = 0x01000200;
    MADR(0) = (u32)stream & 0xFFFFFF;
    BCR(0) = 0x20 | (words / 0x20) << 16;
    CHCR(0) = 0x01000201;
    for (u32 guard = 0; (CHCR(1) & 0x01000000) && guard < 4000000u; guard++) {
    }
}

int main(void)
{
    DPCR = DPCR | 0x88;
    tables();
    u32 n;
    n = make(16, 1);
    by_cpu(dcmd(0, 0, 0, n), n, 16 * 8);
    n = make(8, 8);
    by_cpu(dcmd(1, 1, 0, n), n, 8 * 16);
    n = make(12, 2);
    by_cpu(dcmd(3, 0, 0, n), n, 2 * 128);
    n = make(12, 4);
    by_cpu(dcmd(2, 0, 0, n), n, 2 * 192);
    n = make(12, 12);
    by_dma(dcmd(3, 1, 1, n), n, 2 * 128);
    n = make(12, 31);
    by_dma(dcmd(2, 0, 0, n), n, 2 * 192);
    n = make(8, 63);
    by_dma(dcmd(1, 0, 0, n), n, 8 * 16);
    n = make(8, 0);
    by_cpu(dcmd(1, 0, 0, n), n, 8 * 16);
    MDEC1 = 0x80000000u;
    OUT[0] = 1;
    OUT[1] = 2;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
