typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define R8(a) (*(volatile u8 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define R32(a) (*(volatile u32 *)(a))
#define SD(o) (0x04004800u + (o))
#define OUT ((volatile u32 *)0x02100040u)
#define BUF ((volatile u8 *)0x02101000u)

static u32 poll(u32 mask)
{
    for (unsigned i = 0; i < 2048; ++i) {
        u32 status = R32(SD(0x1c));
        if (status & (0x7fu << 16)) return 0;
        if (status & mask) return status;
    }
    return 0;
}

static u32 command(u16 index, u32 arg, u32 mask)
{
    R32(SD(0x1c)) = 0;
    R32(SD(4)) = arg;
    R16(SD(0)) = index;
    return poll(mask);
}

static u32 le16(unsigned at)
{
    return BUF[at] | (u32)BUF[at + 1] << 8;
}

static u32 le32(unsigned at)
{
    return le16(at) | le16(at + 2) << 16;
}

static int sector(u32 lba, int write)
{
    const u32 ready = 1u << (write ? 25 : 24);
    if (!command(write ? 24 : 17, lba, ready)) return 0;
    for (unsigned i = 0; i < 512; i += 2) {
        if (write) R16(SD(0x30)) = le16(i);
        else {
            const u16 word = R16(SD(0x30));
            BUF[i] = (u8)word;
            BUF[i + 1] = (u8)(word >> 8);
        }
    }
    return poll(4) != 0;
}

static int sd_physical_v2_00_sec_4_10_1_table_4_35(u32 rca)
{
    if (command(0x410, 512, 1) || !(R32(SD(0x1c)) & (1u << 22))) return 0;
    if (!command(0x40d, rca, 1)) return 0;
    OUT[5] = R32(SD(0xc));
    if (command(0x410, 512, 1) || !(R32(SD(0x1c)) & (1u << 22))) return 0;
    if (!command(0x609, rca, 1) || !command(0x40d, rca, 1)) return 0;
    OUT[6] = R32(SD(0xc));
    if (!command(0x507, rca, 1) || !command(0x410, 513, 1)) return 0;
    OUT[7] = R32(SD(0xc));
    for (unsigned i = 8; i < 10; ++i) {
        if (!command(0x40d, rca, 1)) return 0;
        OUT[i] = R32(SD(0xc));
    }
    return 1;
}

static unsigned probe(void)
{
    R16(SD(2)) = 0x400;
    R16(SD(0x24)) = 0x100;
    R16(SD(0x26)) = 512;
    if (!command(0, 0, 1)) return 0x10;
    if (!command(8, 0x1aa, 1)) return 0x11;
    if (!command(55, 0, 1)) return 0x12;
    if (!command(0x40 | 41, 0x40ff8000u, 1)) return 0x13;
    if ((R32(SD(0xc)) >> 30) != 3) return 0x14;
    if (!command(2, 0, 1)) return 0x15;
    if (!command(3, 0, 1)) return 0x16;
    if (!sd_physical_v2_00_sec_4_10_1_table_4_35(R32(SD(0xc)) & 0xffff0000u)) return 0x17;
    if (!sector(0, 0) ||
        le16(510) != 0xaa55 || BUF[450] != 0x0c) return 2;
    u32 part = le32(454);
    if (!part || !sector(part, 0) || le16(510) != 0xaa55 || le16(11) != 512) return 3;
    u32 spc = BUF[13], fat = part + le16(14), fatsz = le32(36), root = le32(44);
    if (spc != 64 || !BUF[16] || !fatsz || root < 2) return 4;
    u32 first = fat + BUF[16] * fatsz;
    if (!sector(first + (root - 2) * spc, 0)) return 5;
    u32 cluster = 0;
    static const u8 name[11] = "PATH    BIN";
    for (unsigned off = 0; off < 512 && BUF[off]; off += 32) {
        unsigned pos = 0;
        while (pos < 11 && BUF[off + pos] == name[pos]) ++pos;
        if (pos == 11 && le32(off + 28) == 32768 + 512) {
            cluster = le16(off + 26) | le16(off + 20) << 16;
            break;
        }
    }
    if (cluster < 2 || !sector(first + (cluster - 2) * spc, 0)) return 6;
    OUT[1] = le32(0);
    if (!sector(fat + (cluster >> 7), 0)) return 7;
    u32 next = le32((cluster & 127) * 4) & 0x0fffffffu;
    if (next < 2 || next >= 0x0ffffff8u || next == cluster) return 8;
    const u32 last = first + (next - 2) * spc;
    if (!sector(last, 0)) return 9;
    OUT[2] = le32(0);
    OUT[3] = le32(508);
    if (OUT[2] == 0x11223344u) {
        BUF[0] = 0x99;
        if (!sector(last, 1)) return 10;
    }
    if (!sector(last, 0)) return 11;
    OUT[4] = le32(0);
    return 0;
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    for (unsigned i = 0; i < 10; ++i) OUT[i] = 0;
    OUT[0] = 0x51000000u | probe();
    R16(0x040001c0) = 0x8800;
    R16(0x040001c2) = 0;
    while (R16(0x040001c0) & 0x80) {}
    R16(0x040001c0) = 0x8000;
    R16(0x040001c2) = 0x40;
    for (;;) R8(0x04000301) = 0x80;
}
