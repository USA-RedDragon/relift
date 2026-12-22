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
STUB(card_write, 0xB0, 0x4E)
STUB(card_read, 0xB0, 0x4F)
STUB(bu_init, 0xA0, 0x55)
STUB(card_info, 0xA0, 0xAB)
STUB(f_open, 0xB0, 0x32)
STUB(f_close, 0xB0, 0x36)
STUB(f_format, 0xB0, 0x41)
static u32 ev[4];
static unsigned char buf[128] __attribute__((aligned(4)));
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
    u32 bits = 0;
    bits |= (poll(0) == 2) << 0;
    poll(WIN);
    card_info(0, 0, 0, 0);
    bits |= (poll(0) == 0) << 1;
    bits |= (poll(WIN) == 5) << 2;
    card_read(0, 0, (u32)buf, 0);
    bits |= (poll(0) == 0) << 3;
    bits |= (poll(WIN) == 1) << 4;
    bits |= (buf[0] == 'M' && buf[1] == 'C') << 5;
    for (u32 i = 0; i < 128; i++)
        buf[i] = 0xAB;
    card_write(0, 100, (u32)buf, 0);
    bits |= (poll(0) == 0) << 6;
    bits |= (poll(WIN) == 1) << 7;
    f_format((u32) "bu00:", 0, 0, 0);
    bits |= (poll(0) == 1) << 8;
    u32 fd = f_open((u32) "bu00:SAVE", 0x200 | 2 | 1 << 16, 0, 0);
    bits |= (poll(0) == 1) << 9;
    f_close(fd, 0, 0, 0);
    bits |= (poll(0) == 0) << 10;
    OUT[0] = bits;
    OUT[1] = 0;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
