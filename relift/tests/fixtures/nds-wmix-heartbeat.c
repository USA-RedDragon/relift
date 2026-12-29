typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define R8(a) (*(volatile u8 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define R32(a) (*(volatile u32 *)(a))
#define SD(o) (0x04004a00u + (o))
#define FIFO R16(SD(0x30))
#define OUT ((volatile u32 *)0x02100040u)

__attribute__((noinline)) static u32 command(u16 cmd, u32 arg)
{
    R32(SD(0x1c)) = 0;
    R32(SD(4)) = arg;
    R16(SD(0)) = cmd;
    return R32(SD(0x0c));
}

static u32 reg(unsigned at)
{
    return command(0x434, 0x10000000u | at << 9) & 255u;
}

static u32 look(void)
{
    u32 v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= reg(0x408 + i) << (i * 8);
    return v;
}

static int send(const u16 *words, unsigned count)
{
    if (command(0xc35, 0x94000080u | (0x1000u - 128u) << 9) != 0x2000) return 0;
    for (unsigned i = 0; i < 64; ++i) FIFO = i < count ? words[i] : 0xa5a5;
    return (R32(SD(0x1c)) & 4) != 0;
}

static int receive(u16 frame[64])
{
    if (command(0x1c35, 0x14000080u | (0x1000u - 128u) << 9) != 0x2000) return 0;
    for (unsigned i = 0; i < 64; ++i) frame[i] = FIFO;
    return (R32(SD(0x1c)) & 4) != 0;
}

static int startup(void)
{
    R16(0x04004500) = 0x824a;
    while (R8(0x04004501) & 0x80) {}
    R16(0x04004500) = 0x8030;
    while (R8(0x04004501) & 0x80) {}
    R16(0x04004500) = 0x8110;
    while (R8(0x04004501) & 0x80) {}
    R16(SD(0x24)) = 0x100;
    command(3, 0);
    command(7, 0x10000);
    command(0x434, 0x88000402);
    if (command(0xc35, 0x94000004u | 0xffcu << 9) != 0x2000) return 0;
    FIFO = 1;
    FIFO = 0;
    u16 frame[64];
    if (look() != 0x00080000u || !receive(frame) || frame[3] != 1) return 0;
    const u16 connect[] = {0, 8, 0, 2, 0x100, 0, 0};
    if (!send(connect, 7) || look() != 0x000a0000u || !receive(frame) || frame[3] != 3 || frame[5] != 0x0100) return 0;
    const u16 setup[] = {0, 2, 0, 4};
    if (!send(setup, 4) || look() != 0x000e0001u || !receive(frame) || frame[3] != 0x1001) return 0;
    const u16 channels[] = {1, 2, 0, 0x0e};
    if (!send(channels, 4) || look() != 0x00060001u || !receive(frame)) return 0;
    if (frame[3] != 0x000e || frame[4] != 0x0100 || frame[5] != 0x096c || reg(0x405)) return 0;
    return 1;
}

static unsigned probe(void)
{
    if (!startup()) return 1;
    OUT[1] = 0x53544152;
    const u16 challenge[] = {1, REQUEST_LENGTH, 0, 0x002e, EXTENSION & 0xffffu, EXTENSION >> 16, 0x9bdf, 0x1357, 0x2468, 0xace0};
    const u16 second[] = {1, 14, 0, 0x002e, 0x2008, 0, 0xcdef, 0x89ab, 0x7531, 0xfdb9};
    if (!send(challenge, 10)) return 2;
    OUT[12] = 0x53454e54;
    if (!send(second, 10)) return 2;
    for (unsigned i = 0; i < 2; ++i) {
        OUT[2 + 5 * i] = look();
        u16 frame[64];
        if (!reg(0x405) || !receive(frame)) return 3;
        OUT[3 + 5 * i] = frame[0] | (u32)frame[1] << 16;
        OUT[4 + 5 * i] = frame[3] | (u32)frame[4] << 16;
        OUT[5 + 5 * i] = frame[6] | (u32)frame[7] << 16;
        OUT[6 + 5 * i] = frame[8] | (u32)frame[9] << 16;
        if (frame[2] || frame[5]) return 4;
    }
    return reg(0x405) ? 5 : 0;
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    OUT[0] = 0x574d0000u | probe();
    R16(0x040001c0) = 0x8800;
    R16(0x040001c2) = 0;
    while (R16(0x040001c0) & 0x80) {}
    R16(0x040001c0) = 0x8000;
    R16(0x040001c2) = 0x40;
    for (;;) R8(0x04000301) = 0x80;
}
