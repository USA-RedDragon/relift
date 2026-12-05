/**
 * The SPU key off oracle test program: four voices play one looping sample
 * with different envelopes and are keyed off at chosen points, timed by
 * the SPU itself (STATX bit 11 flips every 256 SPU steps with RAM_CTRL 4),
 * so the key on and key off fall on the same SPU steps in any emulator
 * whatever the CPU's timing. CASE 0 plays all four, CASE n voice n - 1
 * alone.
 *   voice 0: slow linear attack, keyed off mid-attack (edge 4)
 *   voice 1: fast attack, slow decay, keyed off mid-decay (edge 3)
 *   voice 2: fast attack and decay, keyed off in sustain (edge 4)
 *   voice 3: as voice 2, keyed off at edge 2, keyed on again during its
 *            release at edge 3, keyed off again at edge 6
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
#define MASK (CASE == 0 ? 0xFu : 1u << (CASE - 1))

static void set_attr(u16 v)
{
    R(0x1AA) = v;
    while ((R(0x1AE) & 0x3F) != (v & 0x3F)) {
    }
}

static void edge(void)
{
    u16 b = R(0x1AE) & 0x800;
    while ((R(0x1AE) & 0x800) == b) {
    }
}

static void kon(u32 m)
{
    if (m & MASK)
        R(0x188) = (u16)(m & MASK);
}

static void koff(u32 m)
{
    if (m & MASK)
        R(0x18C) = (u16)(m & MASK);
}

static u8 ram[64];

int main(void)
{
    set_attr(0x0000);
    R(0x1AC) = 4;
    R(0x18C) = 0xFFFF;
    R(0x18E) = 0x00FF;
    for (u32 v = 0; v < 24; v++) {
        V(v, 0x0) = 0;
        V(v, 0x2) = 0;
        V(v, 0x4) = 0;
        V(v, 0x6) = 0x1000 / 8;
        V(v, 0x8) = 0;
        V(v, 0xA) = 0;
    }
    R(0x190) = 0;
    R(0x194) = 0;
    R(0x198) = 0;
    set_attr(0xC000);
    for (u32 k = 0; k < 4; k++) {
        u8 *b = ram + 16 * k;
        b[0] = 0x00;
        b[1] = k == 0 ? 0x07 : k == 1 ? 0x04 : k == 2 ? 0x00 : 0x03;
        for (u32 j = 0; j < 14; j++)
            b[2 + j] = (u8)(k == 0 ? 0 : (j < 7 ? 0x77 : 0x99) + (u8)k);
    }
    R(0x1A6) = 0x1000 / 8;
    for (u32 i = 0; i < 64; i += 2)
        R(0x1A8) = (u16)(ram[i] | ram[i + 1] << 8);
    set_attr(0xC010);
    while (R(0x1AE) & 0x400) {
    }
    set_attr(0xC000);
    R(0x180) = 0x3FFF;
    R(0x182) = 0x3FFF;
    static const u16 adsr1[4] = {0x2800, 0x00F0, 0x0007, 0x0007};
    static const u16 adsr2[4] = {0x1FC8, 0x1FEA, 0x1FCC, 0x1FCC};
    static const u16 pitch[4] = {0x1000, 0x0C00, 0x0800, 0x1400};
    for (u32 v = 0; v < 4; v++) {
        V(v, 0x0) = 0x2000 + 0x400 * v;
        V(v, 0x2) = 0x3000 - 0x400 * v;
        V(v, 0x4) = pitch[v];
        V(v, 0x6) = 0x1010 / 8;
        V(v, 0x8) = adsr1[v];
        V(v, 0xA) = adsr2[v];
    }
    edge();
    kon(0xF);
    edge();
    edge();
    koff(1u << 3);
    edge();
    koff(1u << 1);
    kon(1u << 3);
    edge();
    koff((1u << 0) | (1u << 2));
    edge();
    edge();
    koff(1u << 3);
    for (u32 k = 0; k < 14; k++)
        edge();
    OUT[0] = 1;
    OUT[1] = 2;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
