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
STUB(change_clear_rcnt, 0xC0, 0x0A)
/* ChangeClearRCnt(3, flag): the old flag it returns (1 at start), and
 * whether the kernel's vblank handler acknowledges IRQ0 itself after the
 * program's elements. A priority 1 element counts its calls; with flag 0
 * it acknowledges only on every second call, with flag 1 never. Ten
 * root counter 3 events are waited for under each flag. */
STUB(enq_int, 0xC0, 0x02)
static volatile u32 calls, phase, left;
static u32 handler(void)
{
    calls++;
    if (phase == 0 && !(calls & 1))
        *(volatile u32 *)0x1F801070 = ~1u;
    return 0;
}
static u32 elem[4];
static u32 istat(void)
{
    u32 v;
    __asm__ volatile("lui $8,0x1f80\n lw %0,0x1070($8)\n nop" : "=r"(v) :: "$8");
    return v;
}
int main(void)
{
    elem[2] = (u32)handler;
    enq_int(1, (u32)elem, 0, 0);
    *(volatile u32 *)0x1F801074 = 1;
    __asm__ volatile("mfc0 $8,$12\n nop\n ori $8,$8,0x401\n mtc0 $8,$12" ::: "$8");
    u32 e1 = open_event(0xF2000003, 2, 0x2000, 0);
    enable_event(e1, 0, 0, 0);
    u32 old = change_clear_rcnt(3, 0, 0, 0);
    u32 c0 = 0, n0, c1 = 0, n1, spins = 0;
    phase = 0;
    calls = 0;
    while (c0 < 10 && spins++ < 400000)
        if (test_event(e1, 0, 0, 0))
            c0++;
    n0 = calls;
    u32 old2 = change_clear_rcnt(3, 1, 0, 0);
    phase = 1;
    calls = 0;
    spins = 0;
    while (c1 < 10 && spins++ < 400000)
        if (test_event(e1, 0, 0, 0))
            c1++;
    n1 = calls;
    RES[0] = c0;
    RES[1] = n0;
    RES[2] = c1;
    RES[3] = n1;
    RES[4] = old;
    RES[5] = old2;
    OUT[0] = c0 | c1 << 8 | old << 16 | old2 << 24;
    OUT[1] = n0 | n1 << 8;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
