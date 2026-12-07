// Backup chip proof: probe, write, read back, print (nocash port); a second run reads what the first saved.
// -DFLASH: 3-byte addresses, sector erase; otherwise 2-byte-address EEPROM.
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
#define R16(a) (*(volatile u16 *)(a))
#define R32(a) (*(volatile u32 *)(a))
#define A0 0x040001A0
#define A2 0x040001A2
#ifdef FLASH
#define AB 3
#define PAGE 256
#else
#define AB 2
#define PAGE 32
#endif

static u8 xfer(u8 v, int hold)
{
    R16(A0) = 0xA000 | (hold ? 0x40 : 0);
    R16(A2) = v;
    while (R16(A0) & 0x80)
        ;
    return (u8)R16(A2);
}
static void say(const char *s) { R32(0x04FFFA10) = (u32)s; }
static char line[120];
static int ll;
static void c(char ch) { line[ll++] = ch; }
static void s(const char *t) { while (*t) c(*t++); }
static void hex(u32 v, int n)
{
    for (int i = n - 1; i >= 0; i--)
        c("0123456789ABCDEF"[(v >> (4 * i)) & 15]);
}
static void flush(void) { c(10); c(0); say(line); ll = 0; }
static void addr(u32 a)
{
    for (int i = AB - 1; i >= 0; i--)
        xfer((u8)(a >> (8 * i)), 1);
}
static void wren(void) { xfer(0x06, 0); }
static u8 rdsr(void) { xfer(0x05, 1); return xfer(0, 0); }
static void wait(void) { while (rdsr() & 1) ; }
static void rd(u32 a, u8 *d, u32 n)
{
    xfer(0x03, 1);
    addr(a);
    for (u32 i = 0; i < n; i++)
        d[i] = xfer(0, i + 1 < n);
}
static void wr(u32 a, const u8 *d, u32 n)
{
    wren();
#ifdef FLASH
    xfer(0x0A, 1); // page write
#else
    xfer(0x02, 1);
#endif
    addr(a);
    for (u32 i = 0; i < n; i++)
        xfer(d[i], i + 1 < n);
    wait();
}
static void dump(const char *tag, u32 a)
{
    u8 b[16];
    rd(a, b, 16);
    s(tag); c(' '); hex(a, 5); c(':');
    for (int i = 0; i < 16; i++) { c(i % 4 ? ' ' : ' '); hex(b[i], 2); }
    flush();
}
static u32 whole(u32 size)
{
    u8 b[64];
    u32 h = 5381;
    for (u32 a = 0; a < size; a += 64) {
        rd(a, b, 64);
        for (int i = 0; i < 64; i++)
            h = h * 33 + b[i];
    }
    return h;
}
#define SIZE 0x800
static u8 pat[PAGE];

__asm__(".section .text.start\n.global _start\n.arm\n_start: ldr sp, =0x023F0000\n b main2\n.ltorg\n.text\n");
__attribute__((noreturn)) void main2(void)
{
    R16(0x04000204) &= ~0x0800; // the card belongs to the ARM9
    u8 h[8];
    rd(0, h, 8);
    s("status "); hex(rdsr(), 2); flush();
    if (h[0] == 'R' && h[1] == 'L' && h[2] == 'S' && h[3] == 'V') {
        s("second run, counter "); hex(h[4], 2); flush();
        dump("head", 0);
        dump("data", 0x100);
        dump("cross", 0x1F8);
        dump("prot", 0x300);
        u8 z = 0;
        wr(4, &z, 1);
        dump("head", 0);
    } else {
        s("first run"); flush();
        static const u8 hd[8] = {'R', 'L', 'S', 'V', 1, 0, 0, 0};
        wr(0, hd, 8);
        for (u32 off = 0; off < 0x100; off += PAGE) {
            for (u32 i = 0; i < PAGE; i++)
                pat[i] = (u8)(i * 7 + 3 + off);
            wr(0x100 + off, pat, PAGE);
        }
#if defined(EDGE) && !defined(FLASH)
        for (u32 i = 0; i < 16; i++)
            pat[i] = (u8)(0xA0 + i);
        wr(PAGE - 8 + 0x100, pat, 16); // runs past the end of a page: wraps inside it
#endif
        dump("head", 0);
        dump("data", 0x100);
        dump("wrap", 0x100 + PAGE - 8);
        dump("wrap2", 0x100);
#if defined(EDGE) && !defined(FLASH)
        // block protect: all of it; a write must change nothing
        wren(); xfer(0x01, 1); xfer(0x0C, 0);
        wait();
        s("status "); hex(rdsr(), 2); flush();
        for (u32 i = 0; i < 16; i++)
            pat[i] = 0x55;
        wr(0x300, pat, 16);
        dump("prot", 0x300);
        wren(); xfer(0x01, 1); xfer(0x00, 0);
        wait();
        s("status "); hex(rdsr(), 2); flush();
        wr(0x300, pat, 16);
        dump("unprot", 0x300);
#endif
    }
    s("chip hash "); hex(whole(SIZE), 8); flush();
    say("done\n");
    for (;;)
        ;
}
