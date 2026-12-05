/**
 * The SPU oracle test program: CASE 0 keys voices 0, 1 and 3, CASE n keys
 * voice n - 1 alone. Voice 1's sweep is written just before the key on, so
 * its ramp starts at the same SPU step in both runs whatever the CPU's
 * timing. Voice 2 is the noise voice (CASE 3), keyed only alone: its
 * samples depend on the noise generator's phase when the program starts.
 */
#ifndef CASE
#define CASE 0
#endif
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define OUT ((volatile u32 *)0x1F801000)
#define SPU ((volatile u16 *)0x1F801C00)
#define R(off) SPU[(off) / 2]
#define V(v, r) SPU[((v) * 0x10 + (r)) / 2]

static void set_attr(u16 v)
{
    R(0x1AA) = v;
    while ((R(0x1AE) & 0x3F) != (v & 0x3F)) {
    }
}

/** Writes n bytes (a multiple of 64) at sound RAM address a through the FIFO in manual-write mode. */
static void upload(u32 a, const u8 *b, u32 n)
{
    for (u32 off = 0; off < n; off += 64) {
        set_attr(0xC000);
        R(0x1A6) = (u16)((a + off) / 8);
        for (u32 i = 0; i < 64; i += 2)
            R(0x1A8) = (u16)(b[off + i] | b[off + i + 1] << 8);
        set_attr(0xC010);
        while (R(0x1AE) & 0x400) {
        }
    }
    set_attr(0xC000);
}

static u8 ram[256];

static void block(u32 k, u8 hdr, u8 flags, u8 lo, u8 hi, u32 half)
{
    u8 *b = ram + 16 * k;
    b[0] = hdr;
    b[1] = flags;
    for (u32 j = 0; j < 14; j++)
        b[2 + j] = (u8)(j < half ? (lo | lo << 4) : (hi | hi << 4));
}

int main(void)
{
    set_attr(0x0000);
    R(0x1AC) = 4;
    R(0x180) = 0;
    R(0x182) = 0;
    R(0x184) = 0;
    R(0x186) = 0;
    R(0x18C) = 0xFFFF;
    R(0x18E) = 0x00FF;
    R(0x190) = 0;
    R(0x192) = 0;
    R(0x194) = 0;
    R(0x196) = 0;
    R(0x198) = 0;
    R(0x19A) = 0;
    R(0x1B0) = 0;
    R(0x1B2) = 0;
    for (u32 v = 0; v < 24; v++) {
        V(v, 0x0) = 0;
        V(v, 0x2) = 0;
        V(v, 0x4) = 0;
        V(v, 0x6) = 0x1000 / 8;
        V(v, 0x8) = 0;
        V(v, 0xA) = 0;
        V(v, 0xE) = 0x1000 / 8;
    }
    set_attr(0xC000);
    block(0, 0x07, 0x07, 0, 0, 14);
    block(1, 0x00, 0x04, 7, 9, 7);
    block(2, 0x00, 0x03, 9, 7, 7);
    block(3, 0x14, 0x00, 3, 0xD, 4);
    block(4, 0x23, 0x00, 0xA, 5, 9);
    block(5, 0x31, 0x01, 6, 0xB, 2);
    block(6, 0x42, 0x04, 1, 0xE, 10);
    block(7, 0x00, 0x03, 0xF, 2, 5);
    upload(0x1000, ram, 128);
    R(0x180) = 0x3FFF;
    R(0x182) = 0x3FFF;
    V(0, 0x0) = 0x2000;
    V(0, 0x2) = 0x1800;
    V(0, 0x4) = 0x1000;
    V(0, 0x6) = 0x1010 / 8;
    V(0, 0x8) = 0x2A08;
    V(0, 0xA) = 0x9FC0 | 0x05;
    V(1, 0x2) = 0x1000;
    V(1, 0x4) = 0x0C35;
    V(1, 0x6) = 0x1030 / 8;
    V(1, 0xE) = 0x1000 / 8;
    V(1, 0x8) = 0x80F3;
    V(1, 0xA) = 0x0000 | 0x7F << 8;
    V(2, 0x0) = 0x0800;
    V(2, 0x2) = 0x0C00;
    V(2, 0x6) = 0x1000 / 8;
    V(2, 0x8) = 0x3410;
    V(2, 0xA) = 0x1FC0;
    V(3, 0x0) = 0x1400;
    V(3, 0x2) = 0x1400;
    V(3, 0x4) = 0x1800;
    V(3, 0x6) = 0x1060 / 8;
    V(3, 0x8) = 0x1D2C;
    V(3, 0xA) = 0x1FC0;
    R(0x190) = 1 << 3;
    R(0x194) = 1 << 2;
    set_attr(0xC000 | 0x0B00);
    V(1, 0x0) = 0x8000 | 0x40 | 0x14;
    R(0x188) = CASE == 0 ? 0x000B : 1u << (CASE - 1);
    for (volatile u32 i = 0; i < 3000000; i++) {
    }
    OUT[0] = 1;
    OUT[1] = 2;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
