typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define R8(a) (*(volatile u8 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define R32(a) (*(volatile u32 *)(a))
#define SD(o) (0x04004800u + (o))
#define OUT ((volatile u32 *)0x02100040u)
#define BUF ((volatile u8 *)0x02101000u)
#define LIST ((const volatile u8 *)0x02102000u)

static u32 poll(u32 mask)
{
    for (unsigned i = 0; i < 2048; ++i) {
        u32 status = R32(SD(0x1c));
        if (status & (mask | (0x7fu << 16))) return status;
    }
    return 0;
}

static u32 command(unsigned index, u32 arg, u32 mask)
{
    R32(SD(0x1c)) = 0;
    R32(SD(4)) = arg;
    R16(SD(0)) = index;
    return poll(mask);
}

static unsigned le16(const volatile u8 *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static u32 le32(const volatile u8 *p)
{
    return le16(p) | (u32)le16(p + 2) << 16;
}

static unsigned sector(unsigned lba, unsigned write)
{
    const u32 ready = 1u << (write ? 25 : 24);
    if (!(command(write ? 24 : 17, lba << 9, ready) & ready)) return 0;
    for (unsigned i = 0; i < 512; i += 2) {
        if (write) R16(SD(0x30)) = le16(BUF + i);
        else {
            u16 w = R16(SD(0x30));
            BUF[i] = (u8)w;
            BUF[i + 1] = (u8)(w >> 8);
        }
    }
    return (poll(4) & 4) != 0;
}

static unsigned find(unsigned dir, unsigned blocks, const volatile u8 *name, unsigned len, unsigned *size)
{
    for (unsigned b = 0; b < blocks; ++b) {
        if (!sector(dir + b, 0)) return 0;
        for (unsigned p = 0; p < 512; p += 32) {
            const volatile u8 *e = BUF + p;
            if (!e[0]) return 0;
            if (e[0] == 0xe5 || e[11] == 0x0f || (e[11] & 8)) continue;
            unsigned at = 0;
            for (unsigned i = 0; i < 11; ++i) {
                if (i == 8 && e[i] != ' ') {
                    if (at == len || name[at] != '.') { at = 99; break; }
                    ++at;
                }
                unsigned ch = e[i];
                if (ch == ' ') continue;
                if (at == len) { at = 99; break; }
                unsigned want = name[at++];
                if (want >= 'a' && want <= 'z') want -= 'a' - 'A';
                if (ch != want) { at = 99; break; }
            }
            if (at == len) {
                *size = le32(e + 28);
                return le16(e + 26);
            }
        }
    }
    return 0;
}

static const volatile u8 *path(unsigned drive)
{
    for (unsigned i = 0; i < 11; ++i) {
        const volatile u8 *e = LIST + 84 * i;
        if (e[0] == drive && e[1] == 9 && e[2] == 6 &&
            e[20] == 'n' && e[21] == 'a' && e[22] == 'n' && e[23] == 'd' && e[24] == ':' && e[25] == '/')
            return e + 26;
    }
    return 0;
}

static unsigned file(const volatile u8 *name, unsigned root, unsigned root_blocks,
                     unsigned first, unsigned cluster_blocks, unsigned size)
{
    if (!name) return 0;
    unsigned dir = root, blocks = root_blocks;
    for (unsigned depth = 0; depth < 6; ++depth) {
        unsigned len = 0, bytes;
        while (len < 12 && name[len] && name[len] != '/') ++len;
        if (!len || len == 12) return 0;
        unsigned cluster = find(dir, blocks, name, len, &bytes);
        if (cluster < 2) return 0;
        dir = first + (cluster - 2) * cluster_blocks;
        if (!name[len]) return bytes == size ? dir : 0;
        name += len + 1;
        blocks = cluster_blocks;
    }
    return 0;
}

static unsigned fill(unsigned start)
{
    for (unsigned i = start; i < 512; ++i)
        if (BUF[i] != 0x67) return 0;
    return 1;
}

static void probe(void)
{
    R16(SD(2)) = 0x401;
    R16(SD(0x24)) = 0x100;
    R16(SD(0x26)) = 512;
    command(0, 0, 1);
    if (!(command(1, 0x40ff8080u, 1) & 1)) return;
    if (!(command(2, 0, 1) & 1) || !(command(3, 1u << 16, 1) & 1)) return;
    if (!(command(7, 1u << 16, 1) & 1) || !sector(0, 0)) return;
    unsigned part = le32(BUF + 454);
    if (!part || !sector(part, 0) || le16(BUF + 11) != 512) return;
    unsigned nclus = BUF[13], rd = part + le16(BUF + 14) + BUF[16] * le16(BUF + 22);
    unsigned rb = (le16(BUF + 17) + 15) >> 4;
    if (nclus < 2 || !rb) return;
    u32 sizes[2] = {512, 1024};
    static const u8 decoys[2][41] = {
        "title/00030004/54455355/data/private.sav",
        "title/00030004/54455355/data/public.sav",
    };
    for (unsigned i = 0; i < 2; ++i) {
        unsigned lba = file(path(i == 0 ? 'G' : 'H'), rd, rb, rd + rb, nclus, sizes[i]);
        if (!lba || !sector(lba, 0)) continue;
        const u32 before = le32(BUF);
        OUT[i] = before;
        unsigned intact = fill(4);
        if (before == (i == 0 ? 0x50525631u : 0x50554231u)) {
            BUF[0] = 0x32;
            if (sector(lba, 1)) OUT[2] |= 1u << i;
        }
        if (intact && (i == 0 || (sector(lba + 1, 0) && fill(0)))) OUT[3] |= 1u << i;
    }
    for (unsigned i = 0; i < 2; ++i) {
        unsigned lba = file(decoys[i], rd, rb, rd + rb, nclus, sizes[i]);
        if (lba && sector(lba, 0) && le32(BUF) == (i == 0 ? 0x40525631u : 0x40554231u) && fill(4) &&
            (i == 0 || (sector(lba + 1, 0) && fill(0)))) OUT[3] |= 4u << i;
    }
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    OUT[0] = OUT[1] = OUT[2] = OUT[3] = 0;
    probe();
    R16(0x040001c0) = 0x8800;
    R16(0x040001c2) = 0;
    while (R16(0x040001c0) & 0x80) {}
    R16(0x040001c0) = 0x8000;
    R16(0x040001c2) = 0x40;
    for (;;) R8(0x04000301) = 0x80;
}
