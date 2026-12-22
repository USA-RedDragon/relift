typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
#define STUB(name, vec, num)                                                      \
    __attribute__((noinline, naked)) static u32 name(u32 a, u32 b, u32 c, u32 d) \
    {                                                                             \
        __asm__ volatile(".set noreorder\n li $10," #vec "\n jr $10\n li $9," #num "\n.set reorder"); \
    }
STUB(open_event, 0xB0, 0x08)
STUB(enable_event, 0xB0, 0x0C)
STUB(test_event, 0xB0, 0x0B)
STUB(init_card, 0xB0, 0x4A)
STUB(start_card, 0xB0, 0x4B)
STUB(bu_init, 0xA0, 0x55)
STUB(f_open, 0xB0, 0x32)
STUB(f_read, 0xB0, 0x34)
STUB(f_write, 0xB0, 0x35)
STUB(f_close, 0xB0, 0x36)
STUB(f_format, 0xB0, 0x41)
STUB(f_first, 0xB0, 0x42)
STUB(f_erase, 0xB0, 0x45)
STUB(f_undel, 0xB0, 0x46)
STUB(get_errno, 0xB0, 0x54)
STUB(getc_, 0xA0, 0x08)
STUB(putc_, 0xA0, 0x09)
static u32 ev[4];
static unsigned char buf[0x2000] __attribute__((aligned(4)));
static unsigned char dir[0x28] __attribute__((aligned(4)));
static u32 poll(u32 win)
{
    u32 got = 0, last = *(volatile u32 *)0x1F801120 & 0xFFFF, d = 0;
    for (;;) {
        for (u32 i = 0; i < 4; i++)
            if (test_event(ev[i], 0, 0, 0))
                got |= 1u << i;
        u32 now = *(volatile u32 *)0x1F801120 & 0xFFFF;
        d += (now - last) & 0xFFFF;
        last = now;
        if (d >= win)
            return got;
    }
}
static u32 sum(const unsigned char *p, u32 n)
{
    u32 s = 0;
    for (u32 i = 0; i < n; i++)
        s = s * 31 + p[i];
    return s;
}
#define WIN 300000
int main(void)
{
    *(volatile u32 *)0x1F801124 = 0x200;
    static const u32 cls[4] = {0xF0000011, 0xF0000011, 0xF4000001, 0xF4000001};
    static const u32 spec[4] = {0x4, 0x100, 0x4, 0x100};
    for (u32 i = 0; i < 4; i++) {
        ev[i] = open_event(cls[i], spec[i], 0x2000, 0);
        enable_event(ev[i], 0, 0, 0);
    }
    init_card(1, 0, 0, 0);
    start_card(0, 0, 0, 0);
    bu_init(0, 0, 0, 0);
    u32 bits = (get_errno(0, 0, 0, 0) == 9) << 21;
    poll(WIN);
    f_format((u32) "bu00:", 0, 0, 0);
    for (u32 i = 0; i < sizeof buf; i++)
        buf[i] = (unsigned char)(i * 7 + 3);
    u32 want = sum(buf, 0x80);
    u32 fd = f_open((u32) "bu00:AAA", 0x200 | 2 | 1 << 16, 0, 0);
    f_write(fd, (u32)buf, 0x2000, 0);
    f_close(fd, 0, 0, 0);
    fd = f_open((u32) "bu00:BBB", 0x200 | 2 | 1 << 16, 0, 0);
    f_close(fd, 0, 0, 0);
    f_erase((u32) "bu00:BBB", 0, 0, 0);
    bits |= (f_first((u32) "bu00:BBB", (u32)dir, 0, 0) == 0) << 0;
    poll(0);
    bits |= (f_undel((u32) "bu00:BBB", 0, 0, 0) == 1) << 1;
    bits |= (poll(0) == 1) << 2;
    bits |= (f_first((u32) "bu00:BBB", (u32)dir, 0, 0) != 0) << 3;
    poll(0);
    bits |= (f_undel((u32) "bu00:BBB", 0, 0, 0) == 0) << 4;
    bits |= (get_errno(0, 0, 0, 0) == 0x11) << 5;
    poll(0);
    fd = f_open((u32) "bu00:AAA", 1, 0, 0);
    poll(0);
    bits |= ((int)getc_(fd, 0, 0, 0) == -1) << 6;
    bits |= (poll(WIN) == 0) << 7;
    bits |= (putc_('A', fd, 0, 0) == 0) << 8;
    bits |= (poll(0) == 0) << 9;
    f_close(fd, 0, 0, 0);
    poll(0);
    u32 sub = f_open((u32) "bu03:AAA", 1, 0, 0);
    bits |= ((int)sub == -1) << 10;
    bits |= (get_errno(0, 0, 0, 0) == 0x10) << 11;
    bits |= (poll(0) == 2) << 12;
    bits |= (f_first((u32) "bu01:*", (u32)dir, 0, 0) == 0) << 13;
    poll(0);
    fd = f_open((u32) "bu00:AAA", 1 | 0x8000, 0, 0);
    poll(0);
    for (u32 i = 0; i < 0x100; i++)
        buf[i] = 0;
    u32 r = f_read(fd, (u32)buf, 0x80, 0);
    bits |= (r == 0) << 14;
    bits |= (sum(buf, 0x80) == 0) << 15;
    bits |= (poll(0) == 0) << 16;
    bits |= ((int)f_read(fd, (u32)buf + 0x80, 0x80, 0) == -1) << 17;
    bits |= (get_errno(0, 0, 0, 0) == 0x10) << 18;
    bits |= (poll(WIN) == 5) << 19;
    bits |= (sum(buf, 0x80) == want) << 20;
    f_close(fd, 0, 0, 0);
    OUT[0] = bits;
    OUT[1] = 0;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
