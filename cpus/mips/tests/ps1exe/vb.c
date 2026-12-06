typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
#define RES ((volatile u32 *)0x80100000)
#define STUB(name, vec, num)                                                 \
    __attribute__((noinline, naked)) static u32 name(u32 a, u32 b, u32 c, u32 d) \
    {                                                                        \
        __asm__ volatile(".set noreorder\n li $10," #vec "\n jr $10\n li $9," #num "\n.set reorder"); \
    }
STUB(open_event, 0xB0, 0x08)
STUB(enable_event, 0xB0, 0x0C)
STUB(test_event, 0xB0, 0x0B)
/* The kernel's default vblank handling: which events a vblank delivers.
 * Class F2000003h spec 2 is root counter 3 (the software vblank counter),
 * F0000001h spec 2 is IRQ0. A mode 2000h event is marked ready by
 * DeliverEvent and TestEvent clears it; ten ready edges of the first are
 * waited for, the second's are counted over the same time. */
static u32 istat(void)
{
    u32 v;
    __asm__ volatile("lui $8,0x1f80\n lw %0,0x1070($8)\n nop" : "=r"(v) :: "$8");
    return v;
}
int main(void)
{
    u32 sr;
    __asm__ volatile("mfc0 %0,$12; nop" : "=r"(sr));
    RES[6] = sr;
    RES[7] = *(volatile u32 *)0x1F801074;
    RES[4] = 0xDEAD;
    *(volatile u32 *)0x1F801074 = 1;
    __asm__ volatile("mfc0 $8,$12\n nop\n ori $8,$8,0x401\n mtc0 $8,$12" ::: "$8");
    u32 e1 = open_event(0xF2000003, 2, 0x2000, 0);
    u32 e2 = open_event(0xF0000001, 2, 0x2000, 0);
    u32 e3 = open_event(0xF0000001, 0x1000, 0x2000, 0);
    enable_event(e1, 0, 0, 0);
    enable_event(e2, 0, 0, 0);
    enable_event(e3, 0, 0, 0);
    u32 c1 = 0, c2 = 0, c3 = 0, spins = 0, seen = 0;
    while (c1 < 10 && spins < 400000) {
        spins++;
        seen |= istat();
        RES[11] = c1 | c2 << 8 | c3 << 16;
        if (test_event(e1, 0, 0, 0))
            c1++;
        if (test_event(e2, 0, 0, 0))
            c2++;
        if (test_event(e3, 0, 0, 0))
            c3++;
    }
    RES[5] = e1;
    RES[10] = seen;
    __asm__ volatile("mfc0 %0,$12; nop" : "=r"(sr));
    RES[8] = sr;
    RES[9] = *(volatile u32 *)0x1F801074;
    RES[0] = c1;
    RES[1] = c2;
    RES[2] = c3;
    RES[3] = spins < 400000;
    OUT[0] = c1;
    OUT[1] = c2 | c3 << 8;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
