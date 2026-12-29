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

static void key(unsigned bit)
{
    while (R16(0x04000130) & bit) {}
}

__attribute__((section(".text.start"), noreturn)) void _start(void)
{
    key(1);
    spi(0x8a00, 0);
    spi(0x8200, 0xfc);
    spi(0x8a00, 3);
    unsigned first_hi = spi(0x8a00, 0);
    OUT[0] = 0x54534300u | first_hi;
    key(2);
    unsigned first_lo = spi(0x8a00, 0);
    unsigned next_hi = spi(0x8a00, 0);
    unsigned next_lo = spi(0x8200, 0);
    OUT[1] = first_hi << 8 | first_lo;
    OUT[2] = next_hi << 8 | next_lo;
    spi(0x8800, 0);
    spi(0x8000, 0x40);
    for (;;) R8(0x04000301) = 0x80;
}
