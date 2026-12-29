typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define R8(a) (*(volatile u8 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define R32(a) (*(volatile u32 *)(a))
#define MMC(o) (0x04004800u + (o))
#define OUT ((volatile u32 *)0x02100040u)
#define RX (1u << 24)
#define ERROR (0x7fu << 16)
#define RCA 0x12340000u

static u32 poll(u32 mask)
{
    for (unsigned i = 0; i < 4096; ++i) {
        u32 v = R32(MMC(0x1c));
        if (v & (mask | ERROR)) return v;
    }
    return 0;
}

static u32 command(u16 command, u32 arg, u32 mask)
{
    R32(MMC(0x1c)) = 0;
    R32(MMC(4)) = arg;
    R16(MMC(0)) = command;
    return poll(mask);
}

static int reply(u16 op, u32 arg, unsigned out)
{
    if ((command(op, arg, 1) & (1 | ERROR)) != 1) return 0;
    OUT[out] = R32(MMC(0xc));
    return 1;
}

static int read_block(unsigned op, unsigned arg, unsigned n)
{
    if ((command((u16)op, arg, RX) & (RX | ERROR)) != RX) return 0;
    u32 hash = 2166136261u;
    for (unsigned i = 0; i < 256; ++i) {
        u16 v = R16(MMC(0x30));
        hash = (hash ^ (v & 255u)) * 16777619u;
        hash = (hash ^ (v >> 8)) * 16777619u;
    }
    OUT[n] = hash;
    return (poll(4) & (4 | ERROR)) == 4;
}

static int init(void)
{
    R16(MMC(2)) = 0x401;
    R16(MMC(0x24)) = 0x100;
    R16(MMC(0x26)) = 512;
    if ((command(0, 0, 1) & (1 | ERROR)) != 1) return 0;
    if (!reply(1, 0, 1) || !reply(1, 0x40ff8080u, 2)) return 0;
    if ((command(2, 0, 1) & (1 | ERROR)) != 1) return 0;
    for (unsigned i = 0; i < 4; ++i) OUT[3 + i] = R32(MMC(0xc + 4 * i));
    if (!reply(3, RCA, 7) || !reply(9, RCA, 8)) return 0;
    for (unsigned i = 1; i < 4; ++i) OUT[8 + i] = R32(MMC(0xc + 4 * i));
    return reply(7, RCA, 12) && reply(13, RCA, 13);
}

static unsigned probe(void)
{
    if (!init()) return 1;
    if (!read_block(8, 0, 14)) return 2;
    if (!reply(6, 0x03b70100u, 15) || !reply(6, 0x01b90100u, 16)) return 3;
    if (!read_block(8, 0, 17)) return 4;
    if (!reply(6, 0x03c0a500u, 18) || !reply(13, RCA, 19) || !reply(13, RCA, 20)) return 5;
    if (!reply(6, 0x02b90100u, 21) || !read_block(8, 0, 22)) return 6;
    if (!read_block(17, 512, 23)) return 7;
    (void)command(0x307, 0, 1);
    if (!reply(13, RCA, 24)) return 8;
    OUT[25] = command(0x410, 512, 1) & (1u << 22);
    if ((command(0x609, RCA, 1) & (1 | ERROR)) != 1 || !reply(13, RCA, 26)) return 9;
    if (!reply(7, RCA, 27) || !reply(17, 0x00400000u, 28)) return 10;
    if (!reply(13, RCA, 29) || !read_block(8, 0, 30)) return 11;
    R16(MMC(8)) = 0;
    R16(MMC(0xa)) = 9;
    if (!reply(23, 2, 31)) return 12;
    (void)command(18, 512, 1);
    for (unsigned b = 0; b < 2; ++b) {
        u32 status = poll(RX);
        OUT[32 + b * 2] = status & (RX | 4 | ERROR);
        if (!(status & RX) || (status & ERROR)) return 13;
        R32(MMC(0x1c)) = ~RX;
        u32 hash = 2166136261u;
        for (unsigned i = 0; i < 256; ++i) {
            u16 v = R16(MMC(0x30));
            hash = (hash ^ (v & 255u)) * 16777619u;
            hash = (hash ^ (v >> 8)) * 16777619u;
        }
        OUT[33 + b * 2] = hash;
    }
    if (!reply(13, RCA, 36)) return 14;
    return 0;
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    OUT[0] = 0x4d4d0000u | probe();
    R16(0x040001c0) = 0x8800;
    R16(0x040001c2) = 0;
    while (R16(0x040001c0) & 0x80) {}
    R16(0x040001c0) = 0x8000;
    R16(0x040001c2) = 0x40;
    for (;;) R8(0x04000301) = 0x80;
}
