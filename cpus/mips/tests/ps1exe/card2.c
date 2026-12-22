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
STUB(new_card, 0xB0, 0x50)
STUB(bu_init, 0xA0, 0x55)
STUB(card_info, 0xA0, 0xAB)
static unsigned char buf[128] __attribute__((aligned(4)));
static void wait(void)
{
    u32 last = *(volatile u32 *)0x1F801120 & 0xFFFF, d = 0;
    while (d < 300000) {
        u32 now = *(volatile u32 *)0x1F801120 & 0xFFFF;
        d += (now - last) & 0xFFFF;
        last = now;
    }
}
int main(void)
{
    *(volatile u32 *)0x1F801124 = 0x200;
    u32 ok = open_event(0xF4000001, 0x4, 0x2000, 0);
    u32 nw = open_event(0xF4000001, 0x2000, 0x2000, 0);
    enable_event(ok, 0, 0, 0);
    enable_event(nw, 0, 0, 0);
    init_card(1, 0, 0, 0);
    start_card(0, 0, 0, 0);
    bu_init(0, 0, 0, 0);
    wait();
    card_info(0, 0, 0, 0);
    wait();
    u32 n0 = test_event(nw, 0, 0, 0), o0 = test_event(ok, 0, 0, 0);
    u32 r0 = card_read(0, 0, (u32)buf, 0);
    wait();
    u32 read_header = buf[0] == 'M';
    u32 n1 = test_event(nw, 0, 0, 0);
    new_card(0, 0, 0, 0);
    u32 mc = buf[0] == 'M' && buf[1] == 'C';
    u32 o1 = test_event(ok, 0, 0, 0);
    u32 bad = card_read(0, 0x401, (u32)buf, 0);
    card_read(0, 100, (u32)buf, 0);
    wait();
    u32 before = buf[0];
    for (u32 i = 0; i < 128; i++)
        buf[i] = 0xAB;
    card_write(0, 100, (u32)buf, 0);
    wait();
    for (u32 i = 0; i < 128; i++)
        buf[i] = 0;
    card_read(0, 100, (u32)buf, 0);
    wait();
    u32 again = buf[0] == 0xAB && buf[127] == 0xAB;
    OUT[0] = n0 | o0 << 1 | n1 << 2 | read_header << 3 | mc << 4 | o1 << 5 | (bad == 0) << 6 | again << 7 | (r0 == 1) << 8;
    OUT[1] = before;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
