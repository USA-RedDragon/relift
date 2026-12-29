#define R8(a) (*(volatile unsigned char *)(a))
#define R16(a) (*(volatile unsigned short *)(a))
#define OUT ((volatile unsigned *)0x02100040u)

static unsigned spi(unsigned ctrl, unsigned value)
{
    R16(0x040001c0) = ctrl;
    R8(0x040001c2) = value;
    while (R16(0x040001c0) & 0x80) {}
    return R8(0x040001c2);
}

static void page(unsigned p)
{
    spi(0x8a00, 0);
    spi(0x8200, p);
}

static unsigned pen_flags(void)
{
    page(3);
    spi(0x8a00, (9 << 1) | 1);
    return spi(0x8200, 0) & 0xc0;
}

static unsigned burst(void)
{
    page(0xfc);
    spi(0x8a00, 3);
    unsigned first = spi(0x8a00, 0) << 8;
    first |= spi(0x8a00, 0);
    for (unsigned i = 2; i < 20; ++i) spi(i < 19 ? 0x8a00 : 0x8200, 0);
    return first;
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    OUT[0] = 0x54534345;
    OUT[1] = burst();
    while (R16(0x04000130) & 2) {}
    OUT[2] = pen_flags();
    while (!(R16(0x04000130) & 2)) {}
    OUT[3] = pen_flags();
    OUT[4] = burst();
    OUT[5] = burst();
    spi(0x8800, 0);
    spi(0x8000, 0x40);
    for (;;) R8(0x04000301) = 0x80;
}
